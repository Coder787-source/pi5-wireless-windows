/* The libdrm calls Mesa's V3D driver makes, carried to RasPutWin's graphics driver
 * (vc7km) through the normal Windows display-driver interface (D3DKMT). Memory is
 * allocated as WDDM allocations and mapped into the GPU address space; jobs are
 * written as command packets and submitted with D3DKMTSubmitCommand. Every job is
 * waited for before the call returns, so sync objects stay dummies.
 *
 * The packet layout comes from RasPutWin's vc7_abi.h (BSD-2-Clause-Patent). */
#include <windows.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifndef NTSTATUS
typedef LONG NTSTATUS;
#endif
#include <d3dkmthk.h>
#include "xf86drm.h"
#include "drm-uapi/v3d_drm.h"
#include "vc7_abi.h"
#include "pi5_winsys.h"

#define KMT_FUNCS(X) \
    X(EnumAdapters2) X(QueryAdapterInfo) X(CloseAdapter) X(CreateDevice) X(DestroyDevice) \
    X(CreatePagingQueue) X(DestroyPagingQueue) X(CreateContextVirtual) X(DestroyContext) \
    X(CreateSynchronizationObject2) X(DestroySynchronizationObject) X(CreateAllocation2) \
    X(DestroyAllocation2) X(MakeResident) X(Evict) X(MapGpuVirtualAddress) X(Lock2) X(Unlock2) \
    X(SubmitCommand) X(SignalSynchronizationObjectFromGpu2) X(WaitForSynchronizationObjectFromCpu)
#define DECLARE(n) static __typeof__(&D3DKMT##n) k##n;
KMT_FUNCS(DECLARE)

#define SLAB_BYTES (16u << 20)
#define SLAB_PAGES (SLAB_BYTES >> 12)
#define MAX_SLABS 192
#define MAX_BOS 65536
#define TILE_MIN 16384u
#define JOB_TIMEOUT_MS 10000
typedef struct {
    D3DKMT_HANDLE resource, alloc;
    uint32_t gpu, pages;
    uint8_t *user;
    uint8_t used[SLAB_PAGES];
} Slab;
typedef struct { uint32_t gpu, size, slab, page, pages; uint8_t *user; int live; } Bo;

static D3DKMT_HANDLE adapter, device, paging_queue, paging_sync, context, fence_object;
static HANDLE wait_event;
static UINT64 fence_value;
static Slab *slabs[MAX_SLABS];
static Bo bos[MAX_BOS];
static Slab *command_slab;
static CRITICAL_SECTION lock;
static char error_text[200];
static unsigned last_opcode, submits;
static uint32_t hub_ident[4], core_ident[3];
static int last_status;
static int opened;

const char *pi5_drm_error(void) { return error_text; }
unsigned pi5_drm_submits(void) { return submits; }
int pi5_drm_last_status(void) { return last_status; }

static void fail(const char *what, NTSTATUS status)
{
    last_status = (int)status;
    snprintf(error_text, sizeof(error_text), "%s failed, NTSTATUS 0x%08lx", what, (unsigned long)status);
    /* Applications without a console (Dolphin, PPSSPP) never show stderr, so keep a record of failures. */
    FILE *lf = fopen("C:\\Pi5\\vulkan\\errors.log", "a");
    if (lf) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(lf, "%02u:%02u:%02u pid %lu %s (NTSTATUS 0x%08lx) last opcode %u, job #%u\n", t.wHour, t.wMinute, t.wSecond,
                GetCurrentProcessId(), what, (unsigned long)status, last_opcode, submits);
        fclose(lf);
    }
}

