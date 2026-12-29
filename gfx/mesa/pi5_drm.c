/* The libdrm calls Mesa's V3D driver makes, carried to the Windows kernel driver
 * through D3DKMTEscape. Rendering is synchronous, so waits and fences are no-ops. */
#include <windows.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"
#include "mesa-abi.h"
#include "pi5_winsys.h"

typedef struct { UINT hAdapter; LUID luid; ULONG sources; BOOL regions; } AdapterInfo;
typedef struct { ULONG count; AdapterInfo *adapters; } EnumAdapters2;
typedef struct { union { UINT hAdapter; void *pAdapter; }; UINT flags; UINT hDevice; void *cmd; UINT cmdSize;
                 void *allocs; UINT allocCount; void *patches; UINT patchCount; } CreateDeviceArgs;
typedef struct { UINT hAdapter, hDevice; int type; UINT flags; void *data; UINT size; UINT hContext; } EscapeArgs;
typedef LONG (WINAPI *KmtFn)(void *);

#define SLAB_BYTES (16u << 20)
#define SLAB_PAGES (SLAB_BYTES >> 12)
#define MAX_SLABS PI5_MESA_BUFFERS
#define MAX_BOS 65536
/* The kernel wants at least this much tile memory; Mesa asks for less on small targets. */
#define TILE_MIN 16384u
typedef struct { uint32_t kernel, gpu; uint8_t *user; uint32_t pages; uint8_t used[SLAB_PAGES]; } Slab;
typedef struct { uint32_t gpu, size, slab, page, pages; uint8_t *user; int live; } Bo;

static KmtFn kmt_escape;
static UINT adapter, device;
static Slab *slabs[MAX_SLABS];
static Bo bos[MAX_BOS];
static CRITICAL_SECTION lock;
static char error_text[160];
static uint32_t hub_ident[4], core_ident[3];
static unsigned submits;
static int last_status;

const char *pi5_drm_error(void) { return error_text; }
unsigned pi5_drm_submits(void) { return submits; }
int pi5_drm_last_status(void) { return last_status; }

/* Returns 0, or -1 with errno set. */
static int escape(Pi5MesaEscape *p)
{
    EscapeArgs a = {0};
    p->Magic = PI5_MESA_MAGIC; p->Version = PI5_MESA_VERSION;
    a.hAdapter = adapter; a.hDevice = device; a.data = p; a.size = sizeof(*p);
    LONG status = kmt_escape(&a);
    if (status == 0) status = (LONG)p->Status;
    if (status != 0) {
        last_status = status;
        snprintf(error_text, sizeof(error_text), "operation %u failed, NTSTATUS 0x%08lx", p->Op, status);
        errno = EINVAL; return -1;
    }
    return 0;
}

int pi5_drm_open(void)
{
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    KmtFn enumerate = (KmtFn)(void *)GetProcAddress(gdi, "D3DKMTEnumAdapters2");
    KmtFn create = (KmtFn)(void *)GetProcAddress(gdi, "D3DKMTCreateDevice");
    kmt_escape = (KmtFn)(void *)GetProcAddress(gdi, "D3DKMTEscape");
    AdapterInfo list[16]; EnumAdapters2 e = {16, list};
    InitializeCriticalSection(&lock);
    if (!enumerate || !create || !kmt_escape || enumerate(&e) != 0) {
        snprintf(error_text, sizeof(error_text), "cannot list display adapters"); return -1;
    }
    for (ULONG i = 0; i < e.count; ++i) {
        CreateDeviceArgs c = {0}; Pi5MesaEscape q = {0};
        c.hAdapter = list[i].hAdapter;
        if (create(&c) != 0) continue;
        adapter = list[i].hAdapter; device = c.hDevice; q.Op = Pi5MesaQuery;
        if (escape(&q) == 0) {
            memcpy(hub_ident, q.HubIdent, sizeof(hub_ident)); memcpy(core_ident, q.CoreIdent, sizeof(core_ident));
            return 1;
        }
    }
    device = 0;
    if (!error_text[0]) snprintf(error_text, sizeof(error_text), "no adapter accepted the Mesa interface");
    return -1;
}

void pi5_drm_close(void)
{
    KmtFn destroy = (KmtFn)(void *)GetProcAddress(GetModuleHandleA("gdi32.dll"), "D3DKMTDestroyDevice");
    for (unsigned i = 0; i < MAX_SLABS; ++i) {
        if (!slabs[i]) continue;
        Pi5MesaEscape p = {0}; p.Op = Pi5MesaFree; p.Handle = slabs[i]->kernel;
        escape(&p); free(slabs[i]); slabs[i] = NULL;
    }
    if (device && destroy) destroy(&device);
    device = 0;
}

