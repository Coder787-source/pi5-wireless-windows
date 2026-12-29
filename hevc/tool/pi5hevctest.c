// SPDX-License-Identifier: GPL-2.0
// pi5hevctest file.job [...]: decode each frame on the hardware and compare the picture with
// what a software decoder produced. Needs an administrator.
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pi5hevc_ioctl.h"

/* Column layout (128 bytes wide) to planar I420, cropped to the picture. */
static void ToPlanar(const BYTE *in, const PI5HEVC_FILE *f, BYTE *out)
{
    const BYTE *chroma = in + (size_t)f->Width * f->Height;
    BYTE *cb = out + (size_t)f->PictureWidth * f->PictureHeight;
    BYTE *cr = cb + (size_t)(f->PictureWidth / 2) * (f->PictureHeight / 2);
    unsigned int x, y;
    for (y = 0; y < f->PictureHeight; ++y)
        for (x = 0; x < f->PictureWidth; ++x)
            *out++ = in[(size_t)(x / 128) * f->Height * 128 + (size_t)y * 128 + x % 128];
    for (y = 0; y < f->PictureHeight / 2; ++y)
        for (x = 0; x < f->PictureWidth; x += 2) {
            const BYTE *p = chroma + (size_t)(x / 128) * (f->Height / 2) * 128 + (size_t)y * 128 + x % 128;
            *cb++ = p[0];
            *cr++ = p[1];
        }
}

static int Run(HANDLE device, const char *path)
{
    PI5HEVC_FILE header;
    PI5HEVC_SESSION_IN session;
    BYTE *frame, *planar, *input = NULL;
    size_t frameBytes, pictureBytes;
    unsigned int i, matched = 0, done = 0;
    unsigned long long phase1 = 0, phase2 = 0;
    LARGE_INTEGER frequency, start, stop;
    double seconds = 0;
    DWORD returned;
    FILE *file;

    if (fopen_s(&file, path, "rb") != 0 || fread(&header, sizeof(header), 1, file) != 1 ||
        header.Magic != PI5HEVC_FILE_MAGIC || header.Width > PI5HEVC_MAX_WIDTH ||
        header.Height > PI5HEVC_MAX_HEIGHT || header.PictureWidth > header.Width ||
        header.PictureHeight > header.Height) {
        printf("%s: cannot read it\n", path);
        return 1;
    }
    session.Width = header.Width;
    session.Height = header.Height;
    session.Slots = PI5HEVC_SLOTS;
    session.BitDepth = 8;
    if (!DeviceIoControl(device, IOCTL_PI5HEVC_SESSION, &session, sizeof(session), NULL, 0, &returned, NULL)) {
        printf("%s: session failed, error %lu\n", path, GetLastError());
        fclose(file);
        return 1;
    }
    frameBytes = (size_t)header.Width * header.Height * 3 / 2;
    pictureBytes = (size_t)header.PictureWidth * header.PictureHeight * 3 / 2;
    frame = malloc(frameBytes);
    planar = malloc(pictureBytes);
    if (frame == NULL || planar == NULL) return 1;
    QueryPerformanceFrequency(&frequency);

    for (i = 0; i < header.Frames; ++i) {
        PI5HEVC_JOB job;
        PI5HEVC_DECODE_OUT result = { 0 };
        BYTE md5[16];
        unsigned int slot;

        if (fread(&job, sizeof(job), 1, file) != 1 || job.InputBytes < sizeof(PI5HEVC_DECODE_IN) ||
            job.InputBytes > 16 * 1024 * 1024) break;
        free(input);
        input = malloc(job.InputBytes);
        if (input == NULL || fread(input, job.InputBytes, 1, file) != 1) break;
        slot = ((const PI5HEVC_DECODE_IN *)input)->DstSlot;

        QueryPerformanceCounter(&start);
        if (!DeviceIoControl(device, IOCTL_PI5HEVC_DECODE, input, job.InputBytes, &result, sizeof(result),
                             &returned, NULL)) {
            printf("frame %u: request failed, error %lu\n", i, GetLastError());
            break;
        }
        QueryPerformanceCounter(&stop);
        if (!result.Ok) {
            printf("frame %u: hardware failed in phase %u (timeout %u, status 0x%x, commands %u of %u)\n",
                   i, result.Stage, result.TimedOut, result.Status, result.CfStatus, result.CfNum);
            break;
        }
        seconds += (double)(stop.QuadPart - start.QuadPart) / (double)frequency.QuadPart;
        phase1 += result.Phase1Us;
        phase2 += result.Phase2Us;
        ++done;
        if (!DeviceIoControl(device, IOCTL_PI5HEVC_READ, &slot, sizeof(slot), frame, (DWORD)frameBytes,
                             &returned, NULL)) {
            printf("frame %u: read failed, error %lu\n", i, GetLastError());
            break;
        }
        ToPlanar(frame, &header, planar);
        if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, NULL, 0, planar, (ULONG)pictureBytes, md5, sizeof(md5)) != 0) break;
        if (memcmp(md5, job.Md5, sizeof(md5)) == 0) ++matched;
        else if (matched + 1 == done) { /* keep the first wrong picture for a look */
            char name[MAX_PATH];
            FILE *dump;
            sprintf_s(name, sizeof(name), "%s.frame%u.yuv", path, i);
            if (fopen_s(&dump, name, "wb") == 0) {
                fwrite(planar, pictureBytes, 1, dump);
                fclose(dump);
            }
            printf("frame %u: picture differs from software decode\n", i);
        }
    }
    printf("%s: %ux%u, %u of %u frames identical to software decode", path, header.PictureWidth,
           header.PictureHeight, matched, header.Frames);
    if (done)
        printf("; hardware %.2f + %.2f ms per frame, %.0f frames per second", (double)phase1 / 1000.0 / done,
               (double)phase2 / 1000.0 / done, (double)done / seconds);
    printf("\n");
    free(input);
    free(frame);
    free(planar);
    fclose(file);
    return matched == header.Frames ? 0 : 1;
}

int main(int argc, char **argv)
{
    HANDLE device;
    int i, failed = 0;
    if (argc < 2) {
        printf("usage: pi5hevctest file.job [...]\n");
        return 2;
    }
    device = CreateFileA(PI5HEVC_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        printf("cannot open the decoder, error %lu\n", GetLastError());
        return 1;
    }
    for (i = 1; i < argc; ++i) failed |= Run(device, argv[i]);
    CloseHandle(device);
    return failed;
}