static int wait_fence(D3DKMT_HANDLE sync, UINT64 value)
{
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {0};
    if (!sync || !value) return 0;
    w.hDevice = device; w.ObjectCount = 1; w.ObjectHandleArray = &sync; w.FenceValueArray = &value;
    w.hAsyncEvent = wait_event;
    NTSTATUS st = kWaitForSynchronizationObjectFromCpu(&w);
    if (st >= 0 && WaitForSingleObject(wait_event, JOB_TIMEOUT_MS) != WAIT_OBJECT_0) st = (NTSTATUS)0xC0000102;
    if (st < 0) { fail("fence wait", st); return -1; }
    return 0;
}

/* Allocates, makes resident, maps into the GPU address space and into this process.
 * Memory stays mapped for the life of the slab. */
static Slab *slab_new(uint32_t pages)
{
    Slab *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    pages = (pages + 15) & ~15u; /* 64 KB steps */
    uint64_t bytes = (uint64_t)pages << 12;
    VC7_ALLOC_PRIV priv = {0};
    priv.Magic = VC7_ALLOC_PRIV_MAGIC; priv.Version = VC7_ALLOC_PRIV_VERSION;
    priv.Tier = Vc7TierWriteCombined; priv.SizeBytes = bytes;
    priv.Width = 16384; priv.Height = (ULONG)(bytes / 65536); priv.PitchBytes = 65536;
    priv.Format = D3DDDIFMT_A8R8G8B8;
    D3DDDI_ALLOCATIONINFO2 ai = {0};
    ai.pPrivateDriverData = &priv; ai.PrivateDriverDataSize = sizeof(priv);
    D3DKMT_CREATEALLOCATION ca = {0};
    ca.hDevice = device; ca.NumAllocations = 1; ca.pAllocationInfo2 = &ai;
    NTSTATUS st = kCreateAllocation2(&ca);
    if (st < 0) { fail("allocation", st); free(s); return NULL; }
    s->resource = ca.hResource; s->alloc = ai.hAllocation; s->pages = pages;

    D3DDDI_MAKERESIDENT mr = {0};
    mr.hPagingQueue = paging_queue; mr.NumAllocations = 1; mr.AllocationList = &s->alloc;
    st = kMakeResident(&mr);
    if (st < 0 && st != (NTSTATUS)0x103) { fail("make resident", st); goto bad; }
    if (st == (NTSTATUS)0x103 && wait_fence(paging_sync, mr.PagingFenceValue)) goto bad;

    D3DDDI_MAPGPUVIRTUALADDRESS map = {0};
    map.hPagingQueue = paging_queue; map.MinimumAddress = VC7_USER_GPU_VA_MIN; map.MaximumAddress = VC7_USER_GPU_VA_LIMIT;
    map.hAllocation = s->alloc; map.SizeInPages = pages; map.Protection.Write = 1;
    st = kMapGpuVirtualAddress(&map);
    if (st < 0 && st != (NTSTATUS)0x103) { fail("map GPU address", st); goto bad; }
    if (st == (NTSTATUS)0x103 && wait_fence(paging_sync, map.PagingFenceValue)) goto bad;
    if (map.VirtualAddress >= 0x80000000ull) { fail("GPU address above 2 GB", (NTSTATUS)0xC0000005); goto bad; }
    s->gpu = (uint32_t)map.VirtualAddress;

    D3DKMT_LOCK2 lk = {0};
    lk.hDevice = device; lk.hAllocation = s->alloc;
    st = kLock2(&lk);
    if (st < 0 || !lk.pData) { fail("lock", st < 0 ? st : (NTSTATUS)0xC0000005); goto bad; }
    s->user = lk.pData;
    return s;
bad:
    {
        D3DKMT_DESTROYALLOCATION2 da = {0};
        da.hDevice = device; da.hResource = s->resource; da.phAllocationList = &s->alloc; da.AllocationCount = 1;
        kDestroyAllocation2(&da);
    }
    free(s); return NULL;
}