static Slab *slab_new(uint32_t pages)
{
    Slab *s = calloc(1, sizeof(*s)); Pi5MesaEscape p = {0};
    p.Op = Pi5MesaAlloc; p.Bytes = pages << 12;
    if (!s || escape(&p)) { free(s); return NULL; }
    s->kernel = p.Handle; s->gpu = p.GpuAddress; s->user = (uint8_t *)(uintptr_t)p.UserAddress; s->pages = pages;
    return s;
}

/* First fit. Requests larger than a slab get a buffer of their own. */
static int place(uint32_t pages, uint32_t *slab, uint32_t *page)
{
    int empty = -1;
    for (unsigned i = 0; i < MAX_SLABS; ++i) {
        Slab *s = slabs[i];
        if (!s) { if (empty < 0) empty = (int)i; continue; }
        if (s->pages != SLAB_PAGES) continue;
        uint32_t run = 0;
        for (uint32_t p = 0; p < SLAB_PAGES; ++p) {
            run = s->used[p] ? 0 : run + 1;
            if (run == pages) { *slab = i; *page = p + 1 - pages; memset(s->used + *page, 1, pages); return 0; }
        }
    }
    if (empty < 0) return -1;
    slabs[empty] = slab_new(pages > SLAB_PAGES ? pages : SLAB_PAGES);
    if (!slabs[empty]) return -1;
    if (slabs[empty]->pages == SLAB_PAGES) memset(slabs[empty]->used, 1, pages);
    *slab = (uint32_t)empty; *page = 0; return 0;
}

/* Serial numbers the kernel driver writes when it has copied a shared picture. */
static Slab *status_page;
static uint8_t status_used[1024];
int pi5_status_alloc(volatile uint32_t **cpu, uint32_t *gpu)
{
    int found = -1;
    EnterCriticalSection(&lock);
    if (!status_page) status_page = slab_new(1);
    for (int i = 0; status_page && i < 1024 && found < 0; ++i) if (!status_used[i]) found = i;
    if (found >= 0) {
        status_used[found] = 1;
        *cpu = (volatile uint32_t *)status_page->user + found; **cpu = 0;
        *gpu = status_page->gpu + (uint32_t)found * 4;
    }
    LeaveCriticalSection(&lock);
    return found;
}
void pi5_status_free(int slot)
{
    EnterCriticalSection(&lock);
    if (slot >= 0 && slot < 1024) status_used[slot] = 0;
    LeaveCriticalSection(&lock);
}

static Bo *lookup(uint32_t handle)
{
    return handle && handle < MAX_BOS && bos[handle].live ? &bos[handle] : NULL;
}

static int create_bo(struct drm_v3d_create_bo *a)
{
    uint32_t pages = (uint32_t)(((uint64_t)a->size + 4095) >> 12), handle = 1, slab, page;
    if (!pages) { errno = EINVAL; return -1; }
    if (pages < TILE_MIN >> 12) pages = TILE_MIN >> 12;
    while (handle < MAX_BOS && bos[handle].live) ++handle;
    if (handle == MAX_BOS || place(pages, &slab, &page)) { errno = ENOMEM; return -1; }
    Bo *b = &bos[handle];
    b->slab = slab; b->page = page; b->pages = pages; b->size = pages << 12; b->live = 1;
    b->gpu = slabs[slab]->gpu + (page << 12); b->user = slabs[slab]->user + ((size_t)page << 12);
    memset(b->user, 0, b->size);
    a->handle = handle; a->offset = b->gpu; return 0;
}

static int close_bo(uint32_t handle)
{
    Bo *b = lookup(handle);
    if (!b) { errno = EINVAL; return -1; }
    Slab *s = slabs[b->slab];
    if (s->pages == SLAB_PAGES) memset(s->used + b->page, 0, b->pages);
    else {
        Pi5MesaEscape p = {0}; p.Op = Pi5MesaFree; p.Handle = s->kernel;
        escape(&p); free(s); slabs[b->slab] = NULL;
    }
    b->live = 0; return 0;
}

static int get_param(struct drm_v3d_get_param *a)
{
    switch (a->param) {
    case DRM_V3D_PARAM_V3D_HUB_IDENT1: a->value = hub_ident[1]; return 0;
    case DRM_V3D_PARAM_V3D_HUB_IDENT2: a->value = hub_ident[2]; return 0;
    case DRM_V3D_PARAM_V3D_HUB_IDENT3: a->value = hub_ident[3]; return 0;
    case DRM_V3D_PARAM_V3D_CORE0_IDENT0: a->value = core_ident[0]; return 0;
    case DRM_V3D_PARAM_V3D_CORE0_IDENT1: a->value = core_ident[1]; return 0;
    case DRM_V3D_PARAM_V3D_CORE0_IDENT2: a->value = core_ident[2]; return 0;
    case DRM_V3D_PARAM_GLOBAL_RESET_COUNTER: errno = EINVAL; return -1;
#ifdef PI5_VULKAN
    /* v3dv insists on these. Rendering jobs go through SUBMIT_CL; the others are not
     * carried to the kernel driver yet and fail when used. */
    case DRM_V3D_PARAM_SUPPORTS_TFU:
    case DRM_V3D_PARAM_SUPPORTS_CSD:
    case DRM_V3D_PARAM_SUPPORTS_CACHE_FLUSH:
    case DRM_V3D_PARAM_SUPPORTS_MULTISYNC_EXT: a->value = 1; return 0;
#endif
    default: a->value = 0; return 0;
    }
}

