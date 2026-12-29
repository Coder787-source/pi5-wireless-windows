/* Dumps the Vulkan device's extensions, features and limits that matter for ANGLE's OpenGL ES 3.0 decision. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkinfo", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst;
    if (((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst)) { printf("no instance\n"); return 1; }
    uint32_t n = 1; VkPhysicalDevice pd;
    ((PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices"))(inst, &n, &pd);
    PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFeatures2 gf2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    PFN_vkEnumerateDeviceExtensionProperties ext = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");

    VkPhysicalDeviceProvokingVertexPropertiesEXT pvp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT };
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &pvp };
    gp2(pd, &p2);
    const VkPhysicalDeviceLimits *l = &p2.properties.limits;
    printf("INFO device %s apiVersion %u.%u.%u\n", p2.properties.deviceName, VK_VERSION_MAJOR(p2.properties.apiVersion), VK_VERSION_MINOR(p2.properties.apiVersion), VK_VERSION_PATCH(p2.properties.apiVersion));
    printf("INFO standardSampleLocations %u (ANGLE needs 1)\n", l->standardSampleLocations);
    printf("INFO maxVertexOutputComponents %u maxFragmentInputComponents %u (ES3 needs >= 64 / 60 after ANGLE reservations)\n", l->maxVertexOutputComponents, l->maxFragmentInputComponents);
    printf("INFO maxPerStageDescriptorUniformBuffers %u maxPerStageDescriptorStorageBuffers %u maxPerStageDescriptorSamplers %u maxPerStageDescriptorSampledImages %u\n",
           l->maxPerStageDescriptorUniformBuffers, l->maxPerStageDescriptorStorageBuffers, l->maxPerStageDescriptorSamplers, l->maxPerStageDescriptorSampledImages);
    printf("INFO maxUniformBufferRange %u maxColorAttachments %u maxVertexInputAttributes %u maxVertexInputBindings %u maxVertexInputAttributeOffset %u\n",
           l->maxUniformBufferRange, l->maxColorAttachments, l->maxVertexInputAttributes, l->maxVertexInputBindings, l->maxVertexInputAttributeOffset);
    printf("INFO provokingVertexModePerPipeline %u transformFeedbackPreservesProvokingVertex %u\n", pvp.provokingVertexModePerPipeline, pvp.transformFeedbackPreservesTriangleFanProvokingVertex);

    VkPhysicalDeviceProvokingVertexFeaturesEXT pvf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT };
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT u8 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT, &pvf };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &u8 };
    gf2(pd, &f2);
    VkPhysicalDeviceFeatures *f = &f2.features;
    printf("INFO independentBlend %u vertexPipelineStoresAndAtomics %u fragmentStoresAndAtomics %u fullDrawIndexUint32 %u drawIndirectFirstInstance %u textureCompressionETC2 %u\n",
           f->independentBlend, f->vertexPipelineStoresAndAtomics, f->fragmentStoresAndAtomics, f->fullDrawIndexUint32, f->drawIndirectFirstInstance, f->textureCompressionETC2);
    printf("INFO provokingVertexLast %u indexTypeUint8 %u\n", pvf.provokingVertexLast, u8.indexTypeUint8);

    uint32_t en = 0; ext(pd, NULL, &en, NULL);
    VkExtensionProperties *e = malloc(en * sizeof(*e)); ext(pd, NULL, &en, e);
    printf("INFO %u device extensions:", en);
    for (uint32_t i = 0; i < en; ++i) printf(" %s", e[i].extensionName);
    printf("\n");
    return 0;
}
