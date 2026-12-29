#pragma once
/* Minimal libdrm interface for the Windows port, implemented in pi5_drm.c. */
#include <stdint.h>
#include <stddef.h>
#include "drm-uapi/drm.h"
#define DRM_SYNCOBJ_CREATE_SIGNALED (1 << 0)
#ifndef DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL (1 << 0)
#endif
int drmIoctl(int fd, unsigned long request, void *arg);
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
int drmSyncobjDestroy(int fd, uint32_t handle);
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout_nsec, unsigned flags, uint32_t *first);
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file);
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* Device identification helpers used by Mesa's Vulkan driver. */
typedef struct _drmVersion {
    int version_major, version_minor, version_patchlevel;
    int name_len; char *name;
    int date_len; char *date;
    int desc_len; char *desc;
} drmVersion, *drmVersionPtr;
static inline drmVersionPtr drmGetVersion(int fd) { static drmVersion v = {1, 0, 0, 3, "v3d", 0, "", 0, ""}; (void)fd; return &v; }
static inline void drmFreeVersion(drmVersionPtr v) { (void)v; }
static inline int drmIsKMS(int fd) { (void)fd; return 0; }
#ifndef major
#define major(dev) 0
#define minor(dev) 0
#endif
