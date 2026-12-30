// SPDX-License-Identifier: GPL-2.0
// Lets the graphics driver's video decode calls reach the HEVC decoder driver. The graphics driver
// cannot open devices itself, so it loads this and hands over each picture's DXVA buffers.
#include <windows.h>
#include <stdio.h>
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include "../user/dxvadec.h"

typedef struct BRIDGE {
    HANDLE device;
    DXVADEC *decoder;
    unsigned char *picture;
    size_t picture_capacity;
} BRIDGE;

static void Note(const char *text);
static int Tracing;

static int on_format(void *context, const H265_FORMAT *f)
{
    BRIDGE *b = (BRIDGE *)context;
    PI5HEVC_SESSION_IN session = { f->width, f->height, f->slots, f->bit_depth };
    DWORD returned;
    if (DeviceIoControl(b->device, IOCTL_PI5HEVC_SESSION, &session, sizeof(session), NULL, 0, &returned, NULL)) return 0;
    if (Tracing) {
        char text[160];
        snprintf(text, sizeof(text), "session request failed: %ux%u, %u slots, %u-bit, error %lu", f->width, f->height, f->slots, f->bit_depth, GetLastError());
        Note(text);
    }
    return -1;
}

static int on_decode(void *context, const void *job, size_t bytes)
{
    BRIDGE *b = (BRIDGE *)context;
    PI5HEVC_DECODE_OUT out;
    DWORD returned;
    memset(&out, 0, sizeof(out));
    if (!DeviceIoControl(b->device, IOCTL_PI5HEVC_DECODE, (void *)job, (DWORD)bytes, &out, sizeof(out), &returned, NULL)) {
        if (Tracing) { char text[96]; snprintf(text, sizeof(text), "decode request failed: %u bytes, error %lu", (unsigned)bytes, GetLastError()); Note(text); }
        return -1;
    }
    if (!out.Ok && Tracing) {
        char text[128];
        snprintf(text, sizeof(text), "hardware failed: phase %u, timeout %u, status 0x%x", out.Stage, out.TimedOut, out.Status);
        Note(text);
    }
    return out.Ok ? 0 : -1;
}

static int on_read(void *context, const PI5HEVC_NV12_IN *in, void *data, size_t bytes)
{
    BRIDGE *b = (BRIDGE *)context;
    DWORD returned;
    if (DeviceIoControl(b->device, IOCTL_PI5HEVC_READ_NV12, (void *)in, sizeof(*in), data, (DWORD)bytes, &returned, NULL)) return 0;
    if (Tracing) { char text[96]; snprintf(text, sizeof(text), "read request failed: %u bytes, error %lu", (unsigned)bytes, GetLastError()); Note(text); }
    return -1;
}

