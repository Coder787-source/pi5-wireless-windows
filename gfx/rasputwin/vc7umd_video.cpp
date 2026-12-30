/*
 * Video decode interface for RasPutWin's Direct3D 11 user-mode driver.
 *
 * Stage B of the plan in hevc/dxva/NOTES.md: tells Windows that this driver can decode
 * H.265 (Main and Main 10), creates decoders and output views, and collects the picture
 * parameters, slice control and bitstream buffers of every frame. Stage C (decode.cpp)
 * hands a complete frame to the hardware decoder.
 *
 * SPDX-License-Identifier: MIT
 */

#include "vc7umd11.h"
#include <string.h>
#include <wchar.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#if defined(_M_ARM64)
#include <arm64_neon.h>
#endif

/* DXVA_ModeHEVC_VLD_Main, DXVA_ModeHEVC_VLD_Main10, DXVA_NoEncrypt */
static const GUID kHevcMain   = { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
static const GUID kHevcMain10 = { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } };
static const GUID kNoEncrypt  = { 0x1b81bed0, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };

/* D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE values used by H.265 */
enum { kBufPicture = 1, kBufQMatrix = 5, kBufSliceControl = 6, kBufBitstream = 7 };

#include "vc7umd_video.h"

static void Log(const char *fmt, ...)
{
    char text[200];
    va_list ap; va_start(ap, fmt);
    _vsnprintf_s(text, sizeof(text), _TRUNCATE, fmt, ap);
    va_end(ap);
    char line[240];
    _snprintf_s(line, sizeof(line), _TRUNCATE, "pi5video: %s\n", text);
    OutputDebugStringA(line);
}

/* Video decode is on whenever pi5hevcbridge.dll is installed; PI5_VIDEO_DECODE=0 turns it off for a process. */
extern "C" BOOL Vc7VideoEnabled(void)
{
    static LONG state;   /* 0 unknown, 1 off, 2 on */
    LONG s = state;
    if (s == 0) {
        char v[8];
        s = (GetEnvironmentVariableA("PI5_VIDEO_DECODE", v, sizeof(v)) && v[0] == '0') ? 1 : 2;
        state = s;
    }
    return s == 2;
}

/* VLC's hardware decoder refuses any Direct3D device below feature level 11.0, though it only uses the
 * device to decode and show pictures. So VLC alone is told 11.0. Every other program sees the real level.
 * PI5_VIDEO_FL11=0 turns this off for a process; PI5_VIDEO_FL11=1 turns it on for a process. */
extern "C" BOOL Vc7VideoReportsLevel11(void)
{
    static LONG state;   /* 0 unknown, 1 no, 2 yes */
    LONG s = state;
    if (s == 0) {
        char v[8];
        BOOL yes = FALSE;
        if (GetEnvironmentVariableA("PI5_VIDEO_FL11", v, sizeof(v))) {
            yes = v[0] == '1';
        } else {
            WCHAR path[MAX_PATH];
            DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
            if (n > 0 && n < MAX_PATH) {
                const WCHAR *name = path;
                for (DWORD i = 0; i < n; ++i) if (path[i] == L'\\') name = path + i + 1;
                yes = _wcsicmp(name, L"vlc.exe") == 0;
            }
        }
        s = (yes && Vc7VideoEnabled()) ? 2 : 1;
        state = s;
    }
    return s == 2;
}

extern "C" BOOL Vc7UmdIsPlanarVideoFormat(DXGI_FORMAT f)
{
    return (f == DXGI_FORMAT_NV12 || f == DXGI_FORMAT_P010) ? TRUE : FALSE;
}

/* CPU access to a resource's memory (the decoder buffers and output textures). */
static BYTE *LockRes(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *res, BOOL *pTook)
{
    *pTook = FALSE;
    if (res->Bo.Locked && res->Bo.CpuPtr) return (BYTE *)res->Bo.CpuPtr;
    if (!res->Bo.hAllocation || !dev->KTCallbacks.pfnLock2Cb) return NULL;
    D3DDDICB_LOCK2 lk;
    memset(&lk, 0, sizeof(lk));
    lk.hAllocation = res->Bo.hAllocation;
    if (FAILED(dev->KTCallbacks.pfnLock2Cb(dev->hRTDevice.handle, &lk)) || !lk.pData) return NULL;
    *pTook = TRUE;
    return (BYTE *)lk.pData;
}

static void UnlockRes(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *res, BOOL took)
{
    if (!took || !dev->KTCallbacks.pfnUnlock2Cb) return;
    D3DDDICB_UNLOCK2 ulk;
    memset(&ulk, 0, sizeof(ulk));
    ulk.hAllocation = res->Bo.hAllocation;
    dev->KTCallbacks.pfnUnlock2Cb(dev->hRTDevice.handle, &ulk);
}

/* The decoder driver is reached through pi5hevcbridge.dll: this driver may not open devices itself. */
typedef void *(WINAPI *PFN_OPEN)(void);
typedef void (WINAPI *PFN_CLOSE)(void *);
typedef int (WINAPI *PFN_FRAME)(void *, const void *, const void *, const void *, unsigned int, const void *,
                                unsigned int, void *, unsigned int, unsigned int);

static struct { PFN_OPEN Open; PFN_CLOSE Close; PFN_FRAME Frame; LONG State; } g_bridge;

