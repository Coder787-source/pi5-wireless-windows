/* Enumerates Vulkan devices through the Windows loader and prints what the driver reports. */
#include <windows.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

int main(void)
{
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) { printf("no vulkan-1.dll\n"); return 2; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pi5-vktest", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst;
    VkResult r = create(&ci, NULL, &inst);
    printf("vkCreateInstance: %d\n", r);
    if (r) return 1;
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    uint32_t n = 0;
    r = enumerate(inst, &n, NULL);
    printf("vkEnumeratePhysicalDevices: result %d, %u device(s)\n", r, n);
    VkPhysicalDevice devs[8];
    if (n > 8) n = 8;
    enumerate(inst, &n, devs);
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p;
        props(devs[i], &p);
        printf("  [%u] %s  type %d  api %u.%u.%u  vendor 0x%04x device 0x%04x  driver %u\n", i, p.deviceName, p.deviceType,
               VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion),
               p.vendorID, p.deviceID, p.driverVersion);
    }
    return 0;
}
