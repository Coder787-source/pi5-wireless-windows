/* Presents GPU-rendered frames to a window through the Vulkan driver's swapchain.
 * 60 frames: the clear colour fades, a red triangle covers the top-left half. At the end the window's
 * own pixels are read back and compared. Pass "hold" as the first argument to keep the window up for 15 s. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include "vkdraw_shaders.h"

#define WW 256
#define WH 256
#define FRAMES 60
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkDevice dev;

#define CHECK(call) do { VkResult r_ = (call); if (r_) { printf("FAIL %s -> %d (line %d)\n", #call, r_, __LINE__); return 1; } } while (0)
#define DFN(name) PFN_vk##name name = (PFN_vk##name)gdpa(dev, "vk" #name)
#define IFN(name) PFN_vk##name name = (PFN_vk##name)gipa(inst, "vk" #name)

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

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

int main(int argc, char **argv)
{
    int hold = argc > 1 && !strcmp(argv[1], "hold");
    AddVectoredExceptionHandler(1, crash);
    setvbuf(stdout, NULL, _IONBF, 0);

    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "pi5vkwin";
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    RECT r = { 0, 0, WW, WH }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExA(0, "pi5vkwin", "Pi 5 Vulkan", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    printf("window %p created\n", (void *)hwnd);
    if (!hwnd) return 1;

    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    {
        PFN_vkEnumerateInstanceExtensionProperties enumx = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
        uint32_t xn = 0; enumx(NULL, &xn, NULL);
        VkExtensionProperties *xp = calloc(xn ? xn : 1, sizeof(*xp)); enumx(NULL, &xn, xp);
        printf("%u instance extensions:", xn);
        for (uint32_t i = 0; i < xn; ++i) printf(" %s", xp[i].extensionName);
        printf("\n");
    }
    const char *iexts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vkwin", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, iexts };
    VkInstance inst;
    CHECK(((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
    IFN(EnumeratePhysicalDevices); IFN(GetPhysicalDeviceQueueFamilyProperties); IFN(CreateDevice); IFN(CreateWin32SurfaceKHR);
    IFN(GetPhysicalDeviceSurfaceSupportKHR); IFN(GetPhysicalDeviceSurfaceCapabilitiesKHR); IFN(GetPhysicalDeviceSurfaceFormatsKHR);
    IFN(GetPhysicalDeviceSurfacePresentModesKHR); IFN(GetPhysicalDeviceMemoryProperties);
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    uint32_t n = 1; VkPhysicalDevice pd;
    CHECK(EnumeratePhysicalDevices(inst, &n, &pd));
    uint32_t qn = 8; VkQueueFamilyProperties qp[8]; GetPhysicalDeviceQueueFamilyProperties(pd, &qn, qp);
    uint32_t family = 0;
    while (family < qn && !(qp[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;

    VkWin32SurfaceCreateInfoKHR wsci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, hwnd };
    VkSurfaceKHR surf; CHECK(CreateWin32SurfaceKHR(inst, &wsci, NULL, &surf));
    VkBool32 sup = 0; CHECK(GetPhysicalDeviceSurfaceSupportKHR(pd, family, surf, &sup));
    printf("surface created, present supported: %u\n", sup);
    VkSurfaceCapabilitiesKHR caps; CHECK(GetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps));
    uint32_t fn = 8; VkSurfaceFormatKHR fm[8]; CHECK(GetPhysicalDeviceSurfaceFormatsKHR(pd, surf, &fn, fm));
    uint32_t pn = 4; VkPresentModeKHR pm[4]; CHECK(GetPhysicalDeviceSurfacePresentModesKHR(pd, surf, &pn, pm));
    printf("caps: images %u..%u, extent %ux%u, usage 0x%x; %u formats (first %d), %u present modes (first %d)\n", caps.minImageCount, caps.maxImageCount,
           caps.currentExtent.width, caps.currentExtent.height, caps.supportedUsageFlags, fn, fm[0].format, pn, pm[0]);
    VkFormat fmt = fm[0].format;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &prio };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    const char *dexts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, NULL, 1, dexts, NULL };
    CHECK(CreateDevice(pd, &dci, NULL, &dev));
    printf("device created\n");

    DFN(GetDeviceQueue); DFN(CreateSwapchainKHR); DFN(GetSwapchainImagesKHR); DFN(AcquireNextImageKHR); DFN(QueuePresentKHR);
    DFN(CreateImageView); DFN(CreateShaderModule); DFN(CreatePipelineLayout); DFN(CreateGraphicsPipelines);
    DFN(CreateCommandPool); DFN(AllocateCommandBuffers); DFN(BeginCommandBuffer); DFN(EndCommandBuffer); DFN(ResetCommandBuffer);
    DFN(CmdPipelineBarrier); DFN(CmdBeginRendering); DFN(CmdEndRendering); DFN(CmdBindPipeline); DFN(CmdDraw);
    DFN(CreateSemaphore); DFN(QueueSubmit); DFN(QueueWaitIdle);
    VkQueue queue; GetDeviceQueue(dev, family, 0, &queue);

    uint32_t want = caps.minImageCount < 3 ? 3 : caps.minImageCount;
    if (caps.maxImageCount && want > caps.maxImageCount) want = caps.maxImageCount;
    VkSwapchainCreateInfoKHR sci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, surf, want, fmt, fm[0].colorSpace, { WW, WH }, 1,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, pm[0], VK_TRUE, VK_NULL_HANDLE };
    VkSwapchainKHR sc; CHECK(CreateSwapchainKHR(dev, &sci, NULL, &sc));
    uint32_t nimg = 0; CHECK(GetSwapchainImagesKHR(dev, sc, &nimg, NULL));
    VkImage imgs[8]; if (nimg > 8) nimg = 8; CHECK(GetSwapchainImagesKHR(dev, sc, &nimg, imgs));
    VkImageView views[8];
    for (uint32_t i = 0; i < nimg; ++i) {
        VkImageViewCreateInfo ivi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, imgs[i], VK_IMAGE_VIEW_TYPE_2D, fmt,
            {0, 0, 0, 0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        CHECK(CreateImageView(dev, &ivi, NULL, &views[i]));
    }
    printf("swapchain created with %u images\n", nimg);

    VkShaderModule vs, fs;
    VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_vert), tri_vert };
    CHECK(CreateShaderModule(dev, &smi, NULL, &vs));
    smi = (VkShaderModuleCreateInfo){ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_frag), tri_frag };
    CHECK(CreateShaderModule(dev, &smi, NULL, &fs));
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout gl; CHECK(CreatePipelineLayout(dev, &plci, NULL, &gl));
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, WW, WH, 0, 1 }; VkRect2D sc2 = { {0, 0}, {WW, WH} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc2 };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 }; cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba };
    VkPipelineRenderingCreateInfo pri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri, 0, 2, stages, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, NULL, gl, VK_NULL_HANDLE, 0 };
    VkPipeline gp; CHECK(CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &gp));

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family };
    VkCommandPool pool; CHECK(CreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CHECK(AllocateCommandBuffers(dev, &cai, &cb));
    VkSemaphoreCreateInfo semi = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore acq, done; CHECK(CreateSemaphore(dev, &semi, NULL, &acq)); CHECK(CreateSemaphore(dev, &semi, NULL, &done));
    printf("ready, drawing %d frames\n", FRAMES);

    float last_g = 0;
    for (int f = 0; f < FRAMES; ++f) {
        MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        uint32_t idx; VkResult ar = AcquireNextImageKHR(dev, sc, 5ull * 1000000000ull, acq, VK_NULL_HANDLE, &idx);
        if (ar && ar != VK_SUBOPTIMAL_KHR) { printf("FAIL acquire frame %d -> %d\n", f, ar); return 1; }
        CHECK(ResetCommandBuffer(cb, 0));
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        CHECK(BeginCommandBuffer(cb, &cbi));
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, imgs[idx], range };
        CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
        last_g = (float)f / (FRAMES - 1);
        VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, views[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = {0.0f, last_g, 0.6f, 1.0f} } } };
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0, 0}, {WW, WH} }, 1, 0, 1, &att, NULL, NULL };
        CmdBeginRendering(cb, &ri);
        CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
        CmdDraw(cb, 3, 1, 0, 0);
        CmdEndRendering(cb);
        VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, imgs[idx], range };
        CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
        CHECK(EndCommandBuffer(cb));
        VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &acq, &wait, 1, &cb, 1, &done };
        CHECK(QueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &sc, &idx, NULL };
        VkResult pr = QueuePresentKHR(queue, &pi);
        if (pr && pr != VK_SUBOPTIMAL_KHR) { printf("FAIL present frame %d -> %d\n", f, pr); return 1; }
        CHECK(QueueWaitIdle(queue));
        if (f == 0) printf("first frame presented\n");
    }
    printf("%d frames presented\n", FRAMES);

    /* read back what the window actually shows */
    HDC dc = GetDC(hwnd);
    COLORREF tri = GetPixel(dc, 20, 20), bg = GetPixel(dc, 230, 230);
    int exp_g = 255; /* last frame: green 1.0; the swapchain format is sRGB, so blue 0.6 shows as about 204 */
    printf("window pixel (20,20)=%06lx (want 0000ff), (230,230)=%06lx (want ~cc%02x00)\n", (unsigned long)tri, (unsigned long)bg, exp_g);
    int tri_ok = (tri & 0xFF) > 250 && ((tri >> 8) & 0xFF) < 5 && ((tri >> 16) & 0xFF) < 5;
    int bg_ok = (int)(bg & 0xFF) < 5 && abs((int)((bg >> 8) & 0xFF) - exp_g) <= 3 && abs((int)((bg >> 16) & 0xFF) - 204) <= 3;
    printf("window readback: %s\n", (tri_ok && bg_ok) ? "PASS" : "FAIL (or not readable from this session)");
    if (hold) { DWORD end = GetTickCount() + 15000; while (GetTickCount() < end) { MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m); Sleep(20); } }
    return (tri_ok && bg_ok) ? 0 : 3;
}