static BOOL BridgeAvailable(void)
{
    if (g_bridge.State == 0) {
        HMODULE m = LoadLibraryExW(L"pi5hevcbridge.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) {
            g_bridge.Open = (PFN_OPEN)GetProcAddress(m, "Pi5HevcOpen");
            g_bridge.Close = (PFN_CLOSE)GetProcAddress(m, "Pi5HevcClose");
            g_bridge.Frame = (PFN_FRAME)GetProcAddress(m, "Pi5HevcFrame");
        }
        g_bridge.State = (g_bridge.Open && g_bridge.Close && g_bridge.Frame) ? 2 : 1;
    }
    return g_bridge.State == 2;
}

/* Decodes the frame whose buffers were just collected into the output view's surface. */
static void Vc7VideoDecodeFrame(VC7_VID_DECODER *d)
{
    VC7_UMD_RESOURCE *res;
    BOOL took;
    BYTE *base;
    UINT rows, layer;
    int r;
    if (!d->Bridge || !d->Out || !d->Out->Res || d->Buf[0].Size == 0 || d->Buf[2].Size == 0 || d->Buf[3].Size == 0) return;
    res = d->Out->Res;
    base = LockRes(d->Dev, res, &took);
    if (!base) { Log("frame %u: cannot reach the surface", d->Frames); return; }
    rows = res->Height + (res->Height + 1) / 2;
    layer = (UINT)(((UINT64)res->RowPitch * rows + 63u) & ~63ull);
    r = g_bridge.Frame(d->Bridge, d->Buf[0].Data, d->Buf[1].Size ? d->Buf[1].Data : NULL, d->Buf[2].Data, d->Buf[2].Size,
                       d->Buf[3].Data, d->Buf[3].Size, base + (size_t)layer * d->Out->Slice, res->RowPitch, res->Height);
    UnlockRes(d->Dev, res, took);
    ++res->VideoSerial;
    if (r) Log("frame %u: decode failed (%d)", d->Frames, r);
}


/* Copies between video surfaces are plain memory copies of whole pictures. */
extern "C" BOOL Vc7VideoCopyPlanar(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *dst, UINT dstSub,
                                   VC7_UMD_RESOURCE *src, UINT srcSub)
{
    BOOL planarDst = Vc7UmdIsPlanarVideoFormat(dst->DxgiFormat), planarSrc = Vc7UmdIsPlanarVideoFormat(src->DxgiFormat);
    if (!planarDst && !planarSrc) return FALSE;
    if (planarDst && planarSrc && dst->DxgiFormat == src->DxgiFormat && dst->RowPitch == src->RowPitch &&
        dst->Height == src->Height) {
        UINT rows = src->Height + (src->Height + 1) / 2;
        UINT64 layer = ((UINT64)src->RowPitch * rows + 63u) & ~63ull;
        if ((UINT64)(srcSub + 1) * layer <= src->SizeBytes && (UINT64)(dstSub + 1) * layer <= dst->SizeBytes) {
            BOOL tookSrc, tookDst;
            BYTE *from = LockRes(dev, src, &tookSrc);
            BYTE *to = LockRes(dev, dst, &tookDst);
            if (from && to) { memcpy(to + dstSub * layer, from + srcSub * layer, (size_t)layer); ++dst->VideoSerial; }
            UnlockRes(dev, dst, tookDst);
            UnlockRes(dev, src, tookSrc);
        }
    }
    return TRUE;
}

/* A rectangle of one picture, copied plane by plane. Mixed video/ordinary copies are not supported:
 * they are ignored rather than handed to the blitter, which cannot read these formats. */
extern "C" BOOL Vc7VideoCopyPlanarRegion(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *dst, UINT dstSub, UINT dx, UINT dy,
                                         VC7_UMD_RESOURCE *src, UINT srcSub, CONST D3D10_DDI_BOX *box)
{
    BOOL planarDst = Vc7UmdIsPlanarVideoFormat(dst->DxgiFormat), planarSrc = Vc7UmdIsPlanarVideoFormat(src->DxgiFormat);
    if (!planarDst && !planarSrc) return FALSE;
    if (!planarDst || !planarSrc || dst->DxgiFormat != src->DxgiFormat) return TRUE;
    UINT bps = (src->DxgiFormat == DXGI_FORMAT_P010) ? 2u : 1u;
    UINT l = box ? box->left : 0u, t = box ? box->top : 0u;
    UINT r = box ? box->right : src->Width, b = box ? box->bottom : src->Height;
    if (r > src->Width) r = src->Width;
    if (b > src->Height) b = src->Height;
    l &= ~1u; t &= ~1u; dx &= ~1u; dy &= ~1u;
    if (r <= l || b <= t || dx >= dst->Width || dy >= dst->Height) return TRUE;
    UINT w = r - l, h = b - t;
    if (dx + w > dst->Width) w = (dst->Width - dx) & ~1u;
    if (dy + h > dst->Height) h = (dst->Height - dy) & ~1u;
    if (w == 0u || h == 0u) return TRUE;
    UINT sp = src->RowPitch, dp = dst->RowPitch;
    UINT64 srcLayer = ((UINT64)sp * (src->Height + (src->Height + 1) / 2) + 63u) & ~63ull;
    UINT64 dstLayer = ((UINT64)dp * (dst->Height + (dst->Height + 1) / 2) + 63u) & ~63ull;
    if ((UINT64)(srcSub + 1) * srcLayer > src->SizeBytes || (UINT64)(dstSub + 1) * dstLayer > dst->SizeBytes) return TRUE;
    BOOL tookSrc, tookDst;
    BYTE *from = LockRes(dev, src, &tookSrc);
    BYTE *to = LockRes(dev, dst, &tookDst);
    if (from && to) {
        const BYTE *sY = from + srcLayer * srcSub, *sUV = sY + (size_t)sp * src->Height;
        BYTE *dY = to + dstLayer * dstSub, *dUV = dY + (size_t)dp * dst->Height;
        size_t bytes = (size_t)w * bps;
        for (UINT y = 0; y < h; ++y)
            memcpy(dY + (size_t)(dy + y) * dp + (size_t)dx * bps, sY + (size_t)(t + y) * sp + (size_t)l * bps, bytes);
        for (UINT y = 0; y < h / 2; ++y)
            memcpy(dUV + (size_t)(dy / 2 + y) * dp + (size_t)dx * bps, sUV + (size_t)(t / 2 + y) * sp + (size_t)l * bps, bytes);
        ++dst->VideoSerial;
    }
    UnlockRes(dev, dst, tookDst);
    UnlockRes(dev, src, tookSrc);
    return TRUE;
}

