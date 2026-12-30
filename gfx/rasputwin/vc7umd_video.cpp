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

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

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

/* Video decode stays off unless PI5_VIDEO_DECODE is set, until every stage works together. */
extern "C" BOOL Vc7VideoEnabled(void)
{
    static LONG state;   /* 0 unknown, 1 off, 2 on */
    LONG s = state;
    if (s == 0) {
        char v[8];
        s = GetEnvironmentVariableA("PI5_VIDEO_DECODE", v, sizeof(v)) ? 2 : 1;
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
            if (from && to) memcpy(to + dstSub * layer, from + srcSub * layer, (size_t)layer);
            UnlockRes(dev, dst, tookDst);
            UnlockRes(dev, src, tookSrc);
        }
    }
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

static HRESULT APIENTRY NotSupported(void) { return E_NOTIMPL; }

/* Stage D fills the video processor entries; until then they stay "not supported". */
static void Vc7VideoFillProcessor(D3D11_1DDI_VIDEODEVICEFUNCS *f) { (void)f; }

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