/* Diagnosis: PI5_MESA_DUMP=1 writes every job, with the memory it uses, to
 * pi5-job-<n>.bin in the current folder. PI5_MESA_DRY=1 then skips the GPU. */
static int enabled(const char *name)
{
    char value[4];
    return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
}

static void dump_job(const Pi5MesaEscape *p)
{
    char name[40]; snprintf(name, sizeof(name), "pi5-job-%u.bin", submits);
    FILE *f = fopen(name, "wb");
    if (!f) return;
    uint32_t head[8] = {0x4a354950, p->BclStart, p->BclEnd, p->RclStart, p->RclEnd,
                        p->TileAllocAddress, p->TileAllocBytes, p->TileStateAddress};
    fwrite(head, sizeof(head), 1, f);
    for (unsigned i = 1; i < MAX_BOS; ++i) {
        if (!bos[i].live) continue;
        uint32_t block[2] = {bos[i].gpu, bos[i].size};
        fwrite(block, sizeof(block), 1, f); fwrite(bos[i].user, 1, bos[i].size, f);
    }
    fclose(f);
}

static int submit_cl(const struct drm_v3d_submit_cl *a)
{
    Pi5MesaEscape p = {0};
    p.Op = Pi5MesaSubmit;
    p.BclStart = a->bcl_start; p.BclEnd = a->bcl_end; p.RclStart = a->rcl_start; p.RclEnd = a->rcl_end;
    p.TileAllocAddress = a->qma; p.TileAllocBytes = a->qms && a->qms < TILE_MIN ? TILE_MIN : a->qms; p.TileStateAddress = a->qts;
    MemoryBarrier();
    ++submits;
    if (enabled("PI5_MESA_DUMP")) dump_job(&p);
    if (enabled("PI5_MESA_DRY")) return 0;
    int r = escape(&p);
    if (r) fprintf(stderr, "pi5: submit bcl %08x-%08x rcl %08x-%08x tile %08x/%u state %08x: %s\n",
                   p.BclStart, p.BclEnd, p.RclStart, p.RclEnd, p.TileAllocAddress, p.TileAllocBytes,
                   p.TileStateAddress, error_text);
    return r;
}

static int ioctl_locked(unsigned long request, void *arg)
{
    switch (request) {
    case DRM_IOCTL_V3D_CREATE_BO: return create_bo(arg);
    case DRM_IOCTL_V3D_MMAP_BO: {
        struct drm_v3d_mmap_bo *a = arg; Bo *b = lookup(a->handle);
        if (!b) break;
        a->offset = (uint64_t)(uintptr_t)b->user; return 0; }
    case DRM_IOCTL_V3D_GET_BO_OFFSET: {
        struct drm_v3d_get_bo_offset *a = arg; Bo *b = lookup(a->handle);
        if (!b) break;
        a->offset = b->gpu; return 0; }
    case DRM_IOCTL_V3D_WAIT_BO: return 0;
    case DRM_IOCTL_V3D_GET_PARAM: return get_param(arg);
    case DRM_IOCTL_V3D_SUBMIT_CL: return submit_cl(arg);
    case DRM_IOCTL_GEM_CLOSE: return close_bo(((struct drm_gem_close *)arg)->handle);
    }
    errno = EINVAL; return -1;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
    (void)fd;
    EnterCriticalSection(&lock);
    int r = ioctl_locked(request, arg);
    LeaveCriticalSection(&lock);
    return r;
}

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) { (void)fd; (void)flags; *handle = 1; return 0; }
int drmSyncobjDestroy(int fd, uint32_t handle) { (void)fd; (void)handle; return 0; }
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout, unsigned flags, uint32_t *first)
{ (void)fd; (void)handles; (void)count; (void)timeout; (void)flags; if (first) *first = 0; return 0; }
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *file)
{ (void)fd; (void)handle; *file = _open("NUL", _O_RDONLY); return *file < 0 ? -1 : 0; }
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int file) { (void)fd; (void)handle; (void)file; return 0; }
int drmPrimeFDToHandle(int fd, int prime, uint32_t *handle) { (void)fd; (void)prime; (void)handle; errno = EINVAL; return -1; }
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime)
{ (void)fd; (void)handle; (void)flags; (void)prime; errno = EINVAL; return -1; }