/* ---- profiles and capabilities ---- */

static VOID APIENTRY GetProfileCount(D3D10DDI_HDEVICE, UINT *pCount) { *pCount = (Vc7VideoEnabled() && BridgeAvailable()) ? 2 : 0; }

static VOID APIENTRY GetProfile(D3D10DDI_HDEVICE, UINT index, GUID *pGuid)
{
    *pGuid = index == 0 ? kHevcMain : kHevcMain10;
}

static VOID APIENTRY CheckFormat(D3D10DDI_HDEVICE, CONST GUID *pProfile, DXGI_FORMAT format, BOOL *pSupported)
{
    *pSupported = (IsEqualGUID(*pProfile, kHevcMain) && format == DXGI_FORMAT_NV12) ||
                  (IsEqualGUID(*pProfile, kHevcMain10) && format == DXGI_FORMAT_P010);
}

static VOID APIENTRY GetConfigCount(D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC *pDesc, UINT *pCount)
{
    *pCount = (IsEqualGUID(pDesc->Guid, kHevcMain) || IsEqualGUID(pDesc->Guid, kHevcMain10)) ? 1 : 0;
}

static VOID APIENTRY GetConfig(D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT, D3D11_1DDI_VIDEO_DECODER_CONFIG *pConfig)
{
    memset(pConfig, 0, sizeof(*pConfig));
    pConfig->guidConfigBitstreamEncryption = kNoEncrypt;
    pConfig->guidConfigMBcontrolEncryption = kNoEncrypt;
    pConfig->guidConfigResidDiffEncryption = kNoEncrypt;
    pConfig->ConfigBitstreamRaw = 1;          /* short slice format: DXVA_Slice_HEVC_Short */
    pConfig->ConfigMinRenderTargetBuffCount = 4;
}

static const struct { UINT type, size; } kBuffers[] = {
    { kBufPicture, 4096 }, { kBufQMatrix, 4096 }, { kBufSliceControl, 256 * 1024 }, { kBufBitstream, 8 * 1024 * 1024 },
};

static VOID APIENTRY GetBufferTypeCount(D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT *pCount)
{
    *pCount = sizeof(kBuffers) / sizeof(kBuffers[0]);
}

static VOID APIENTRY GetBufferInfo(D3D10DDI_HDEVICE, CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT index, D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *pInfo)
{
    pInfo->Type = (D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE)kBuffers[index].type;
    pInfo->Size = kBuffers[index].size;
    pInfo->Usage = D3D10_DDI_USAGE_DYNAMIC;
}

/* ---- decoder objects ---- */

static SIZE_T APIENTRY CalcDecoderSize(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEODECODER *) { return sizeof(VC7_VID_DECODER); }

static HRESULT APIENTRY CreateDecoder(D3D10DDI_HDEVICE hDevice, CONST D3D11_1DDIARG_CREATEVIDEODECODER *pArgs,
                                      D3D11_1DDI_HDECODE hDecoder, D3D11_1DDI_HRTDECODE)
{
    VC7_VID_DECODER *d = (VC7_VID_DECODER *)hDecoder.pDrvPrivate;
    memset(d, 0, sizeof(*d));
    d->Dev = (VC7_UMD_DEVICE *)hDevice.pDrvPrivate;
    d->Main10 = IsEqualGUID(pArgs->Desc.Guid, kHevcMain10) ? TRUE : FALSE;
    if (!d->Main10 && !IsEqualGUID(pArgs->Desc.Guid, kHevcMain)) return E_INVALIDARG;
    if (!BridgeAvailable()) return E_FAIL;
    d->Bridge = g_bridge.Open();
    if (!d->Bridge) return E_FAIL;
    d->Width = pArgs->Desc.SampleWidth;
    d->Height = pArgs->Desc.SampleHeight;
    Log("decoder created %ux%u %s", d->Width, d->Height, d->Main10 ? "Main10" : "Main");
    return S_OK;
}

static VOID APIENTRY DestroyDecoder(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE hDecoder)
{
    VC7_VID_DECODER *d = (VC7_VID_DECODER *)hDecoder.pDrvPrivate;
    if (d->Bridge) g_bridge.Close(d->Bridge);
    d->Bridge = NULL;
    for (int i = 0; i < 4; ++i) { free(d->Buf[i].Data); d->Buf[i].Data = NULL; }
    Log("decoder destroyed, %u frames", d->Frames);
}

static HRESULT APIENTRY DecoderExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, CONST D3D11_1DDIARG_VIDEODECODEREXTENSION *)
{
    return E_NOTIMPL;
}

/* ---- output views: a slice of a decoder-output texture ---- */

static SIZE_T APIENTRY CalcOutputViewSize(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *) { return sizeof(VC7_VID_OUTPUT_VIEW); }