static void slab_free(Slab *s)
{
    if (!s) return;
    D3DKMT_UNLOCK2 ul = {0}; ul.hDevice = device; ul.hAllocation = s->alloc; kUnlock2(&ul);
    D3DKMT_EVICT ev = {0}; ev.hDevice = device; ev.NumAllocations = 1; ev.AllocationList = &s->alloc; kEvict(&ev);
    D3DKMT_DESTROYALLOCATION2 da = {0};
    da.hDevice = device; da.hResource = s->resource; da.phAllocationList = &s->alloc; da.AllocationCount = 1;
    kDestroyAllocation2(&da);
    free(s);
}

static int run_packet(VC7_CMD_PACKET *pkt, const char *what);
static int enabled(const char *name);
static void selftest_cl(void);

/* PI5_MESA_SELFTEST=1: fills memory with the GPU and checks what the CPU sees. */
static void selftest(void)
{
    Slab *s = slab_new(16);
    if (!s) { fprintf(stderr, "pi5 selftest: no memory\n"); return; }
    memset(s->user, 0xEE, 65536);
    VC7_CMD_PACKET p = {0};
    p.Opcode = Vc7CmdFill32; p.u.Fill32.DstGpuVa = s->gpu + 0x1000; p.u.Fill32.ByteCount = 4096; p.u.Fill32.FillPattern = 0x12345678;
    int r = run_packet(&p, "selftest fill");
    uint32_t seen = *(volatile uint32_t *)(s->user + 0x1000), before = *(volatile uint32_t *)s->user;
    fprintf(stderr, "pi5 selftest: fill result %d, word at +0x1000 = %08x (want 12345678), word at +0 = %08x (want eeeeeeee)\n", r, seen, before);
    D3DKMT_UNLOCK2 ul = {0}; ul.hDevice = device; ul.hAllocation = s->alloc; kUnlock2(&ul);
    D3DKMT_LOCK2 lk = {0}; lk.hDevice = device; lk.hAllocation = s->alloc;
    NTSTATUS st = kLock2(&lk);
    if (st >= 0 && lk.pData) {
        fprintf(stderr, "pi5 selftest: after unlock and lock, word at +0x1000 = %08x (pointer %s)\n",
                *(volatile uint32_t *)((uint8_t *)lk.pData + 0x1000), lk.pData == s->user ? "unchanged" : "changed");
        s->user = lk.pData;
    }
    slab_free(s);
}


/* The same hand-written job RasPutWin's own test uses (clears 64x64 pixels), to tell a problem
 * with the way jobs are submitted from a problem with the jobs Mesa builds. */
