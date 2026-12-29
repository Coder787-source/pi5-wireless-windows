/* Runs real GPU work through the Vulkan driver: clears an image, copies it to a buffer the CPU
 * can read, fills and copies a buffer, and checks every byte. Prints PASS or FAIL per step. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define W 64
#define H 64
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;
static int failures;

#define CHECK(call) do { VkResult r_ = (call); if (r_) { printf("FAIL %s -> %d (line %d)\n", #call, r_, __LINE__); return 1; } } while (0)
#define DFN(name) PFN_vk##name name = (PFN_vk##name)gdpa(dev, "vk" #name)

static int pick_memory(VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp->memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}


/* On a crash, print where: module name and offset for each frame, to be looked up in the .pdb. */
static LONG WINAPI crash(EXCEPTION_POINTERS *e)
{
    void *frames[24];
    printf("CRASH code 0x%08lx at %p\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress);
    if (e->ExceptionRecord->NumberParameters >= 2)
        printf("  access type %llu address %p\n", (unsigned long long)e->ExceptionRecord->ExceptionInformation[0], (void *)e->ExceptionRecord->ExceptionInformation[1]);
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, NULL);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE m = NULL; char name[260] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, frames[i], &m))
            GetModuleFileNameA(m, name, sizeof(name));
        printf("  frame %u: %s + 0x%llx\n", i, name, (unsigned long long)((char *)frames[i] - (char *)m));
    }
    printf("  fault frame: pc %p\n", (void *)e->ContextRecord->Pc);
    HMODULE m = NULL; char name[260] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (void *)e->ContextRecord->Pc, &m))
        GetModuleFileNameA(m, name, sizeof(name));
    printf("  fault: %s + 0x%llx   lr %p\n", name, (unsigned long long)((char *)e->ContextRecord->Pc - (char *)m), (void *)e->ContextRecord->Lr);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(void)
{
    AddVectoredExceptionHandler(1, crash);
    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vkclear", 1, "none", 1, VK_API_VERSION_1_1 };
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
    VkPhysicalDeviceMemoryProperties mp; getmem(pd, &mp);
    uint32_t qn = 8; VkQueueFamilyProperties qp[8]; getq(pd, &qn, qp);
    uint32_t family = 0;
    while (family < qn && !(qp[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    CHECK(createdev(pd, &dci, NULL, &dev));
    printf("device created, %u memory types\n", mp.memoryTypeCount);

    DFN(GetDeviceQueue); DFN(CreateImage); DFN(GetImageMemoryRequirements); DFN(AllocateMemory); DFN(BindImageMemory);
    DFN(CreateBuffer); DFN(GetBufferMemoryRequirements); DFN(BindBufferMemory); DFN(MapMemory);
    DFN(CreateCommandPool); DFN(AllocateCommandBuffers); DFN(BeginCommandBuffer); DFN(EndCommandBuffer);
    DFN(CmdPipelineBarrier); DFN(CmdClearColorImage); DFN(CmdCopyImageToBuffer); DFN(CmdFillBuffer); DFN(CmdCopyBuffer);
    DFN(CreateFence); DFN(QueueSubmit); DFN(WaitForFences);
    VkQueue queue; GetDeviceQueue(dev, family, 0, &queue);
    printf("functions loaded: %p %p %p %p\n", (void *)CreateImage, (void *)CmdClearColorImage, (void *)CmdFillBuffer, (void *)QueueSubmit);

    VkImageCreateInfo imgi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {W, H, 1}, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CHECK(CreateImage(dev, &imgi, NULL, &img)); printf("image created\n");
    VkMemoryRequirements ir; GetImageMemoryRequirements(dev, img, &ir);
    int mt = pick_memory(&mp, ir.memoryTypeBits, 0);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ir.size, (uint32_t)mt };
    VkDeviceMemory imem; CHECK(AllocateMemory(dev, &mai, NULL, &imem)); CHECK(BindImageMemory(dev, img, imem, 0)); printf("image memory bound (type %d, %llu bytes)\n", mt, (unsigned long long)ir.size);

    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, W * H * 4,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer buf[2]; VkDeviceMemory bmem[2]; uint8_t *map[2];
    for (int i = 0; i < 2; ++i) {
        CHECK(CreateBuffer(dev, &bci, NULL, &buf[i]));
        VkMemoryRequirements br; GetBufferMemoryRequirements(dev, buf[i], &br);
        int hv = pick_memory(&mp, br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (hv < 0) { printf("FAIL no host-visible memory\n"); return 1; }
        VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, br.size, (uint32_t)hv };
        CHECK(AllocateMemory(dev, &bai, NULL, &bmem[i])); CHECK(BindBufferMemory(dev, buf[i], bmem[i], 0));
        CHECK(MapMemory(dev, bmem[i], 0, VK_WHOLE_SIZE, 0, (void **)&map[i]));
        memset(map[i], 0xEE, W * H * 4);
    }

    printf("buffers ready\n");
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, family };
    VkCommandPool pool; CHECK(CreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CHECK(AllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    CHECK(BeginCommandBuffer(cb, &cbi));
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, range };
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkClearColorValue clear = { .float32 = {0.2f, 0.6f, 0.8f, 1.0f} };
    CmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
    VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, range };
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0, 0, 0}, {W, H, 1} };
    CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf[0], 1, &region);
    CmdFillBuffer(cb, buf[1], 0, W * H * 4, 0x12345678u);
    VkBufferCopy bc = { 0, 0, 256 };
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT };
    CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    CmdCopyBuffer(cb, buf[1], buf[0], 1, &bc); /* the first 256 bytes of the first buffer become the fill pattern */
    CHECK(EndCommandBuffer(cb)); printf("recorded\n");
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence; CHECK(CreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    printf("submitting\n"); fflush(stdout);
    CHECK(QueueSubmit(queue, 1, &si, fence));
    CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000000000ull));

    unsigned bad_clear = 0, bad_fill = 0, bad_copy = 0;
    for (unsigned i = 0; i < W * H; ++i) {
        const uint8_t *p = map[0] + i * 4;
        if (i < 64) { uint32_t v; memcpy(&v, p, 4); if (v != 0x12345678u) ++bad_copy; continue; }
        if (p[0] != 51 && p[0] != 52) ++bad_clear;
        if (p[1] != 153 && p[1] != 154) ++bad_clear;
        if (p[2] != 204 && p[2] != 205) ++bad_clear;
        if (p[3] != 255) ++bad_clear;
    }
    for (unsigned i = 0; i < W * H; ++i) { uint32_t v; memcpy(&v, map[1] + i * 4, 4); if (v != 0x12345678u) ++bad_fill; }
    printf("image clear + copy to buffer: %s (%u bad bytes, first pixel %02x %02x %02x %02x)\n", bad_clear ? "FAIL" : "PASS", bad_clear,
           map[0][256], map[0][257], map[0][258], map[0][259]);
    printf("buffer fill: %s (%u bad words)\n", bad_fill ? "FAIL" : "PASS", bad_fill);
    printf("buffer copy: %s (%u bad words)\n", bad_copy ? "FAIL" : "PASS", bad_copy);
    failures = (bad_clear != 0) + (bad_fill != 0) + (bad_copy != 0);
    return failures;
}