static HRESULT APIENTRY CreateOutputView(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *pArgs,
                                         D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView, D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW)
{
    VC7_VID_OUTPUT_VIEW *v = (VC7_VID_OUTPUT_VIEW *)hView.pDrvPrivate;
    VC7_UMD_RESOURCE *res = (VC7_UMD_RESOURCE *)pArgs->hDrvResource.pDrvPrivate;
    if (!res || res->Magic != VC7_UMD_RESOURCE_MAGIC || !Vc7UmdIsPlanarVideoFormat(res->DxgiFormat)) return E_INVALIDARG;
    v->Res = res;
    v->Slice = pArgs->FirstArraySlice;
    return S_OK;
}

static VOID APIENTRY DestroyOutputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW) {}

/* ---- one frame: BeginFrame, SubmitBuffers (any number of times), EndFrame ---- */

static HRESULT APIENTRY BeginFrame(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE hDecoder, CONST D3D11_1DDIARG_VIDEODECODERBEGINFRAME *pArgs)
{
    VC7_VID_DECODER *d = (VC7_VID_DECODER *)hDecoder.pDrvPrivate;
    d->Out = (VC7_VID_OUTPUT_VIEW *)pArgs->hOutputView.pDrvPrivate;
    for (int i = 0; i < 4; ++i) d->Buf[i].Size = 0;
    d->InFrame = TRUE;
    return S_OK;
}

static int BufferIndex(UINT type)
{
    switch (type) {
    case kBufPicture: return 0;
    case kBufQMatrix: return 1;
    case kBufSliceControl: return 2;
    case kBufBitstream: return 3;
    }
    return -1;
}

static HRESULT APIENTRY SubmitBuffers(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE hDecoder, UINT count, CONST D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *pDescs)
{
    VC7_VID_DECODER *d = (VC7_VID_DECODER *)hDecoder.pDrvPrivate;
    for (UINT i = 0; i < count; ++i) {
        const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *b = &pDescs[i];
        int k = BufferIndex((UINT)b->BufferType);
        if (k < 0) continue;
        VC7_UMD_RESOURCE *res = (VC7_UMD_RESOURCE *)b->hResource.pDrvPrivate;
        if (!res || res->Magic != VC7_UMD_RESOURCE_MAGIC) return E_INVALIDARG;
        BOOL took;
        BYTE *src = LockRes(d->Dev, res, &took);
        if (!src) return E_FAIL;
        VC7_VID_BUFFER *dst = &d->Buf[k];
        UINT need = dst->Size + b->DataSize;
        if (need > dst->Capacity) {
            BYTE *grown = (BYTE *)realloc(dst->Data, need + 65536);
            if (!grown) { UnlockRes(d->Dev, res, took); return E_OUTOFMEMORY; }
            dst->Data = grown;
            dst->Capacity = need + 65536;
        }
        memcpy(dst->Data + dst->Size, src + b->DataOffset, b->DataSize);
        dst->Size += b->DataSize;
        UnlockRes(d->Dev, res, took);
    }
    return S_OK;
}

static VOID APIENTRY EndFrame(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE hDecoder)
{
    VC7_VID_DECODER *d = (VC7_VID_DECODER *)hDecoder.pDrvPrivate;
    d->InFrame = FALSE;
    ++d->Frames;
    if (d->Frames <= 3 || (d->Frames % 300) == 0)
        Log("frame %u: picture %u qmatrix %u slices %u bitstream %u bytes", d->Frames, d->Buf[0].Size, d->Buf[1].Size, d->Buf[2].Size, d->Buf[3].Size);
    Vc7VideoDecodeFrame(d);
}

/* ---- the table the runtime asks for ---- */

extern "C" VOID APIENTRY Vc7ResourceUpdateSubresourceUP11_1(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, CONST D3D10_DDI_BOX *, CONST VOID *, UINT, UINT, UINT);
static HRESULT APIENTRY NotSupported(void) { return E_NOTIMPL; }

/* ---- video processor: decoded NV12/P010 to RGB, by the CPU ---- */

struct VC7_VID_ENUM { UINT InW, InH, OutW, OutH; };
struct VC7_VID_PROC {
    VC7_VID_ENUM Enum;
    BOOL TargetOn; RECT Target;
    BOOL SrcOn; RECT Src;
    BOOL DstOn; RECT Dst;
    UINT OutMatrix, OutRange;    /* from the output colour space */
    UINT InMatrix, InRange;      /* from the stream colour space */
    BOOL InSpaceSet;
    BYTE *Buf; size_t BufSize;   /* converted picture, kept between frames */
};
struct VC7_VID_PROC_VIEW { VC7_UMD_RESOURCE *Res; UINT Slice; };

static HRESULT APIENTRY Nop(void) { return S_OK; }

static SIZE_T APIENTRY CalcEnumSize(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *) { return sizeof(VC7_VID_ENUM); }
static HRESULT APIENTRY CreateEnum(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *a,
                                   D3D11_1DDI_HVIDEOPROCESSORENUM h, D3D11_1DDI_HRTVIDEOPROCESSORENUM)
{
    VC7_VID_ENUM *e = (VC7_VID_ENUM *)h.pDrvPrivate;
    e->InW = a->Desc.InputWidth; e->InH = a->Desc.InputHeight;
    e->OutW = a->Desc.OutputWidth; e->OutH = a->Desc.OutputHeight;
    return S_OK;
}
static VOID APIENTRY DestroyEnum(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM) {}