static void selftest_cl(void)
{
    Slab *s = slab_new(64);
    if (!s) return;
    memset(s->user, 0, 64 * 4096);
    uint8_t *cl = s->user; uint32_t clGpu = s->gpu;
    uint32_t qma = s->gpu + 0x10000, qts = s->gpu + 0x20000, rt = s->gpu + 0x30000;
    uint32_t *pix = (uint32_t *)(s->user + 0x30000);
    for (int i = 0; i < 64 * 64; ++i) pix[i] = 0xDEADC0DE;
    static const uint8_t bcl[13] = { 119, 0, 120, (1 << 4) | (1 << 2), (3 << 3) | 3, 0, 0, 63, 0, 63, 0, 6, 4 };
    memcpy(cl, bcl, sizeof(bcl));
    uint8_t *ind = cl + 0x800, *rcl = cl + 0x1000;
    uint32_t indStart = clGpu + 0x800, indEnd = indStart + 26, clear = 0xFF33AA55, zone = 0x3F800000, stride = 256u << 4;
    uint8_t t[26] = { 125, 26, 56, 2, 54, 0, 0, 0, 0, 21, 0, 29, 0x00, 0xB0, 0x05, (uint8_t)stride, (uint8_t)(stride >> 8), (uint8_t)(stride >> 16), 0, 0, 0, 0, 0, 0, 27, 18 };
    memcpy(t + 20, &rt, 4); memcpy(ind, t, 26);
    static const uint8_t cfgCommon[9] = { 121, 0x00, 64, 0, 64, 0, 0x40, 0xB8, 0x01 };
    static const uint8_t cfgRtHead[5] = { 121, 0x02, 0x00, (uint8_t)(31u << 2), (uint8_t)(8u << 3) };
    static const uint8_t cfgZsHead[3] = { 121, 0x01, 0x00 };
    static const uint8_t initBlk[2] = { 126, 0x05 }, superCfg[9] = { 122, 0, 0, 1, 1, 1, 0x10, 0, 0 };
    static const uint8_t dummy[20] = { 124, 0, 0, 0, 26, 29, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 25, 27 };
    uint32_t n = 0;
    memcpy(rcl + n, cfgCommon, 9); n += 9; memcpy(rcl + n, cfgRtHead, 5); n += 5; memcpy(rcl + n, &clear, 4); n += 4;
    memcpy(rcl + n, cfgZsHead, 3); n += 3; memcpy(rcl + n, &zone, 4); n += 4; rcl[n++] = 0; rcl[n++] = 0;
    memcpy(rcl + n, initBlk, 2); n += 2; memcpy(rcl + n, superCfg, 9); n += 9;
    memcpy(rcl + n, dummy, 20); n += 20; memcpy(rcl + n, dummy, 20); n += 20;
    rcl[n++] = 19; rcl[n++] = 123; memcpy(rcl + n, &qma, 4); n += 4; rcl[n++] = 20;
    memcpy(rcl + n, &indStart, 4); n += 4; memcpy(rcl + n, &indEnd, 4); n += 4;
    rcl[n++] = 23; rcl[n++] = 0; rcl[n++] = 0; rcl[n++] = 13;
    for (int variant = 0; variant < 2; ++variant) {
        VC7_CMD_PACKET p = {0};
        p.Opcode = Vc7CmdClSubmit;
        p.u.Cl.BclStartVa = clGpu; p.u.Cl.BclEndVa = clGpu + 13;
        p.u.Cl.RclStartVa = clGpu + 0x1000; p.u.Cl.RclEndVa = clGpu + 0x1000 + n;
        p.u.Cl.QmaVa = qma; p.u.Cl.QmsBytes = 32768; p.u.Cl.QtsVa = qts;
        if (variant == 1) { p.Flags = VC7_CMD_FLAG_DST_CACHED; p.u.Cl.TargetGpuVa = rt; p.u.Cl.TargetBytes = 16384; }
        int r = run_packet(&p, "selftest render");
        uint32_t bad = 0; for (int i = 0; i < 64 * 64; ++i) if (pix[i] != clear) ++bad;
        fprintf(stderr, "pi5 selftest: hand-written render job%s: result %d, first pixel %08x, %u of 4096 pixels wrong\n",
                variant ? " with target range" : "", r, pix[0], bad);
        for (int i = 0; i < 64 * 64; ++i) pix[i] = 0xDEADC0DE;
    }
    slab_free(s);
}

