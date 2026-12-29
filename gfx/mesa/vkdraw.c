/* Draws a triangle and runs a compute shader on the Pi's GPU through the Vulkan driver.
 * Triangle: top-left half of a 64x64 image is red, the rest stays black. Compute: v[i] = i*3+1.
 * GLSL for the shaders is in vkdraw_shaders.h's source comments (tri.vert/tri.frag/cs.comp):
 *   vert: positions (-1,-1) (1,-1) (-1,1) from gl_VertexIndex; frag: red; comp: local_size 64, v[i]=i*3+1 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vkdraw_shaders.h"

#define W 64
#define H 64
#define NCS 256
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;

#define CHECK(call) do { VkResult r_ = (call); if (r_) { printf("FAIL %s -> %d (line %d)\n", #call, r_, __LINE__); return 1; } } while (0)
#define DFN(name) PFN_vk##name name = (PFN_vk##name)gdpa(dev, "vk" #name)

static int pick_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static LONG WINAPI crash(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == 0x40010006) return EXCEPTION_CONTINUE_SEARCH;
    void *frames[24];
    printf("CRASH code 0x%08lx at %p\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress);
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, NULL);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE m = NULL; char name[260] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, frames[i], &m))
            GetModuleFileNameA(m, name, sizeof(name));
        printf("  frame %u: %s + 0x%llx\n", i, name, (unsigned long long)((char *)frames[i] - (char *)m));
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static int make_buffer(VkBuffer *b, VkDeviceMemory *mem, void **map, VkDeviceSize size, VkBufferUsageFlags usage)
{
    DFN(CreateBuffer); DFN(GetBufferMemoryRequirements); DFN(AllocateMemory); DFN(BindBufferMemory); DFN(MapMemory);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    CHECK(CreateBuffer(dev, &bci, NULL, b));
    VkMemoryRequirements br; GetBufferMemoryRequirements(dev, *b, &br);
    int hv = pick_memory(br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (hv < 0) { printf("FAIL no host-visible memory\n"); return 1; }
    VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, br.size, (uint32_t)hv };
    CHECK(AllocateMemory(dev, &bai, NULL, mem)); CHECK(BindBufferMemory(dev, *b, *mem, 0));
    CHECK(MapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
    memset(*map, 0xEE, (size_t)size);
    return 0;
}

int main(void)
{
    AddVectoredExceptionHandler(1, crash);
    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vkdraw", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst;
    CHECK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceMemoryProperties getmem = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getq = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkCreateDevice createdev = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    uint32_t n = 1; VkPhysicalDevice pd;
    CHECK(enumerate(inst, &n, &pd));
    getmem(pd, &mp);
    uint32_t qn = 8; VkQueueFamilyProperties qp[8]; getq(pd, &qn, qp);
    uint32_t family = 0;
    while (family < qn && !(qp[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &prio };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    CHECK(createdev(pd, &dci, NULL, &dev));
    printf("device created\n");

    DFN(GetDeviceQueue); DFN(CreateImage); DFN(GetImageMemoryRequirements); DFN(AllocateMemory); DFN(BindImageMemory);
    DFN(CreateImageView); DFN(CreateShaderModule); DFN(CreatePipelineLayout); DFN(CreateGraphicsPipelines); DFN(CreateComputePipelines);
    DFN(CreateDescriptorSetLayout); DFN(CreateDescriptorPool); DFN(AllocateDescriptorSets); DFN(UpdateDescriptorSets);
    DFN(CreateCommandPool); DFN(AllocateCommandBuffers); DFN(BeginCommandBuffer); DFN(EndCommandBuffer);
    DFN(CmdPipelineBarrier); DFN(CmdBeginRendering); DFN(CmdEndRendering); DFN(CmdBindPipeline); DFN(CmdDraw);
    DFN(CmdBindDescriptorSets); DFN(CmdDispatch); DFN(CmdCopyImageToBuffer);
    DFN(CreateFence); DFN(QueueSubmit); DFN(WaitForFences);
    VkQueue queue; GetDeviceQueue(dev, family, 0, &queue);

    /* render target */
    VkImageCreateInfo imgi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {W, H, 1}, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CHECK(CreateImage(dev, &imgi, NULL, &img));
    VkMemoryRequirements ir; GetImageMemoryRequirements(dev, img, &ir);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ir.size, (uint32_t)pick_memory(ir.memoryTypeBits, 0) };
    VkDeviceMemory imem; CHECK(AllocateMemory(dev, &mai, NULL, &imem)); CHECK(BindImageMemory(dev, img, imem, 0));
    VkImageViewCreateInfo ivi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
        {0, 0, 0, 0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view; CHECK(CreateImageView(dev, &ivi, NULL, &view));

    VkBuffer rb, cb_; VkDeviceMemory rm, cm; uint8_t *rmap; uint32_t *cmap;
    if (make_buffer(&rb, &rm, (void **)&rmap, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return 1;
    if (make_buffer(&cb_, &cm, (void **)&cmap, NCS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return 1;
    printf("target and buffers ready\n");

    /* shaders and pipelines */
    VkShaderModuleCreateInfo smi;
    VkShaderModule vs, fs, cs;
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_vert), tri_vert };
    CHECK(CreateShaderModule(dev, &smi, NULL, &vs));
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_frag), tri_frag };
    CHECK(CreateShaderModule(dev, &smi, NULL, &fs));
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(cs_comp), cs_comp };
    CHECK(CreateShaderModule(dev, &smi, NULL, &cs));

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout gl; CHECK(CreatePipelineLayout(dev, &plci, NULL, &gl));
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { {0, 0}, {W, H} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 }; cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba };
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo pri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri, 0, 2, stages, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, NULL, gl, VK_NULL_HANDLE, 0 };
    VkPipeline gp; CHECK(CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &gp));
    printf("graphics pipeline compiled\n");

    VkDescriptorSetLayoutBinding bind = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dsl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &bind };
    VkDescriptorSetLayout dl; CHECK(CreateDescriptorSetLayout(dev, &dsl, NULL, &dl));
    VkPipelineLayoutCreateInfo cplci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dl };
    VkPipelineLayout cl; CHECK(CreatePipelineLayout(dev, &cplci, NULL, &cl));
    VkComputePipelineCreateInfo cpi2 = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", NULL }, cl, VK_NULL_HANDLE, 0 };
    VkPipeline cp; CHECK(CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi2, NULL, &cp));
    printf("compute pipeline compiled\n");

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VkDescriptorPool dp; CHECK(CreateDescriptorPool(dev, &dpi, NULL, &dp));
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dl };
    VkDescriptorSet ds; CHECK(AllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi = { cb_, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL };
    UpdateDescriptorSets(dev, 1, &wds, 0, NULL);

    /* record: compute, then triangle, then copy the image out */
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, family };
    VkCommandPool pool; CHECK(CreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CHECK(AllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    CHECK(BeginCommandBuffer(cb, &cbi));
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp);
    CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cl, 0, 1, &ds, 0, NULL);
    CmdDispatch(cb, NCS / 64, 1, 1);
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, range };
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = {0, 0, 0, 1} } } };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0, 0}, {W, H} }, 1, 0, 1, &att, NULL, NULL };
    CmdBeginRendering(cb, &ri);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
    CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRendering(cb);
    VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, range };
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0, 0, 0}, {W, H, 1} };
    CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &region);
    CHECK(EndCommandBuffer(cb)); printf("recorded\n");

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence; CHECK(CreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    printf("submitting\n");
    CHECK(QueueSubmit(queue, 1, &si, fence));
    CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000000000ull));

    unsigned bad_cs = 0;
    for (unsigned i = 0; i < NCS; ++i) if (cmap[i] != i * 3 + 1) ++bad_cs;
    printf("compute shader: %s (%u of %u wrong, v[5]=%u)\n", bad_cs ? "FAIL" : "PASS", bad_cs, NCS, cmap[5]);

    /* inside points must be red, outside points black */
    unsigned bad_in = 0, bad_out = 0, red = 0;
    for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x) {
        const uint8_t *p = rmap + (y * W + x) * 4;
        int is_red = p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255;
        int is_black = p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 255;
        unsigned s = x + y; /* edge at x+y=64 */
        if (s < 62) { if (!is_red) ++bad_in; else ++red; }
        else if (s > 66) { if (!is_black) ++bad_out; }
    }
    printf("triangle: %s (inside wrong %u, outside wrong %u, red pixels %u)\n", (bad_in || bad_out) ? "FAIL" : "PASS", bad_in, bad_out, red);
    printf("pixel(8,8)=%02x%02x%02x%02x pixel(56,56)=%02x%02x%02x%02x\n", rmap[(8*W+8)*4], rmap[(8*W+8)*4+1], rmap[(8*W+8)*4+2], rmap[(8*W+8)*4+3],
           rmap[(56*W+56)*4], rmap[(56*W+56)*4+1], rmap[(56*W+56)*4+2], rmap[(56*W+56)*4+3]);
    return (bad_cs || bad_in || bad_out) ? 3 : 0;
}