static VOID APIENTRY CheckProcFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, DXGI_FORMAT fmt, UINT *pFlags)
{
    UINT f = 0;
    if (Vc7VideoEnabled()) {
        if (fmt == DXGI_FORMAT_NV12 || fmt == DXGI_FORMAT_P010) f = D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT;
        else if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM)
            f = D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT;
    }
    *pFlags = f;
}
static VOID APIENTRY GetProcCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, D3D11_1DDI_VIDEO_PROCESSOR_CAPS *c)
{
    memset(c, 0, sizeof(*c));
    c->DeviceCaps = D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION | D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE;
    c->RateConversionCapsCount = 1;
    c->MaxInputStreams = 1;
    c->MaxStreamStates = 1;
}
static VOID APIENTRY GetRateCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT, D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *c)
{
    memset(c, 0, sizeof(*c));
}
static VOID APIENTRY GetFilterRange(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, D3D11_1DDI_VIDEO_PROCESSOR_FILTER, D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE *r)
{
    memset(r, 0, sizeof(*r));
    r->Multiplier = 1.0f;
}

static SIZE_T APIENTRY CalcProcSize(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *) { return sizeof(VC7_VID_PROC); }
static HRESULT APIENTRY CreateProc(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *a,
                                   D3D11_1DDI_HVIDEOPROCESSOR h, D3D11_1DDI_HRTVIDEOPROCESSOR)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    memset(p, 0, sizeof(*p));
    if (a->hVideoProcessorEnum.pDrvPrivate) p->Enum = *(VC7_VID_ENUM *)a->hVideoProcessorEnum.pDrvPrivate;
    return S_OK;
}
static VOID APIENTRY DestroyProc(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    if (p && p->Buf) { free(p->Buf); p->Buf = NULL; p->BufSize = 0; }
}

static VOID APIENTRY SetOutTarget(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h, BOOL on, CONST RECT *r)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    p->TargetOn = on; if (on && r) p->Target = *r;
}
static VOID APIENTRY SetOutColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h, CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *c)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    p->OutMatrix = c->YCbCr_Matrix; p->OutRange = c->Nominal_Range;
}
static VOID APIENTRY SetStreamColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h, UINT stream, CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *c)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    if (stream) return;
    p->InMatrix = c->YCbCr_Matrix; p->InRange = c->Nominal_Range; p->InSpaceSet = TRUE;
}
static VOID APIENTRY SetStreamSrc(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h, UINT stream, BOOL on, CONST RECT *r)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    if (stream) return;
    p->SrcOn = on; if (on && r) p->Src = *r;
}
static VOID APIENTRY SetStreamDst(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR h, UINT stream, BOOL on, CONST RECT *r)
{
    VC7_VID_PROC *p = (VC7_VID_PROC *)h.pDrvPrivate;
    if (stream) return;
    p->DstOn = on; if (on && r) p->Dst = *r;
}

static SIZE_T APIENTRY CalcProcViewSize(D3D10DDI_HDEVICE, CONST void *) { return sizeof(VC7_VID_PROC_VIEW); }
static HRESULT APIENTRY CreateProcInputView(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *a,
                                            D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW h, D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW)
{
    VC7_VID_PROC_VIEW *v = (VC7_VID_PROC_VIEW *)h.pDrvPrivate;
    VC7_UMD_RESOURCE *res = (VC7_UMD_RESOURCE *)a->hDrvResource.pDrvPrivate;
    if (!res || res->Magic != VC7_UMD_RESOURCE_MAGIC) return E_INVALIDARG;
    v->Res = res; v->Slice = a->FirstArraySlice;
    return S_OK;
}
static HRESULT APIENTRY CreateProcOutputView(D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *a,
                                             D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW h, D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW)
{
    VC7_VID_PROC_VIEW *v = (VC7_VID_PROC_VIEW *)h.pDrvPrivate;
    VC7_UMD_RESOURCE *res = (VC7_UMD_RESOURCE *)a->hDrvResource.pDrvPrivate;
    if (!res || res->Magic != VC7_UMD_RESOURCE_MAGIC) return E_INVALIDARG;
    v->Res = res; v->Slice = a->FirstArraySlice;
    return S_OK;
}
static VOID APIENTRY DestroyInputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW) {}
static VOID APIENTRY DestroyOutputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW) {}