int pi5_drm_open(void)
{
    if (opened) return opened;
    InitializeCriticalSection(&lock);
    HMODULE gdi = LoadLibraryA("gdi32.dll");
#define LOAD(n) if (!(k##n = (__typeof__(k##n))(void *)GetProcAddress(gdi, "D3DKMT" #n))) { \
        snprintf(error_text, sizeof(error_text), "gdi32 has no D3DKMT" #n); return -1; }
    KMT_FUNCS(LOAD)
    D3DKMT_ADAPTERINFO infos[16] = {0};
    D3DKMT_ENUMADAPTERS2 ea = {0};
    ea.NumAdapters = 16; ea.pAdapters = infos;
    NTSTATUS st = kEnumAdapters2(&ea);
    if (st < 0) { fail("listing adapters", st); return -1; }
    for (ULONG i = 0; i < ea.NumAdapters; ++i) {
        uint32_t info[32] = {0};
        D3DKMT_QUERYADAPTERINFO q = {0};
        q.hAdapter = infos[i].hAdapter; q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        q.pPrivateDriverData = info; q.PrivateDriverDataSize = sizeof(info);
        if (kQueryAdapterInfo(&q) >= 0 && info[0] == VC7_UMD_INFO_MAGIC) {
            adapter = infos[i].hAdapter;
            memcpy(hub_ident, &info[4], sizeof(hub_ident));
            memcpy(core_ident, &info[8], sizeof(core_ident));
        }
    }
    for (ULONG i = 0; i < ea.NumAdapters; ++i)
        if (infos[i].hAdapter != adapter) { D3DKMT_CLOSEADAPTER c = { infos[i].hAdapter }; kCloseAdapter(&c); }
    if (!adapter) { snprintf(error_text, sizeof(error_text), "no RasPutWin graphics adapter"); return -1; }

    D3DKMT_CREATEDEVICE cd = {0};
    cd.hAdapter = adapter;
    if ((st = kCreateDevice(&cd)) < 0) { fail("create device", st); return -1; }
    device = cd.hDevice;
    D3DKMT_CREATEPAGINGQUEUE pq = {0};
    pq.hDevice = device; pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if ((st = kCreatePagingQueue(&pq)) < 0) { fail("create paging queue", st); return -1; }
    paging_queue = pq.hPagingQueue; paging_sync = pq.hSyncObject;
    D3DKMT_CREATECONTEXTVIRTUAL cc = {0};
    cc.hDevice = device; cc.NodeOrdinal = 0; cc.EngineAffinity = 1;
    if ((st = kCreateContextVirtual(&cc)) < 0) { fail("create context", st); return -1; }
    context = cc.hContext;
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cs = {0};
    cs.hDevice = device; cs.Info.Type = D3DDDI_MONITORED_FENCE;
    if ((st = kCreateSynchronizationObject2(&cs)) < 0) { fail("create fence", st); return -1; }
    fence_object = cs.hSyncObject;
    wait_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    command_slab = slab_new(16);
    if (!command_slab) return -1;
    opened = 1;
    if (enabled("PI5_MESA_SELFTEST")) { selftest(); selftest_cl(); }
    return 1;
}

void pi5_drm_close(void)
{
    for (unsigned i = 0; i < MAX_SLABS; ++i) { slab_free(slabs[i]); slabs[i] = NULL; }
    slab_free(command_slab); command_slab = NULL;
    if (fence_object) { D3DKMT_DESTROYSYNCHRONIZATIONOBJECT d = { fence_object }; kDestroySynchronizationObject(&d); }
    if (context) { D3DKMT_DESTROYCONTEXT d = { context }; kDestroyContext(&d); }
    if (paging_queue) { D3DDDI_DESTROYPAGINGQUEUE d = { paging_queue }; kDestroyPagingQueue(&d); }
    if (device) { D3DKMT_DESTROYDEVICE d = { device }; kDestroyDevice(&d); }
    fence_object = context = paging_queue = device = 0; opened = 0;
}

/* First fit. Requests larger than a slab get an allocation of their own. */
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

int pi5_status_alloc(volatile uint32_t **cpu, uint32_t *gpu) { (void)cpu; (void)gpu; return -1; }
void pi5_status_free(int slot) { (void)slot; }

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
    else { slab_free(s); slabs[b->slab] = NULL; }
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
    case DRM_V3D_PARAM_SUPPORTS_TFU:
    case DRM_V3D_PARAM_SUPPORTS_CSD:
    case DRM_V3D_PARAM_SUPPORTS_CACHE_FLUSH:
    case DRM_V3D_PARAM_SUPPORTS_MULTISYNC_EXT: a->value = 1; return 0;
    default: a->value = 0; return 0;
    }
}

/* Bytes from this GPU address to the end of the mapping it lies in (0 if none). */
static uint64_t span_from(uint32_t address, uint64_t cap)
{
    for (unsigned i = 0; i < MAX_SLABS; ++i) {
        Slab *s = slabs[i];
        if (!s) continue;
        uint64_t end = (uint64_t)s->gpu + ((uint64_t)s->pages << 12);
        if (address >= s->gpu && address < end) return end - address < cap ? end - address : cap;
    }
    return 0;
}


