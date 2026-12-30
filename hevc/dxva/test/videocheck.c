/* Checks the video decode interface of the graphics driver through Direct3D 11: profiles, NV12
 * surfaces, decoder and output views, and one frame of buffers. Sets PI5_VIDEO_DECODE for
 * itself only. SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>

static const GUID MAIN   = { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
static const GUID MAIN10 = { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } };
static const GUID IID_VIDEODEVICE = { 0x10EC4D5B, 0x975A, 0x4689, { 0xB9, 0xE4, 0xD0, 0xAA, 0xC3, 0x0F, 0xE3, 0x33 } };
static const GUID IID_VIDEOCONTEXT = { 0x61F21C45, 0x3C0E, 0x4a74, { 0x9C, 0xEA, 0x67, 0x10, 0x0D, 0x9A, 0xD5, 0xE4 } };

#define STEP(what, hr) do { printf("%-44s 0x%08lx %s\n", what, (unsigned long)(hr), FAILED(hr) ? "FAILED" : "ok"); fflush(stdout); } while (0)

int main(int argc, char **argv)
{
    int is10 = argc > 1 && argv[1][0] == '1';
    UINT W = 1920, H = 1088;
    SetEnvironmentVariableA("PI5_VIDEO_DECODE", "1");

    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                   D3D11_SDK_VERSION, &dev, &fl, &ctx);
    STEP("D3D11CreateDevice (hardware, video)", hr);
    if (FAILED(hr)) return 1;

    ID3D11VideoDevice *vd = NULL; ID3D11VideoContext *vc = NULL;
    hr = ID3D11Device_QueryInterface(dev, &IID_VIDEODEVICE, (void **)&vd);
    STEP("ID3D11VideoDevice", hr);
    if (FAILED(hr)) return 1;
    ID3D11DeviceContext_QueryInterface(ctx, &IID_VIDEOCONTEXT, (void **)&vc);

    UINT n = ID3D11VideoDevice_GetVideoDecoderProfileCount(vd);
    printf("decoder profiles: %u\n", n);
    int haveMain = 0, haveMain10 = 0;
    for (UINT i = 0; i < n; ++i) {
        GUID g; ID3D11VideoDevice_GetVideoDecoderProfile(vd, i, &g);
        printf("  %08lx-%04x-%04x\n", g.Data1, g.Data2, g.Data3);
        if (IsEqualGUID(&g, &MAIN)) haveMain = 1;
        if (IsEqualGUID(&g, &MAIN10)) haveMain10 = 1;
    }
    BOOL ok = FALSE;
    hr = ID3D11VideoDevice_CheckVideoDecoderFormat(vd, &MAIN, DXGI_FORMAT_NV12, &ok);
    printf("HEVC Main NV12 supported: %d (hr 0x%08lx)\n", ok, (unsigned long)hr);
    hr = ID3D11VideoDevice_CheckVideoDecoderFormat(vd, &MAIN10, DXGI_FORMAT_P010, &ok);
    printf("HEVC Main10 P010 supported: %d (hr 0x%08lx)\n", ok, (unsigned long)hr);
    if (!haveMain && !haveMain10) { puts("no HEVC profile reported"); return 2; }

    const GUID *prof = is10 ? &MAIN10 : &MAIN;
    DXGI_FORMAT fmt = is10 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    D3D11_VIDEO_DECODER_DESC dd = { *prof, W, H, fmt };
    UINT nc = 0;
    hr = ID3D11VideoDevice_GetVideoDecoderConfigCount(vd, &dd, &nc);
    printf("configs: %u\n", nc);
    D3D11_VIDEO_DECODER_CONFIG cfg;
    hr = ID3D11VideoDevice_GetVideoDecoderConfig(vd, &dd, 0, &cfg);
    STEP("GetVideoDecoderConfig", hr);

    D3D11_TEXTURE2D_DESC td = { W, H, 1, 4, fmt, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DECODER, 0, 0 };
    ID3D11Texture2D *tex = NULL;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
    STEP("CreateTexture2D (video surface x4)", hr);
    if (FAILED(hr)) return 3;

    ID3D11VideoDecoder *dec = NULL;
    hr = ID3D11VideoDevice_CreateVideoDecoder(vd, &dd, &cfg, &dec);
    STEP("CreateVideoDecoder", hr);
    if (FAILED(hr)) return 4;

    D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ov = { *prof, D3D11_VDOV_DIMENSION_TEXTURE2D, { { 0 } } };
    ID3D11VideoDecoderOutputView *view = NULL;
    hr = ID3D11VideoDevice_CreateVideoDecoderOutputView(vd, (ID3D11Resource *)tex, &ov, &view);
    STEP("CreateVideoDecoderOutputView", hr);
    if (FAILED(hr)) return 5;

    hr = ID3D11VideoContext_DecoderBeginFrame(vc, dec, view, 0, NULL);
    STEP("DecoderBeginFrame", hr);
    D3D11_VIDEO_DECODER_BUFFER_DESC bd[2]; memset(bd, 0, sizeof(bd));
    UINT types[2] = { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, D3D11_VIDEO_DECODER_BUFFER_BITSTREAM };
    for (int i = 0; i < 2; ++i) {
        void *p = NULL; UINT sz = 0;
        hr = ID3D11VideoContext_GetDecoderBuffer(vc, dec, types[i], &sz, &p);
        printf("GetDecoderBuffer type %u: size %u ptr %p hr 0x%08lx\n", types[i], sz, p, (unsigned long)hr);
        if (SUCCEEDED(hr) && p) { memset(p, 0x5a, 64); ID3D11VideoContext_ReleaseDecoderBuffer(vc, dec, types[i]); }
        bd[i].BufferType = types[i]; bd[i].DataSize = 64;
    }
    hr = ID3D11VideoContext_SubmitDecoderBuffers(vc, dec, 2, bd);
    STEP("SubmitDecoderBuffers", hr);
    hr = ID3D11VideoContext_DecoderEndFrame(vc, dec);
    STEP("DecoderEndFrame", hr);
    puts("done");
    return 0;
}