static inline int Clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* One frame: stretch the stream rectangle onto the destination rectangle, converting to RGB. */
static HRESULT APIENTRY ProcessorBlt(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hProc,
                                     D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOut, UINT, UINT streamCount,
                                     CONST D3D11_1DDI_VIDEO_PROCESSOR_STREAM *streams)
{
    VC7_UMD_DEVICE *dev = (VC7_UMD_DEVICE *)hDevice.pDrvPrivate;
    VC7_VID_PROC *p = (VC7_VID_PROC *)hProc.pDrvPrivate;
    VC7_VID_PROC_VIEW *ov = (VC7_VID_PROC_VIEW *)hOut.pDrvPrivate;
    if (!dev || !p || !ov || !ov->Res || !streams) return E_INVALIDARG;
    VC7_UMD_RESOURCE *out = ov->Res;
    UINT ow = out->Width, oh = out->Height;
    UINT fmt = (UINT)out->DxgiFormat;
    if (fmt != DXGI_FORMAT_B8G8R8A8_UNORM && fmt != DXGI_FORMAT_B8G8R8X8_UNORM && fmt != DXGI_FORMAT_R8G8B8A8_UNORM) return E_NOTIMPL;
    BOOL rgbaOrder = (fmt == DXGI_FORMAT_R8G8B8A8_UNORM);

    size_t need = (size_t)ow * oh * 4;
    if (p->BufSize < need) {
        free(p->Buf);
        p->Buf = (BYTE *)malloc(need);
        p->BufSize = p->Buf ? need : 0;
    }
    BYTE *pix = p->Buf;
    if (!pix) return E_OUTOFMEMORY;
    BOOL drew = FALSE;
    int *colMap = NULL;

    for (UINT s = 0; s < streamCount; ++s) {
        CONST D3D11_1DDI_VIDEO_PROCESSOR_STREAM *st = &streams[s];
        if (!st->Enable || !st->hInputSurface.pDrvPrivate) continue;
        VC7_VID_PROC_VIEW *iv = (VC7_VID_PROC_VIEW *)st->hInputSurface.pDrvPrivate;
        VC7_UMD_RESOURCE *src = iv->Res;
        if (!src || !Vc7UmdIsPlanarVideoFormat(src->DxgiFormat)) continue;
        BOOL ten = (src->DxgiFormat == DXGI_FORMAT_P010);
        UINT sw = src->Width, sh = src->Height;
        RECT sr = { 0, 0, (LONG)sw, (LONG)sh };
        if (s == 0 && p->SrcOn) sr = p->Src;
        RECT dr = { 0, 0, (LONG)ow, (LONG)oh };
        if (s == 0 && p->DstOn) dr = p->Dst;
        if (sr.left < 0) sr.left = 0;
        if (sr.top < 0) sr.top = 0;
        if (sr.right > (LONG)sw) sr.right = (LONG)sw;
        if (sr.bottom > (LONG)sh) sr.bottom = (LONG)sh;
        if (dr.left < 0) dr.left = 0;
        if (dr.top < 0) dr.top = 0;
        if (dr.right > (LONG)ow) dr.right = (LONG)ow;
        if (dr.bottom > (LONG)oh) dr.bottom = (LONG)oh;
        int dw = dr.right - dr.left, dh = dr.bottom - dr.top, cw = sr.right - sr.left, ch = sr.bottom - sr.top;
        if (dw <= 0 || dh <= 0 || cw <= 0 || ch <= 0) continue;

        BOOL took;
        BYTE *base = LockRes(dev, src, &took);
        if (!base) continue;
        UINT rows = sh + (sh + 1) / 2;
        UINT64 layer = ((UINT64)src->RowPitch * rows + 63u) & ~63ull;
        const BYTE *Y = base + layer * iv->Slice;
        const BYTE *UV = Y + (size_t)src->RowPitch * sh;

        /* Colour: BT.709 for HD, BT.601 below it, unless the app said; limited range unless it said full. */
        BOOL bt709 = p->InSpaceSet ? (p->InMatrix != 0) : (sh >= 720);
        BOOL full = p->InSpaceSet && p->InRange == D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        int cr_r, cg_u, cg_v, cb_b;   /* 16.16 */
        if (bt709) { cr_r = 103206; cg_u = 12276; cg_v = 30679; cb_b = 121609; }
        else       { cr_r = 91881;  cg_u = 22554; cg_v = 46802; cb_b = 116130; }
        int yscale = full ? 65536 : 76309, yoff = full ? 0 : 16;
        int rr = rgbaOrder ? 0 : 2, bb = rgbaOrder ? 2 : 0;
        UINT pitch = src->RowPitch;

        /* Black around the picture when it does not cover the whole target. */
        if (!drew && (dr.left > 0 || dr.top > 0 || dr.right < (LONG)ow || dr.bottom < (LONG)oh)) {
            UINT32 *f = (UINT32 *)pix;
            for (size_t i = 0; i < (size_t)ow * oh; ++i) f[i] = 0xFF000000u;
        }
        drew = TRUE;

        BOOL unscaled = (!ten && cw == dw && ch == dh && (sr.left & 1) == 0);
        if (!unscaled) {
            int *grown = (int *)realloc(colMap, (size_t)dw * sizeof(int));
            if (!grown) { UnlockRes(dev, src, took); free(colMap); return E_OUTOFMEMORY; }
            colMap = grown;
            for (int x = 0; x < dw; ++x) colMap[x] = sr.left + (int)(((INT64)x * cw) / dw);
        }
        for (int y = 0; y < dh; ++y) {
            int sy = sr.top + (int)(((INT64)y * ch) / dh);
            BYTE *line = pix + ((size_t)(dr.top + y) * ow + dr.left) * 4;
            const BYTE *yrow = Y + (size_t)sy * pitch;
            const BYTE *uvrow = UV + (size_t)(sy >> 1) * pitch;
            int x = 0;
#if defined(_M_ARM64)
            if (unscaled) {
                const int32x4_t kRound = vdupq_n_s32(32768);
                const int32x4_t kCrR = vdupq_n_s32(cr_r), kCgU = vdupq_n_s32(cg_u), kCgV = vdupq_n_s32(cg_v), kCbB = vdupq_n_s32(cb_b);
                const int32x4_t kYScale = vdupq_n_s32(yscale), kChroma = vdupq_n_s32(9326);
                const uint8x8_t k128 = vdup_n_u8(128), kYOff = vdup_n_u8((uint8_t)yoff);
                const BYTE *yp = yrow + sr.left, *uvp = uvrow + sr.left;
                for (; x + 8 <= dw; x += 8, yp += 8, uvp += 8) {
                    uint8x8_t y8 = vld1_u8(yp);
                    uint8x8_t uv = vld1_u8(uvp);                    /* u0 v0 u1 v1 u2 v2 u3 v3 */
                    uint8x8x2_t d = vuzp_u8(uv, uv);                /* u0..u3 u0..u3 / v0..v3 v0..v3 */
                    uint8x8_t u8 = vzip_u8(d.val[0], d.val[0]).val[0]; /* each chroma sample twice */
                    uint8x8_t v8 = vzip_u8(d.val[1], d.val[1]).val[0];
                    int16x8_t y16 = vreinterpretq_s16_u16(vsubl_u8(y8, kYOff));
                    int16x8_t u16 = vreinterpretq_s16_u16(vsubl_u8(u8, k128));
                    int16x8_t v16 = vreinterpretq_s16_u16(vsubl_u8(v8, k128));
                    uint16x4_t rh[2], gh[2], bh[2];
                    for (int h = 0; h < 2; ++h) {
                        int32x4_t yy = h ? vmovl_s16(vget_high_s16(y16)) : vmovl_s16(vget_low_s16(y16));
                        int32x4_t uu = h ? vmovl_s16(vget_high_s16(u16)) : vmovl_s16(vget_low_s16(u16));
                        int32x4_t vv = h ? vmovl_s16(vget_high_s16(v16)) : vmovl_s16(vget_low_s16(v16));
                        if (!full) {
                            uu = vshrq_n_s32(vmulq_s32(uu, kChroma), 13);
                            vv = vshrq_n_s32(vmulq_s32(vv, kChroma), 13);
                        }
                        int32x4_t c = vaddq_s32(vmulq_s32(yy, kYScale), kRound);
                        rh[h] = vqshrun_n_s32(vaddq_s32(c, vmulq_s32(vv, kCrR)), 16);
                        gh[h] = vqshrun_n_s32(vsubq_s32(vsubq_s32(c, vmulq_s32(uu, kCgU)), vmulq_s32(vv, kCgV)), 16);
                        bh[h] = vqshrun_n_s32(vaddq_s32(c, vmulq_s32(uu, kCbB)), 16);
                    }
                    uint8x8x4_t o;
                    uint8x8_t r8 = vqmovn_u16(vcombine_u16(rh[0], rh[1]));
                    uint8x8_t b8 = vqmovn_u16(vcombine_u16(bh[0], bh[1]));
                    o.val[0] = rgbaOrder ? r8 : b8;
                    o.val[1] = vqmovn_u16(vcombine_u16(gh[0], gh[1]));
                    o.val[2] = rgbaOrder ? b8 : r8;
                    o.val[3] = vdup_n_u8(255);
                    vst4_u8(line + (size_t)x * 4, o);
                }
            }
#endif
            for (; x < dw; ++x) {
                int sx = unscaled ? sr.left + x : colMap[x];
                int yy, u, v;
                if (ten) {
                    yy = ((const UINT16 *)yrow)[sx] >> 8;
                    u = ((const UINT16 *)uvrow)[(sx & ~1)] >> 8;
                    v = ((const UINT16 *)uvrow)[(sx & ~1) + 1] >> 8;
                } else {
                    yy = yrow[sx]; u = uvrow[sx & ~1]; v = uvrow[(sx & ~1) + 1];
                }
                int c = (yy - yoff) * yscale; u -= 128; v -= 128;
                if (!full) { u = (u * 9326) >> 13; v = (v * 9326) >> 13; } /* 255/224 */
                line[x * 4 + rr] = (BYTE)Clamp8((c + cr_r * v + 32768) >> 16);
                line[x * 4 + 1]  = (BYTE)Clamp8((c - cg_u * u - cg_v * v + 32768) >> 16);
                line[x * 4 + bb] = (BYTE)Clamp8((c + cb_b * u + 32768) >> 16);
                line[x * 4 + 3]  = 255;
            }
        }
        UnlockRes(dev, src, took);
    }

    free(colMap);
    if (!drew) {
        UINT32 *f = (UINT32 *)pix;
        for (size_t i = 0; i < (size_t)ow * oh; ++i) f[i] = 0xFF000000u;
    }
    D3D10DDI_HRESOURCE hr; hr.pDrvPrivate = out;
    Vc7ResourceUpdateSubresourceUP11_1(hDevice, hr, ov->Slice * ((out->MipLevels > 0u) ? out->MipLevels : 1u), NULL, pix, ow * 4, 0, 0);
    return S_OK;
}