static const uint8_t *cpu_ptr(uint64_t gpu)
{
    for (unsigned i = 0; i < MAX_SLABS; ++i) {
        Slab *s = slabs[i];
        if (s && gpu >= s->gpu && gpu < (uint64_t)s->gpu + ((uint64_t)s->pages << 12)) return s->user + (gpu - s->gpu);
    }
    return NULL;
}

static void hex(const char *label, uint64_t start, uint64_t end, unsigned max)
{
    const uint8_t *p = cpu_ptr(start);
    if (!p || end <= start) return;
    unsigned n = (unsigned)(end - start); if (n > max) n = max;
    fprintf(stderr, "pi5:   %s (%u bytes):", label, (unsigned)(end - start));
    for (unsigned i = 0; i < n; ++i) fprintf(stderr, " %02x", p[i]);
    fprintf(stderr, "\n"); fflush(stderr);
}

static int enabled(const char *name)
{
    char value[4];
    return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
}

/* Optional job statistics (PI5_MESA_STATS=1): appends a summary line to C:\Pi5\vulkan\stats.log every two seconds. */
static struct { unsigned long long n, ticks, submit_ticks, wait_ticks; } stat_op[16];
static LONGLONG stat_last;
static int stats_on = -1;
static LONGLONG qpc(void) { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }
static void stats_flush(LONGLONG now)
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    FILE *fp = fopen("C:\\Pi5\\vulkan\\stats.log", "a");
    if (fp) {
        static const char *names[] = { "nop", "tfu", "fill", "csd", "cl" };
        fprintf(fp, "pid %lu:", GetCurrentProcessId());
        for (int i = 1; i <= 4; ++i)
            if (stat_op[i].n)
                fprintf(fp, " %s n=%llu avg=%.2fms (submit %.2f wait %.2f) total=%.0fms", names[i], stat_op[i].n,
                        1000.0 * stat_op[i].ticks / f.QuadPart / stat_op[i].n, 1000.0 * stat_op[i].submit_ticks / f.QuadPart / stat_op[i].n,
                        1000.0 * stat_op[i].wait_ticks / f.QuadPart / stat_op[i].n, 1000.0 * stat_op[i].ticks / f.QuadPart);
        fprintf(fp, "\n"); fclose(fp);
    }
    memset(stat_op, 0, sizeof(stat_op)); stat_last = now;
}

