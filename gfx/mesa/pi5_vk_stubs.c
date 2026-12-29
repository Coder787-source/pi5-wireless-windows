/* Pieces of Mesa's Linux-only Vulkan runtime that the Windows build replaces.
 * Rendering is synchronous, so every synchronisation object is already signalled. */
#include "vk_device.h"
#include "vk_sync.h"
#include "vk_sync_dummy.h"
#include "vk_drm_syncobj.h"
#include "wsi_common_drm.h"

struct vk_sync_type vk_drm_syncobj_get_type(int drm_fd)
{
    (void)drm_fd;
    return vk_sync_dummy_type;
}

VkResult vk_drm_syncobj_copy_payloads(struct vk_device *device, uint32_t wait_count,
                                      const struct vk_sync_wait *waits, uint32_t signal_count,
                                      const struct vk_sync_signal *signals)
{
    (void)device; (void)wait_count; (void)waits; (void)signal_count; (void)signals;
    return VK_SUCCESS;
}

bool wsi_common_drm_devices_equal(int fd_a, int fd_b) { return fd_a == fd_b; }