static void Vc7VideoFillProcessor(D3D11_1DDI_VIDEODEVICEFUNCS *f)
{
    void **p = (void **)f;
    /* every state call that this processor has no use for succeeds and does nothing */
    f->pfnVideoProcessorSetOutputBackgroundColor = (PFND3D11_1DDI_VIDEOPROCESSORSETOUTPUTBACKGROUNDCOLOR)Nop;
    f->pfnVideoProcessorSetOutputAlphaFillMode = (PFND3D11_1DDI_VIDEOPROCESSORSETOUTPUTALPHAFILLMODE)Nop;
    f->pfnVideoProcessorSetOutputConstriction = (PFND3D11_1DDI_VIDEOPROCESSORSETOUTPUTCONSTRICTION)Nop;
    f->pfnVideoProcessorSetOutputStereoMode = (PFND3D11_1DDI_VIDEOPROCESSORSETOUTPUTSTEREOMODE)Nop;
    f->pfnVideoProcessorSetStreamFrameFormat = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMFRAMEFORMAT)Nop;
    f->pfnVideoProcessorSetStreamOutputRate = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMOUTPUTRATE)Nop;
    f->pfnVideoProcessorSetStreamAlpha = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMALPHA)Nop;
    f->pfnVideoProcessorSetStreamPalette = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMPALETTE)Nop;
    f->pfnVideoProcessorSetStreamPixelAspectRatio = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMPIXELASPECTRATIO)Nop;
    f->pfnVideoProcessorSetStreamLumaKey = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMLUMAKEY)Nop;
    f->pfnVideoProcessorSetStreamStereoFormat = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMSTEREOFORMAT)Nop;
    f->pfnVideoProcessorSetStreamAutoProcessingMode = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMAUTOPROCESSINGMODE)Nop;
    f->pfnVideoProcessorSetStreamFilter = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMFILTER)Nop;
    f->pfnVideoProcessorSetStreamRotation = (PFND3D11_1DDI_VIDEOPROCESSORSETSTREAMROTATION)Nop;
    f->pfnVideoProcessorInputViewReadAfterWriteHazard = (PFND3D11_1DDI_VIDEOPROCESSORINPUTVIEWREADAFTERWRITEHAZARD)Nop;
    (void)p;
    f->pfnCalcPrivateVideoProcessorEnumSize = CalcEnumSize;
    f->pfnCreateVideoProcessorEnum = CreateEnum;
    f->pfnDestroyVideoProcessorEnum = DestroyEnum;
    f->pfnCheckVideoProcessorFormat = CheckProcFormat;
    f->pfnGetVideoProcessorCaps = GetProcCaps;
    f->pfnGetVideoProcessorRateConversionCaps = GetRateCaps;
    f->pfnGetVideoProcessorFilterRange = GetFilterRange;
    f->pfnCalcPrivateVideoProcessorSize = CalcProcSize;
    f->pfnCreateVideoProcessor = CreateProc;
    f->pfnDestroyVideoProcessor = DestroyProc;
    f->pfnVideoProcessorSetOutputTargetRect = SetOutTarget;
    f->pfnVideoProcessorSetOutputColorSpace = SetOutColorSpace;
    f->pfnVideoProcessorSetStreamColorSpace = SetStreamColorSpace;
    f->pfnVideoProcessorSetStreamSourceRect = SetStreamSrc;
    f->pfnVideoProcessorSetStreamDestRect = SetStreamDst;
    f->pfnVideoProcessorBlt = ProcessorBlt;
    f->pfnCalcPrivateVideoProcessorInputViewSize = (PFND3D11_1DDI_CALCPRIVATEVIDEOPROCESSORINPUTVIEWSIZE)CalcProcViewSize;
    f->pfnCreateVideoProcessorInputView = CreateProcInputView;
    f->pfnDestroyVideoProcessorInputView = DestroyInputView;
    f->pfnCalcPrivateVideoProcessorOutputViewSize = (PFND3D11_1DDI_CALCPRIVATEVIDEOPROCESSOROUTPUTVIEWSIZE)CalcProcViewSize;
    f->pfnCreateVideoProcessorOutputView = CreateProcOutputView;
    f->pfnDestroyVideoProcessorOutputView = DestroyOutputView;
}