/* Writes one packet, submits it and waits for the GPU. Returns 0, or -1 with errno set. */
static int run_packet(VC7_CMD_PACKET *pkt, const char *what)
{
    VC7_CMD_STREAM_HEADER hdr;
    hdr.Magic = VC7_CMD_STREAM_MAGIC; hdr.Version = VC7_CMD_STREAM_VERSION; hdr.PacketCount = 1;
    hdr.TotalBytes = (ULONG)(sizeof(hdr) + sizeof(*pkt));
    pkt->SizeBytes = sizeof(*pkt);
    memcpy(command_slab->user, &hdr, sizeof(hdr));
    memcpy(command_slab->user + sizeof(hdr), pkt, sizeof(*pkt));
    __asm__ volatile("dsb sy" ::: "memory");
    ++submits; last_opcode = pkt->Opcode;
    if (enabled("PI5_MESA_TRACE")) {
        if (pkt->Opcode == Vc7CmdClSubmit)
            fprintf(stderr, "pi5: %s #%u bcl %llx-%llx rcl %llx-%llx qma %llx/%u qts %x/%u\n", what, submits,
                    pkt->u.Cl.BclStartVa, pkt->u.Cl.BclEndVa, pkt->u.Cl.RclStartVa, pkt->u.Cl.RclEndVa,
                    pkt->u.Cl.QmaVa, pkt->u.Cl.QmsBytes, pkt->u.Cl.QtsVa, pkt->u.Cl.QtsBytes);
        else if (pkt->Opcode == Vc7CmdTfuBlit)
            fprintf(stderr, "pi5: %s #%u src %llx dst %llx %ux%u pitch %u/%u icfg %x ioc %x\n", what, submits,
                    pkt->u.TfuBlit.SrcGpuVa, pkt->u.TfuBlit.DstGpuVa, pkt->u.TfuBlit.WidthPx, pkt->u.TfuBlit.HeightPx,
                    pkt->u.TfuBlit.SrcPitchBytes, pkt->u.TfuBlit.DstPitchBytes, pkt->u.TfuBlit.IcfgFormat, pkt->u.TfuBlit.IocFormat);
        else
            fprintf(stderr, "pi5: %s #%u opcode %u\n", what, submits, pkt->Opcode);
        if (pkt->Opcode == Vc7CmdClSubmit) {
            hex("bcl", pkt->u.Cl.BclStartVa, pkt->u.Cl.BclEndVa, 64);
            hex("rcl", pkt->u.Cl.RclStartVa, pkt->u.Cl.RclEndVa, 160);
        }
        fflush(stderr);
    }
    D3DKMT_SUBMITCOMMAND sc = {0};
    sc.Commands = command_slab->gpu; sc.CommandLength = hdr.TotalBytes;
    sc.BroadcastContextCount = 1; sc.BroadcastContext[0] = context;
    if (stats_on < 0) stats_on = enabled("PI5_MESA_STATS");
    LONGLONG t0 = stats_on ? qpc() : 0, t1 = 0;
    NTSTATUS st = kSubmitCommand(&sc);
    if (stats_on) t1 = qpc();
    if (st >= 0) {
        UINT64 value = ++fence_value;
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = {0};
        sig.ObjectCount = 1; sig.ObjectHandleArray = &fence_object;
        sig.BroadcastContextCount = 1; sig.BroadcastContextArray = &context; sig.MonitoredFenceValueArray = &value;
        st = kSignalSynchronizationObjectFromGpu2(&sig);
        if (st >= 0 && wait_fence(fence_object, value)) { errno = EIO; return -1; }
    }
    if (stats_on && pkt->Opcode < 16) {
        LONGLONG t2 = qpc(); unsigned op = pkt->Opcode;
        stat_op[op].n++; stat_op[op].ticks += t2 - t0; stat_op[op].submit_ticks += t1 - t0; stat_op[op].wait_ticks += t2 - t1;
        if (!stat_last) stat_last = t2; else { LARGE_INTEGER f; QueryPerformanceFrequency(&f); if (t2 - stat_last > 2 * f.QuadPart) stats_flush(t2); }
    }
    if (st < 0) {
        fail(what, st);
        if (pkt->Opcode == Vc7CmdClSubmit) {
            FILE *lf = fopen("C:\\Pi5\\vulkan\\errors.log", "a");
            if (lf) {
                fprintf(lf, "    cl bcl %llx-%llx rcl %llx-%llx qma %llx/%u qts %llx/%u target %llx/%u aux %llx\n",
                        (unsigned long long)pkt->u.Cl.BclStartVa, (unsigned long long)pkt->u.Cl.BclEndVa,
                        (unsigned long long)pkt->u.Cl.RclStartVa, (unsigned long long)pkt->u.Cl.RclEndVa,
                        (unsigned long long)pkt->u.Cl.QmaVa, pkt->u.Cl.QmsBytes,
                        (unsigned long long)pkt->u.Cl.QtsVa, pkt->u.Cl.QtsBytes,
                        (unsigned long long)pkt->u.Cl.TargetGpuVa, pkt->u.Cl.TargetBytes,
                        (unsigned long long)pkt->u.Cl.AuxTargetGpuVa);
                fclose(lf);
            }
        }
        fprintf(stderr, "pi5: %s: %s\n", what, error_text);
        errno = EIO; return -1;
    }
    return 0;
}

