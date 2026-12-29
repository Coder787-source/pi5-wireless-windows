/* Texture upload / sampling / mip-generation test for the Vulkan driver.
 * For each format and size: upload a known pattern with vkCmdCopyBufferToImage, read it back with
 * vkCmdCopyImageToBuffer (roundtrip), sample it in a fragment shader (texelFetch) into an RGBA8 target and
 * compare the result with the value computed on the CPU. Then generates mipmaps with vkCmdBlitImage and checks them.
 * Prints one TEX line per case and a summary. Written to find why PPSSPP's text was garbled. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vktex_shaders.h"

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;
static VkPhysicalDevice pd;
static PFN_vkGetPhysicalDeviceFormatProperties getfp;

#define CHECK(call) do { VkResult r_ = (call); if (r_) { printf("FAIL %s -> %d (line %d)\n", #call, r_, __LINE__); exit(1); } } while (0)
#define DFN(name) static PFN_vk##name name
#define LOAD(name) name = (PFN_vk##name)gdpa(dev, "vk" #name)
DFN(CreateBuffer); DFN(GetBufferMemoryRequirements); DFN(AllocateMemory); DFN(BindBufferMemory); DFN(MapMemory);
DFN(CreateImage); DFN(GetImageMemoryRequirements); DFN(BindImageMemory); DFN(CreateImageView); DFN(CreateSampler);
DFN(CreateShaderModule); DFN(CreatePipelineLayout); DFN(CreateGraphicsPipelines); DFN(CreateDescriptorSetLayout);
DFN(CreateDescriptorPool); DFN(AllocateDescriptorSets); DFN(UpdateDescriptorSets); DFN(CreateCommandPool);
DFN(AllocateCommandBuffers); DFN(ResetCommandPool); DFN(BeginCommandBuffer); DFN(EndCommandBuffer);
DFN(CmdPipelineBarrier); DFN(CmdBeginRendering); DFN(CmdEndRendering); DFN(CmdBindPipeline); DFN(CmdDraw);
DFN(CmdBindDescriptorSets); DFN(CmdSetViewport); DFN(CmdSetScissor); DFN(CmdCopyBufferToImage); DFN(CmdCopyImageToBuffer);
DFN(CmdBlitImage); DFN(CreateFence); DFN(ResetFences); DFN(QueueSubmit); DFN(WaitForFences);
DFN(DestroyImage); DFN(DestroyBuffer); DFN(FreeMemory); DFN(DestroyImageView);
static VkQueue queue; static VkCommandPool pool; static VkCommandBuffer cb; static VkFence fence;
static VkPipeline pipe; static VkPipelineLayout playout; static VkDescriptorSetLayout dsl; static VkDescriptorPool dpool; static VkSampler samp;

static int pick_mem(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; size_t size; } Buf;
static Buf mkbuf(size_t size)
{
    Buf r = { 0 }; r.size = size;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    CHECK(CreateBuffer(dev, &bi, NULL, &r.b));
    VkMemoryRequirements q; GetBufferMemoryRequirements(dev, r.b, &q);
    int t = pick_mem(q.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (t < 0) t = pick_mem(q.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, q.size, (uint32_t)t };
    CHECK(AllocateMemory(dev, &ai, NULL, &r.m)); CHECK(BindBufferMemory(dev, r.b, r.m, 0));
    CHECK(MapMemory(dev, r.m, 0, VK_WHOLE_SIZE, 0, (void **)&r.p));
    return r;
}
static void freebuf(Buf *b) { DestroyBuffer(dev, b->b, NULL); FreeMemory(dev, b->m, NULL); }

typedef struct { const char *name; VkFormat fmt; int bpp; int kind; } Fmt;
enum { K_R8, K_RGBA8, K_4444_RGBA, K_4444_BGRA, K_565, K_1555 };
static const Fmt fmts[] = {
    { "R8_UNORM", VK_FORMAT_R8_UNORM, 1, K_R8 },
    { "R8G8B8A8_UNORM", VK_FORMAT_R8G8B8A8_UNORM, 4, K_RGBA8 },
    { "R4G4B4A4_UNORM", VK_FORMAT_R4G4B4A4_UNORM_PACK16, 2, K_4444_RGBA },
    { "B4G4R4A4_UNORM", VK_FORMAT_B4G4R4A4_UNORM_PACK16, 2, K_4444_BGRA },
    { "R5G6B5_UNORM", VK_FORMAT_R5G6B5_UNORM_PACK16, 2, K_565 },
    { "A1R5G5B5_UNORM", VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, K_1555 },
};
static const int sizes[][2] = { {64,64}, {87,20}, {100,31}, {13,7}, {256,256}, {512,256}, {1,1}, {33,1}, {1,33} };

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void expect(int kind, const uint8_t *t, uint8_t out[4])
{
    uint16_t v = 0;
    if (kind == K_R8) { out[0] = t[0]; out[1] = 0; out[2] = 0; out[3] = 255; return; }
    if (kind == K_RGBA8) { memcpy(out, t, 4); return; }
    v = (uint16_t)(t[0] | (t[1] << 8));
    switch (kind) {
    case K_4444_RGBA: out[0] = ((v >> 12) & 15) * 17; out[1] = ((v >> 8) & 15) * 17; out[2] = ((v >> 4) & 15) * 17; out[3] = (v & 15) * 17; break;
    case K_4444_BGRA: out[2] = ((v >> 12) & 15) * 17; out[1] = ((v >> 8) & 15) * 17; out[0] = ((v >> 4) & 15) * 17; out[3] = (v & 15) * 17; break;
    case K_565: out[0] = (uint8_t)(((v >> 11) & 31) * 255 / 31.0 + 0.5); out[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63.0 + 0.5); out[2] = (uint8_t)((v & 31) * 255 / 31.0 + 0.5); out[3] = 255; break;
    case K_1555: out[3] = (v >> 15) ? 255 : 0; out[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31.0 + 0.5); out[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31.0 + 0.5); out[2] = (uint8_t)((v & 31) * 255 / 31.0 + 0.5); break;
    }
}

static void barrier(VkCommandBuffer c, VkImage img, VkImageLayout from, VkImageLayout to, uint32_t baseMip, uint32_t mips)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, { VK_IMAGE_ASPECT_COLOR_BIT, baseMip, mips, 0, 1 } };
    CmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static VkImage mkimage(VkFormat f, int w, int h, int mips, VkImageUsageFlags u)
{
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, f, { (uint32_t)w, (uint32_t)h, 1 }, (uint32_t)mips, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CHECK(CreateImage(dev, &ii, NULL, &img));
    VkMemoryRequirements q; GetImageMemoryRequirements(dev, img, &q);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, q.size, (uint32_t)pick_mem(q.memoryTypeBits, 0) };
    VkDeviceMemory m; CHECK(AllocateMemory(dev, &ai, NULL, &m)); CHECK(BindImageMemory(dev, img, m, 0));
    return img;
}
static void submit_wait(void)
{
    CHECK(EndCommandBuffer(cb)); CHECK(ResetFences(dev, 1, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    CHECK(QueueSubmit(queue, 1, &si, fence)); CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 60ull * 1000000000ull));
}
static void begin(void) { VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL }; CHECK(ResetCommandPool(dev, pool, 0)); CHECK(BeginCommandBuffer(cb, &bi)); }

static int total_fail = 0, total_cases = 0;

static void run_case(const Fmt *f, int w, int h)
{
    VkFormatProperties fp; getfp(pd, f->fmt, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if ((fp.optimalTilingFeatures & need) != need) { printf("TEX %-15s %4dx%-4d  unsupported (features 0x%x)\n", f->name, w, h, fp.optimalTilingFeatures); return; }
    size_t bytes = (size_t)w * h * f->bpp;
    Buf up = mkbuf(bytes), rb1 = mkbuf(bytes), rb2 = mkbuf((size_t)w * h * 4);
    for (size_t i = 0; i < bytes; ++i) up.p[i] = (uint8_t)rnd();
    memset(rb1.p, 0xEE, bytes); memset(rb2.p, 0xEE, (size_t)w * h * 4);
    VkImage tex = mkimage(f->fmt, w, h, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkImage tgt = mkimage(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, tex, VK_IMAGE_VIEW_TYPE_2D, f->fmt, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView tv; CHECK(CreateImageView(dev, &vi, NULL, &tv));
    vi.image = tgt; vi.format = VK_FORMAT_R8G8B8A8_UNORM; VkImageView gv; CHECK(CreateImageView(dev, &vi, NULL, &gv));
    VkDescriptorSetAllocateInfo da = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1, &dsl }; VkDescriptorSet ds; CHECK(AllocateDescriptorSets(dev, &da, &ds));
    VkDescriptorImageInfo dii = { samp, tv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL };
    UpdateDescriptorSets(dev, 1, &wr, 0, NULL);

    begin();
    barrier(cb, tex, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 1);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, { (uint32_t)w, (uint32_t)h, 1 } };
    CmdCopyBufferToImage(cb, up.b, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    barrier(cb, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1);
    CmdCopyImageToBuffer(cb, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb1.b, 1, &bic);
    barrier(cb, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1);
    barrier(cb, tgt, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, 1);
    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, gv, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 0.5f, 0.5f, 0.5f, 0.5f } } } };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0,0}, {(uint32_t)w, (uint32_t)h} }, 1, 0, 1, &att, NULL, NULL };
    CmdBeginRendering(cb, &ri);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { 0, 0, (float)w, (float)h, 0, 1 }; VkRect2D sc = { {0,0}, {(uint32_t)w, (uint32_t)h} };
    CmdSetViewport(cb, 0, 1, &vp); CmdSetScissor(cb, 0, 1, &sc);
    CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 1, &ds, 0, NULL);
    CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRendering(cb);
    barrier(cb, tgt, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1);
    VkBufferImageCopy bic2 = bic; CmdCopyImageToBuffer(cb, tgt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb2.b, 1, &bic2);
    submit_wait();

    int bad1 = 0, first1 = -1;
    for (size_t i = 0; i < bytes; ++i) if (rb1.p[i] != up.p[i]) { if (!bad1) first1 = (int)i; ++bad1; }
    int bad2 = 0, first2 = -1; uint8_t fe[4] = {0}, fg[4] = {0};
    for (int i = 0; i < w * h; ++i) {
        uint8_t e[4]; expect(f->kind, up.p + (size_t)i * f->bpp, e);
        const uint8_t *g = rb2.p + (size_t)i * 4; int ok = 1;
        for (int c = 0; c < 4; ++c) if (abs((int)e[c] - (int)g[c]) > 1) ok = 0;
        if (!ok) { if (!bad2) { first2 = i; memcpy(fe, e, 4); memcpy(fg, g, 4); } ++bad2; }
    }
    ++total_cases; if (bad1 || bad2) ++total_fail;
    printf("TEX %-15s %4dx%-4d  roundtrip %s", f->name, w, h, bad1 ? "BAD" : "ok");
    if (bad1) printf("(%d of %zu bytes, first at %d: want %02x got %02x)", bad1, bytes, first1, up.p[first1], rb1.p[first1]);
    printf("  sample %s", bad2 ? "BAD" : "ok");
    if (bad2) printf("(%d of %d texels, first (%d,%d): want %02x%02x%02x%02x got %02x%02x%02x%02x)", bad2, w * h, first2 % w, first2 / w, fe[0], fe[1], fe[2], fe[3], fg[0], fg[1], fg[2], fg[3]);
    printf("\n");
    DestroyImageView(dev, tv, NULL); DestroyImageView(dev, gv, NULL); DestroyImage(dev, tex, NULL); DestroyImage(dev, tgt, NULL);
    freebuf(&up); freebuf(&rb1); freebuf(&rb2);
}

/* Mip generation: level 0 is 256x256 made of 16x16 flat blocks; blit down to 16x16 and check every texel equals its block. */
static void run_mips(const Fmt *f)
{
    VkFormatProperties fp; getfp(pd, f->fmt, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if ((fp.optimalTilingFeatures & need) != need) { printf("MIP %-15s unsupported for blit (features 0x%x)\n", f->name, fp.optimalTilingFeatures); return; }
    const int W = 256, L = 5; /* levels 256,128,64,32,16 */
    size_t bytes = (size_t)W * W * f->bpp;
    Buf up = mkbuf(bytes), rb = mkbuf(16 * 16 * f->bpp);
    uint8_t blockval[16][16][4];
    for (int by = 0; by < 16; ++by) for (int bx = 0; bx < 16; ++bx) for (int c = 0; c < 4; ++c) blockval[by][bx][c] = (uint8_t)rnd();
    for (int y = 0; y < W; ++y) for (int x = 0; x < W; ++x) memcpy(up.p + ((size_t)y * W + x) * f->bpp, blockval[y / 16][x / 16], f->bpp);
    memset(rb.p, 0xEE, rb.size);
    VkImage img = mkimage(f->fmt, W, W, L, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    begin();
    barrier(cb, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, L);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, { W, W, 1 } };
    CmdCopyBufferToImage(cb, up.b, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    for (int l = 1; l < L; ++l) {
        barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l - 1, 1);
        VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)(l - 1), 0, 1 }, { {0,0,0}, { W >> (l - 1), W >> (l - 1), 1 } },
                           { VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l, 0, 1 }, { {0,0,0}, { W >> l, W >> l, 1 } } };
        CmdBlitImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    }
    barrier(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, L - 1, 1);
    VkBufferImageCopy rbc = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)(L - 1), 0, 1 }, {0,0,0}, { 16, 16, 1 } };
    CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.b, 1, &rbc);
    submit_wait();
    int bad = 0, first = -1;
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) {
        const uint8_t *g = rb.p + ((size_t)y * 16 + x) * f->bpp; int ok = 1;
        /* 8-bit formats must match closely; packed formats lose bits in the filter so allow one step of the lowest bit */
        for (int c = 0; c < f->bpp; ++c) if (f->bpp <= 4 && f->kind <= K_RGBA8 ? abs((int)g[c] - (int)blockval[y][x][c]) > 1 : 0) ok = 0;
        if (f->kind > K_RGBA8) { uint8_t e[4], o[4]; expect(f->kind, blockval[y][x], e); expect(f->kind, g, o); for (int c = 0; c < 4; ++c) if (abs((int)e[c] - (int)o[c]) > 17) ok = 0; }
        if (!ok) { if (!bad) first = y * 16 + x; ++bad; }
    }
    ++total_cases; if (bad) ++total_fail;
    printf("MIP %-15s 256x256 -> level 4 (16x16): %s", f->name, bad ? "BAD" : "ok");
    if (bad) { const uint8_t *g = rb.p + (size_t)first * f->bpp; printf(" (%d of 256 texels, first (%d,%d): want %02x%02x got %02x%02x)", bad, first % 16, first / 16, blockval[first / 16][first % 16][0], blockval[first / 16][first % 16][1], g[0], f->bpp > 1 ? g[1] : 0); }
    printf("\n");
    DestroyImage(dev, img, NULL); freebuf(&up); freebuf(&rb);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vktex", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst; CHECK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
    uint32_t n = 1;
    CHECK(((PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices"))(inst, &n, &pd));
    ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties"))(pd, &mp);
    getfp = (PFN_vkGetPhysicalDeviceFormatProperties)gipa(inst, "vkGetPhysicalDeviceFormatProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getq = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t qn = 8; VkQueueFamilyProperties qp[8]; getq(pd, &qn, qp);
    uint32_t family = 0; while (family < qn && !(qp[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    float prio = 1.0f; VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &prio };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES }; f13.dynamicRendering = VK_TRUE;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    CHECK(((PFN_vkCreateDevice)gipa(inst, "vkCreateDevice"))(pd, &dci, NULL, &dev));
    LOAD(CreateBuffer); LOAD(GetBufferMemoryRequirements); LOAD(AllocateMemory); LOAD(BindBufferMemory); LOAD(MapMemory);
    LOAD(CreateImage); LOAD(GetImageMemoryRequirements); LOAD(BindImageMemory); LOAD(CreateImageView); LOAD(CreateSampler);
    LOAD(CreateShaderModule); LOAD(CreatePipelineLayout); LOAD(CreateGraphicsPipelines); LOAD(CreateDescriptorSetLayout);
    LOAD(CreateDescriptorPool); LOAD(AllocateDescriptorSets); LOAD(UpdateDescriptorSets); LOAD(CreateCommandPool);
    LOAD(AllocateCommandBuffers); LOAD(ResetCommandPool); LOAD(BeginCommandBuffer); LOAD(EndCommandBuffer);
    LOAD(CmdPipelineBarrier); LOAD(CmdBeginRendering); LOAD(CmdEndRendering); LOAD(CmdBindPipeline); LOAD(CmdDraw);
    LOAD(CmdBindDescriptorSets); LOAD(CmdSetViewport); LOAD(CmdSetScissor); LOAD(CmdCopyBufferToImage); LOAD(CmdCopyImageToBuffer);
    LOAD(CmdBlitImage); LOAD(CreateFence); LOAD(ResetFences); LOAD(QueueSubmit); LOAD(WaitForFences);
    LOAD(DestroyImage); LOAD(DestroyBuffer); LOAD(FreeMemory); LOAD(DestroyImageView);
    ((PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue"))(dev, family, 0, &queue);

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, family }; CHECK(CreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 }; CHECK(AllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; CHECK(CreateFence(dev, &fci, NULL, &fence));
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE, VK_COMPARE_OP_ALWAYS, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE };
    CHECK(CreateSampler(dev, &sci, NULL, &samp));
    VkDescriptorSetLayoutBinding bnd = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &bnd }; CHECK(CreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl }; CHECK(CreatePipelineLayout(dev, &pli, NULL, &playout));
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 256, 1, &ps }; CHECK(CreateDescriptorPool(dev, &dpi, NULL, &dpool));
    VkShaderModule vs, fs;
    VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tex_vert), tex_vert }; CHECK(CreateShaderModule(dev, &smi, NULL, &vs));
    smi.codeSize = sizeof(tex_frag); smi.pCode = tex_frag; CHECK(CreateShaderModule(dev, &smi, NULL, &fs));
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO }; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 }; cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dsi = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn };
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo pri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &cf };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri, 0, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, &dsi, playout, VK_NULL_HANDLE, 0 };
    CHECK(CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

    for (unsigned fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); ++fi)
        for (unsigned si = 0; si < sizeof(sizes) / sizeof(sizes[0]); ++si)
            run_case(&fmts[fi], sizes[si][0], sizes[si][1]);
    for (unsigned fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); ++fi) run_mips(&fmts[fi]);
    printf("TEX summary: %d cases, %d failed\n", total_cases, total_fail);
    return total_fail ? 2 : 0;
}