static void FillTable(D3D11_1DDI_VIDEODEVICEFUNCS *f)
{
    void **p = (void **)f;
    for (size_t i = 0; i < sizeof(*f) / sizeof(void *); ++i) p[i] = (void *)NotSupported;
    f->pfnGetVideoDecoderProfileCount = GetProfileCount;
    f->pfnGetVideoDecoderProfile = GetProfile;
    f->pfnCheckVideoDecoderFormat = CheckFormat;
    f->pfnGetVideoDecoderConfigCount = GetConfigCount;
    f->pfnGetVideoDecoderConfig = GetConfig;
    f->pfnGetVideoDecoderBufferTypeCount = GetBufferTypeCount;
    f->pfnGetVideoDecoderBufferInfo = GetBufferInfo;
    f->pfnCalcPrivateVideoDecoderSize = CalcDecoderSize;
    f->pfnCreateVideoDecoder = CreateDecoder;
    f->pfnDestroyVideoDecoder = DestroyDecoder;
    f->pfnVideoDecoderExtension = DecoderExtension;
    f->pfnVideoDecoderBeginFrame = BeginFrame;
    f->pfnVideoDecoderEndFrame = EndFrame;
    f->pfnVideoDecoderSubmitBuffers = SubmitBuffers;
    f->pfnCalcPrivateVideoDecoderOutputViewSize = CalcOutputViewSize;
    f->pfnCreateVideoDecoderOutputView = CreateOutputView;
    f->pfnDestroyVideoDecoderOutputView = DestroyOutputView;
    Vc7VideoFillProcessor(f);
}

static HRESULT APIENTRY RetrieveSubObject(D3D10DDI_HDEVICE, UINT32 id, SIZE_T inSize, void *pIn, SIZE_T, void *)
{
    /* Every version of the video input has the same two leading members: BOOL Relocate; table pointer. */
    if (!Vc7VideoEnabled()) return E_NOTIMPL;
    if (id != 2 && id != 3 && id != 5 && id != 6 && id != 7) return E_NOTIMPL;
    if (!pIn || inSize < sizeof(D3D11_1DDI_VIDEO_INPUT)) return E_INVALIDARG;
    D3D11_1DDI_VIDEO_INPUT *in = (D3D11_1DDI_VIDEO_INPUT *)pIn;
    if (!in->p11VideoDeviceFuncs) return E_INVALIDARG;
    FillTable(in->p11VideoDeviceFuncs);
    return S_OK;
}

extern "C" VOID Vc7VideoHookDevice(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
#if D3D11DDI_MINOR_HEADER_VERSION >= 3
    if (pCreateData->ppfnRetrieveSubObject) *pCreateData->ppfnRetrieveSubObject = RetrieveSubObject;
#endif
}