static int submit_cl(const struct drm_v3d_submit_cl *a)
{
    VC7_CMD_PACKET p = {0};
    p.Opcode = Vc7CmdClSubmit;
    if (a->bcl_start || a->bcl_end) { p.u.Cl.BclStartVa = a->bcl_start; p.u.Cl.BclEndVa = a->bcl_end; }
    if (a->rcl_start || a->rcl_end) { p.u.Cl.RclStartVa = a->rcl_start; p.u.Cl.RclEndVa = a->rcl_end; }
    if (a->qma) {
        p.u.Cl.QmaVa = a->qma;
        p.u.Cl.QmsBytes = a->qms && a->qms < TILE_MIN ? TILE_MIN : a->qms;
    }
    if (a->qts) {
        p.u.Cl.QtsVa = a->qts;
        p.u.Cl.QtsBytes = (ULONG)span_from(a->qts, 16u << 20);
    }
    if (enabled("PI5_MESA_DRY")) return 0;
    return run_packet(&p, "render job");
}

static int submit_csd(const struct drm_v3d_submit_csd *a)
{
    VC7_CMD_PACKET p = {0};
    p.Opcode = Vc7CmdCsdDispatch;
    for (int i = 0; i < 7; ++i) p.u.Csd.Cfg[i] = a->cfg[i];
    p.u.Csd.Cfg[7] = 0;
    p.u.Csd.ShaderGpuVa = a->cfg[5] & ~7u;
    p.u.Csd.ShaderBytes = span_from((uint32_t)p.u.Csd.ShaderGpuVa, 1u << 20);
    return run_packet(&p, "compute job");
}

/* The TFU registers are passed through; the kernel driver writes IIS = SrcPitchBytes / 4 and, for raster destinations,
 * the IOC stride from DstPitchBytes / 4, so the stride registers map back unchanged with a factor of 4.
 * ICFG must be non-zero: the kernel driver replaces a zero ICFG with "RGBA8UI, raster input", which is wrong for an
 * R8 raster source (output type 0, input format 0). The IOC bit (bit 0) is always set by the kernel anyway. */
static int submit_tfu(const struct drm_v3d_submit_tfu *a)
{
    VC7_CMD_PACKET p = {0};
    p.Opcode = Vc7CmdTfuBlit;
    p.u.TfuBlit.SrcGpuVa = a->iia; p.u.TfuBlit.DstGpuVa = a->ioa;
    p.u.TfuBlit.WidthPx = a->ios & 0xFFFF; p.u.TfuBlit.HeightPx = a->ios >> 16;
    p.u.TfuBlit.SrcPitchBytes = a->iis * 4; p.u.TfuBlit.IcfgFormat = a->icfg | 1u;
    if (a->v71.ioc & 0xF000) { p.u.TfuBlit.IocFormat = a->v71.ioc; p.u.TfuBlit.DstPitchBytes = p.u.TfuBlit.WidthPx * 4; }
    else { p.u.TfuBlit.IocFormat = a->v71.ioc & 0xFFFF; p.u.TfuBlit.DstPitchBytes = (a->v71.ioc >> 16) * 4; }
    if (a->iua > a->iia) p.u.TfuBlit.IuaOffset = a->iua - a->iia;
    p.u.TfuBlit.SrcBytesOverride = span_from(a->iia, 64u << 20);
    p.u.TfuBlit.DstBytesOverride = span_from(a->ioa, 64u << 20);
    for (int i = 0; i < 4; ++i) p.u.TfuBlit.Coef[i] = a->coef[i];
    return run_packet(&p, "copy job");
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
    case DRM_IOCTL_V3D_SUBMIT_CSD: return submit_csd(arg);
    case DRM_IOCTL_V3D_SUBMIT_TFU: return submit_tfu(arg);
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