__declspec(dllexport) void *WINAPI Pi5HevcOpen(void)
{
    static const DXVADEC_IO io = { on_format, on_decode, on_read };
    BRIDGE *b = (BRIDGE *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->device = CreateFileW(L"\\\\.\\Pi5Hevc", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, 0, NULL);
    if (b->device == INVALID_HANDLE_VALUE) {
        b->device = CreateFileW(L"\\\\.\\Pi5Hevc", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (b->device != INVALID_HANDLE_VALUE) b->decoder = dxvadec_new(&io, b);
    if (b->device == INVALID_HANDLE_VALUE || !b->decoder) {
        if (b->device != INVALID_HANDLE_VALUE) CloseHandle(b->device);
        free(b);
        return NULL;
    }
    return b;
}

__declspec(dllexport) void WINAPI Pi5HevcClose(void *handle)
{
    BRIDGE *b = (BRIDGE *)handle;
    if (!b) return;
    dxvadec_free(b->decoder);
    CloseHandle(b->device);
    free(b->picture);
    free(b);
}

/* A new stream or a seek. */
__declspec(dllexport) void WINAPI Pi5HevcReset(void *handle)
{
    BRIDGE *b = (BRIDGE *)handle;
    if (b) dxvadec_reset(b->decoder);
}

/* Decodes one picture into the app's surface: luma rows, then chroma rows, pitch bytes apart,
 * the chroma starting at row surface_height. Returns 0 on success. */
extern void (*dxvadec_trace)(const char *text);

static void Note(const char *text)
{
    char path[MAX_PATH], line[256];
    DWORD written, length;
    HANDLE file;
    SYSTEMTIME t;
    if (!GetEnvironmentVariableA("ProgramData", path, MAX_PATH - 24)) return;
    lstrcatA(path, "\\pi5hevc-bridge.log");
    file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    GetLocalTime(&t);
    length = (DWORD)snprintf(line, sizeof(line), "%02u:%02u:%02u.%03u %s\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text);
    WriteFile(file, line, length, &written, NULL);
    CloseHandle(file);
}

__declspec(dllexport) int WINAPI Pi5HevcFrame(void *handle, const void *picture, const void *qmatrix,
                                              const void *slices, unsigned int slice_bytes,
                                              const void *bitstream, unsigned int bitstream_bytes,
                                              void *surface, unsigned int pitch, unsigned int surface_height)
{
    BRIDGE *b = (BRIDGE *)handle;
    const DXVA_PicParams_HEVC *pic = (const DXVA_PicParams_HEVC *)picture;
    unsigned int w = 0, h = 0, row, bytes_per_row, rows;
    size_t need;
    const unsigned char *src;
    unsigned char *dst = (unsigned char *)surface;
    int result;

    if (!b || !pic || !surface) return -1;
    if (GetEnvironmentVariableA("PI5HEVC_TRACE", NULL, 0)) {
        char text[200];
        dxvadec_trace = Note;
        Tracing = 1;
        snprintf(text, sizeof(text), "Pi5HevcFrame: pic %ux%u slices %u bytes, bitstream %u, surface %p pitch %u height %u",
                  (unsigned)pic->PicWidthInMinCbsY, (unsigned)pic->PicHeightInMinCbsY, slice_bytes, bitstream_bytes, surface, pitch, surface_height);
        Note(text);
    }
    /* Largest picture the decoder driver takes. */
    need = (size_t)PI5HEVC_MAX_WIDTH * PI5HEVC_MAX_HEIGHT * 2 * 3 / 2;
    if (!b->picture) {
        b->picture = (unsigned char *)malloc(need);
        if (!b->picture) return -1;
        b->picture_capacity = need;
    }
    result = dxvadec_frame(b->decoder, pic, (const DXVA_Qmatrix_HEVC *)qmatrix, (const DXVA_Slice_HEVC_Short *)slices,
                           slice_bytes / (unsigned int)sizeof(DXVA_Slice_HEVC_Short), (const unsigned char *)bitstream, bitstream_bytes, b->picture, b->picture_capacity, &w, &h);
    if (dxvadec_trace) { char text[64]; snprintf(text, sizeof(text), "Pi5HevcFrame: decoded %ux%u result %d", w, h, result); Note(text); }
    if (result) return result;
    bytes_per_row = w * (pic->bit_depth_luma_minus8 ? 2u : 1u);
    if (bytes_per_row > pitch) bytes_per_row = pitch;
    src = b->picture;
    rows = h < surface_height ? h : surface_height;
    for (row = 0; row < rows; ++row)
        memcpy(dst + (size_t)row * pitch, src + (size_t)row * w * (pic->bit_depth_luma_minus8 ? 2u : 1u), bytes_per_row);
    src += (size_t)h * w * (pic->bit_depth_luma_minus8 ? 2u : 1u);
    dst += (size_t)surface_height * pitch;
    rows = (h + 1) / 2;
    if (rows > (surface_height + 1) / 2) rows = (surface_height + 1) / 2;
    for (row = 0; row < rows; ++row)
        memcpy(dst + (size_t)row * pitch, src + (size_t)row * w * (pic->bit_depth_luma_minus8 ? 2u : 1u), bytes_per_row);
    if (dxvadec_trace) Note("Pi5HevcFrame: copied to the surface");
    return 0;
}
