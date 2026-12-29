/* Simple GPU benchmarks through the Vulkan driver, timed on the CPU around submit + fence wait:
 *   compute: 4M threads x 256 x 2 fused multiply-adds, repeated    -> GFLOPS
 *   copy:    64 MB buffer to buffer, repeated                       -> GB/s (read + write counted once each)
 *   fill:    full-screen triangles into a 1920x1080 target          -> Mpixels/s
 * Prints BENCH lines. The numbers include driver submit overhead, so they are a floor, not a peak. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vkbench_shaders.h"

#define CW 1920
#define CH 1080
#define NTHREADS (4u * 1024u * 1024u)
#define COPY_BYTES (64u * 1024u * 1024u)
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties mp;

#define CHECK(call) do { VkResult r_ = (call); if (r_) { printf("FAIL %s -> %d (line %d)\n", #call, r_, __LINE__); return 1; } } while (0)
#define DFN(name) PFN_vk##name name = (PFN_vk##name)gdpa(dev, "vk" #name)

static double now(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }

static int pick_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static int make_buffer(VkBuffer *b, VkDeviceMemory *mem, VkDeviceSize size, VkBufferUsageFlags usage)
{
    DFN(CreateBuffer); DFN(GetBufferMemoryRequirements); DFN(AllocateMemory); DFN(BindBufferMemory);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    CHECK(CreateBuffer(dev, &bci, NULL, b));
    VkMemoryRequirements br; GetBufferMemoryRequirements(dev, *b, &br);
    VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, br.size, (uint32_t)pick_memory(br.memoryTypeBits, 0) };
    CHECK(AllocateMemory(dev, &bai, NULL, mem)); CHECK(BindBufferMemory(dev, *b, *mem, 0));
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vkbench", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst;
    CHECK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceMemoryProperties getmem = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getq = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkGetPhysicalDeviceProperties getprops = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkCreateDevice createdev = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    uint32_t n = 1; VkPhysicalDevice pd;
    CHECK(enumerate(inst, &n, &pd));
    getmem(pd, &mp);
    VkPhysicalDeviceProperties props; getprops(pd, &props);
    printf("BENCH device: %s, driver %u\n", props.deviceName, props.driverVersion);
    uint32_t qn = 8; VkQueueFamilyProperties qp[8]; getq(pd, &qn, qp);
    uint32_t family = 0;
    while (family < qn && !(qp[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &prio };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    CHECK(createdev(pd, &dci, NULL, &dev));

    DFN(GetDeviceQueue); DFN(CreateImage); DFN(GetImageMemoryRequirements); DFN(AllocateMemory); DFN(BindImageMemory);
    DFN(CreateImageView); DFN(CreateShaderModule); DFN(CreatePipelineLayout); DFN(CreateGraphicsPipelines); DFN(CreateComputePipelines);
    DFN(CreateDescriptorSetLayout); DFN(CreateDescriptorPool); DFN(AllocateDescriptorSets); DFN(UpdateDescriptorSets);
    DFN(CreateCommandPool); DFN(AllocateCommandBuffers); DFN(BeginCommandBuffer); DFN(EndCommandBuffer);
    DFN(CmdPipelineBarrier); DFN(CmdBeginRendering); DFN(CmdEndRendering); DFN(CmdBindPipeline); DFN(CmdDraw);
    DFN(CmdBindDescriptorSets); DFN(CmdDispatch); DFN(CmdCopyBuffer);
    DFN(CreateFence); DFN(ResetFences); DFN(QueueSubmit); DFN(WaitForFences);
    VkQueue queue; GetDeviceQueue(dev, family, 0, &queue);

    VkBuffer cbuf, ca, cb2; VkDeviceMemory cmem, ma, mem_b;
    if (make_buffer(&cbuf, &cmem, NTHREADS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return 1;
    if (make_buffer(&ca, &ma, COPY_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return 1;
    if (make_buffer(&cb2, &mem_b, COPY_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return 1;

    VkImageCreateInfo imgi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {CW, CH, 1}, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CHECK(CreateImage(dev, &imgi, NULL, &img));
    VkMemoryRequirements ir; GetImageMemoryRequirements(dev, img, &ir);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ir.size, (uint32_t)pick_memory(ir.memoryTypeBits, 0) };
    VkDeviceMemory imem; CHECK(AllocateMemory(dev, &mai, NULL, &imem)); CHECK(BindImageMemory(dev, img, imem, 0));
    VkImageViewCreateInfo ivi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
        {0, 0, 0, 0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view; CHECK(CreateImageView(dev, &ivi, NULL, &view));

    VkShaderModule vs, fs, cs;
    VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(full_vert), full_vert };
    CHECK(CreateShaderModule(dev, &smi, NULL, &vs));
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_frag), tri_frag };
    CHECK(CreateShaderModule(dev, &smi, NULL, &fs));
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(bench_comp), bench_comp };
    CHECK(CreateShaderModule(dev, &smi, NULL, &cs));

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout gl; CHECK(CreatePipelineLayout(dev, &plci, NULL, &gl));
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, CW, CH, 0, 1 }; VkRect2D sc = { {0, 0}, {CW, CH} };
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

    VkDescriptorSetLayoutBinding bind = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dsl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &bind };
    VkDescriptorSetLayout dl; CHECK(CreateDescriptorSetLayout(dev, &dsl, NULL, &dl));
    VkPipelineLayoutCreateInfo cplci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dl };
    VkPipelineLayout cl; CHECK(CreatePipelineLayout(dev, &cplci, NULL, &cl));
    VkComputePipelineCreateInfo cpi2 = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", NULL }, cl, VK_NULL_HANDLE, 0 };
    VkPipeline cp; CHECK(CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi2, NULL, &cp));
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VkDescriptorPool dp; CHECK(CreateDescriptorPool(dev, &dpi, NULL, &dp));
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dl };
    VkDescriptorSet ds; CHECK(AllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi = { cbuf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL };
    UpdateDescriptorSets(dev, 1, &wds, 0, NULL);

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, family };
    VkCommandPool pool; CHECK(CreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 6 };
    VkCommandBuffer cbs3[6]; CHECK(AllocateCommandBuffers(dev, &cai, cbs3));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence; CHECK(CreateFence(dev, &fci, NULL, &fence));
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT };

    /* 0: compute */
    const int creps = 8;
    CHECK(BeginCommandBuffer(cbs3[0], &cbi));
    CmdBindPipeline(cbs3[0], VK_PIPELINE_BIND_POINT_COMPUTE, cp);
    CmdBindDescriptorSets(cbs3[0], VK_PIPELINE_BIND_POINT_COMPUTE, cl, 0, 1, &ds, 0, NULL);
    for (int i = 0; i < creps; ++i) {
        CmdDispatch(cbs3[0], NTHREADS / 64, 1, 1);
        CmdPipelineBarrier(cbs3[0], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    CHECK(EndCommandBuffer(cbs3[0]));
    /* 1: copy */
    const int ccopies = 10;
    CHECK(BeginCommandBuffer(cbs3[1], &cbi));
    VkBufferCopy bc = { 0, 0, COPY_BYTES };
    for (int i = 0; i < ccopies; ++i) {
        CmdCopyBuffer(cbs3[1], (i & 1) ? cb2 : ca, (i & 1) ? ca : cb2, 1, &bc);
        CmdPipelineBarrier(cbs3[1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    CHECK(EndCommandBuffer(cbs3[1]));
    /* 2: fill */
    const int ndraws = 100;
    CHECK(BeginCommandBuffer(cbs3[2], &cbi));
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, range };
    CmdPipelineBarrier(cbs3[2], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = {0, 0, 0, 1} } } };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0, 0}, {CW, CH} }, 1, 0, 1, &att, NULL, NULL };
    CmdBeginRendering(cbs3[2], &ri);
    CmdBindPipeline(cbs3[2], VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
    for (int i = 0; i < ndraws; ++i) CmdDraw(cbs3[2], 3, 1, 0, 0);
    CmdEndRendering(cbs3[2]);
    CHECK(EndCommandBuffer(cbs3[2]));

    /* 3: one tiny compute dispatch */
    CHECK(BeginCommandBuffer(cbs3[3], &cbi));
    CmdBindPipeline(cbs3[3], VK_PIPELINE_BIND_POINT_COMPUTE, cp);
    CmdBindDescriptorSets(cbs3[3], VK_PIPELINE_BIND_POINT_COMPUTE, cl, 0, 1, &ds, 0, NULL);
    CmdDispatch(cbs3[3], 1, 1, 1);
    CHECK(EndCommandBuffer(cbs3[3]));
    /* 4: a render pass over a 64x64 area with a single triangle */
    CHECK(BeginCommandBuffer(cbs3[4], &cbi));
    CmdPipelineBarrier(cbs3[4], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkRenderingInfo ri2 = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0, 0}, {64, 64} }, 1, 0, 1, &att, NULL, NULL };
    CmdBeginRendering(cbs3[4], &ri2);
    CmdBindPipeline(cbs3[4], VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
    CmdDraw(cbs3[4], 3, 1, 0, 0);
    CmdEndRendering(cbs3[4]);
    CHECK(EndCommandBuffer(cbs3[4]));
    /* 5: 4 KB buffer copy */
    CHECK(BeginCommandBuffer(cbs3[5], &cbi));
    VkBufferCopy bc2 = { 0, 0, 4096 };
    CmdCopyBuffer(cbs3[5], ca, cb2, 1, &bc2);
    CHECK(EndCommandBuffer(cbs3[5]));

    for (int pass = 0; pass < 2; ++pass) {   /* pass 0 warms up and compiles lazily created state; pass 1 is reported */
        for (int t = 0; t < 3; ++t) {
            CHECK(ResetFences(dev, 1, &fence));
            VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cbs3[t], 0, NULL };
            double t0 = now();
            CHECK(QueueSubmit(queue, 1, &si, fence));
            CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 120ull * 1000000000ull));
            double dt = now() - t0;
            if (pass == 0) continue;
            if (t == 0) printf("BENCH compute: %.2f GFLOPS (%d dispatches of %u threads in %.3f s)\n", (double)creps * NTHREADS * 512.0 / dt / 1e9, creps, NTHREADS, dt);
            if (t == 1) printf("BENCH copy: %.2f GB/s (%d x %u MB in %.3f s)\n", (double)ccopies * COPY_BYTES / dt / 1e9, ccopies, COPY_BYTES >> 20, dt);
            if (t == 2) printf("BENCH fill: %.0f Mpixels/s (%d full-screen draws of %dx%d in %.3f s, %.1f fps equivalent)\n", (double)ndraws * CW * CH / dt / 1e6, ndraws, CW, CH, dt, 1.0 / (dt / ndraws));
        }
    }
    /* Per-job latency: submit one tiny job and wait for its fence, many times. */
    {
        static const char *lname[3] = { "tiny compute (1 workgroup)", "render pass 64x64, 1 triangle", "4 KB buffer copy" };
        for (int k = 0; k < 3; ++k) {
            enum { N = 200 }; double v[N];
            for (int i = 0; i < N; ++i) {
                CHECK(ResetFences(dev, 1, &fence));
                VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cbs3[3 + k], 0, NULL };
                double t0 = now();
                CHECK(QueueSubmit(queue, 1, &si, fence));
                CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 60ull * 1000000000ull));
                v[i] = (now() - t0) * 1000.0;
            }
            for (int a = 1; a < N; ++a) { double x = v[a]; int b = a - 1; while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; --b; } v[b + 1] = x; }
            double sum = 0; for (int i = 0; i < N; ++i) sum += v[i];
            printf("BENCH latency %-30s: min %.2f ms, median %.2f ms, p95 %.2f ms, avg %.2f ms (%d jobs)\n", lname[k], v[0], v[N / 2], v[N * 95 / 100], sum / N, N);
        }
    }
    printf("BENCH done\n");
    return 0;
}
