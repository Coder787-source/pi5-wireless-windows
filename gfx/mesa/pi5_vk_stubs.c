/* Pieces of Mesa's Linux-only Vulkan runtime that the Windows build replaces.
 * Rendering is synchronous, so every synchronisation object is already signalled. */
#include "vk_device.h"
#include "vk_sync.h"
#include "vk_sync_dummy.h"
#include "vk_drm_syncobj.h"
#include "wsi_common_drm.h"

/* A synchronisation object that is always signalled: every job is finished before its
 * submit call returns. It has the layout of a DRM syncobj because v3dv reads the handle
 * out of it (the handle is not used for anything here). */
static VkResult pi5_sync_init(struct vk_device *d, struct vk_sync *s, uint64_t v)
{ (void)d; (void)v; container_of(s, struct vk_drm_syncobj, base)->syncobj = 1; return VK_SUCCESS; }
void vk_drm_syncobj_finish(struct vk_device *d, struct vk_sync *s) { (void)d; (void)s; }
static VkResult pi5_sync_signal(struct vk_device *d, struct vk_sync *s, uint64_t v)
{ (void)d; (void)s; (void)v; return VK_SUCCESS; }
static VkResult pi5_sync_reset(struct vk_device *d, struct vk_sync *s)
{ (void)d; (void)s; return VK_SUCCESS; }
static VkResult pi5_sync_move(struct vk_device *d, struct vk_sync *dst, struct vk_sync *src)
{ (void)d; container_of(dst, struct vk_drm_syncobj, base)->syncobj = container_of(src, struct vk_drm_syncobj, base)->syncobj; return VK_SUCCESS; }
static VkResult pi5_sync_wait_many(struct vk_device *d, uint32_t n, const struct vk_sync_wait *w,
                                   enum vk_sync_wait_flags f, uint64_t t)
{ (void)d; (void)n; (void)w; (void)f; (void)t; return VK_SUCCESS; }

struct vk_sync_type vk_drm_syncobj_get_type(int drm_fd)
{
    (void)drm_fd;
    struct vk_sync_type type = {
        .size = sizeof(struct vk_drm_syncobj),
        .features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT | VK_SYNC_FEATURE_GPU_MULTI_WAIT |
                    VK_SYNC_FEATURE_CPU_WAIT | VK_SYNC_FEATURE_CPU_RESET | VK_SYNC_FEATURE_CPU_SIGNAL |
                    VK_SYNC_FEATURE_WAIT_ANY | VK_SYNC_FEATURE_WAIT_PENDING,
        .init = pi5_sync_init, .finish = vk_drm_syncobj_finish, .signal = pi5_sync_signal,
        .reset = pi5_sync_reset, .move = pi5_sync_move, .wait_many = pi5_sync_wait_many,
    };
    return type;
}

VkResult vk_drm_syncobj_copy_payloads(struct vk_device *device, uint32_t wait_count,
                                      const struct vk_sync_wait *waits, uint32_t signal_count,
                                      const struct vk_sync_signal *signals)
{
    (void)device; (void)wait_count; (void)waits; (void)signal_count; (void)signals;
    return VK_SUCCESS;
}

bool wsi_common_drm_devices_equal(int fd_a, int fd_b) { return fd_a == fd_b; }
