// SPDX-License-Identifier: GPL-2.0
// pi5hevcdec [--md5 file.framemd5] [--repeat n] clip.hevc   decode on the Pi, compare pictures
// pi5hevcdec --dump file.job clip.hevc                      only write the jobs (any system)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#else
#define CTL_CODE(type, function, method, access) 0
#endif
#include "../pi5hevc_ioctl.h"
#include "../user/h265dec.h"
#include "../validate.h"

typedef struct TOOL {
    H265_FORMAT format;
    FILE *dump;
    unsigned int jobs, outputs, matched, expected_count;
    unsigned char (*expected)[16];
    unsigned int job_of_slot[PI5HEVC_SLOTS];
    double seconds;
#ifdef _WIN32
    HANDLE device;
    unsigned char *nv12, *i420;
    unsigned char *reference; /* raw I420 pictures to compare byte by byte */
    size_t reference_bytes;
#endif
} TOOL;

static int OnFormat(void *context, const H265_FORMAT *f)
{
    TOOL *t = context;
    t->format = *f;
    printf("video %ux%u (buffers %ux%u)\n", f->picture_width, f->picture_height, f->width, f->height);
#ifdef _WIN32
    if (t->device) {
        PI5HEVC_SESSION_IN session;
        DWORD returned;
        session.Width = f->width;
        session.Height = f->height;
        session.Slots = f->slots;
        session.BitDepth = f->bit_depth;
        if (!DeviceIoControl(t->device, IOCTL_PI5HEVC_SESSION, &session, sizeof(session), NULL, 0, &returned, NULL)) {
            printf("session failed, error %lu\n", GetLastError());
            return -1;
        }
        free(t->nv12);
        free(t->i420);
        t->nv12 = malloc((size_t)f->picture_width * f->picture_height * 3 / 2 * (f->bit_depth > 8 ? 2 : 1));
        t->i420 = malloc((size_t)f->picture_width * f->picture_height * 3 / 2 * (f->bit_depth > 8 ? 2 : 1));
        if (!t->nv12 || !t->i420) return -1;
    }
#endif
    return 0;
}

static int OnDecode(void *context, const void *job, size_t bytes)
{
    TOOL *t = context;
    const PI5HEVC_DECODE_IN *in = job;
    const unsigned long long *commands = (const unsigned long long *)(in + 1);
    PI5HEVC_GEOMETRY geometry = { 0 };
    unsigned int i;
    geometry.width = in->FrameSize & 0xFFFF;
    geometry.height = in->FrameSize >> 16;
    geometry.depth = t->format.bit_depth;
    for (i = 0; i < in->CommandCount; ++i)
        if (!Pi5HevcRegisterOk(&geometry, (unsigned int)commands[i], (unsigned int)(commands[i] >> 32))) {
            printf("picture %u: the driver would refuse register %u = 0x%x\n", t->jobs,
                   (unsigned int)commands[i], (unsigned int)(commands[i] >> 32));
            return -1;
        }
    if ((in->Config2 & 0x3FF) != (geometry.depth == 10 ? 0x3AAu : 0x88u) || ((in->Config2 >> 10) & 7) != geometry.log2Ctb ||
        in->HeightInCtbs != (geometry.height + (1u << geometry.log2Ctb) - 1) >> geometry.log2Ctb) {
        printf("picture %u: the driver would refuse the second phase's settings\n", t->jobs);
        return -1;
    }
    t->job_of_slot[in->DstSlot] = t->jobs++;
    if (t->dump) {
        unsigned int header[6] = { 0 };
        header[0] = (unsigned int)bytes;
        header[1] = in->CurrPoc;
        fwrite(header, sizeof(header), 1, t->dump);
        fwrite(job, bytes, 1, t->dump);
    }
#ifdef _WIN32
    if (t->device) {
        PI5HEVC_DECODE_OUT out = { 0 };
        LARGE_INTEGER frequency, start, stop;
        DWORD returned;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        if (!DeviceIoControl(t->device, IOCTL_PI5HEVC_DECODE, (void *)job, (DWORD)bytes, &out, sizeof(out),
                             &returned, NULL)) {
            printf("picture %u: request failed, error %lu\n", t->jobs - 1, GetLastError());
            return -1;
        }
        QueryPerformanceCounter(&stop);
        t->seconds += (double)(stop.QuadPart - start.QuadPart) / (double)frequency.QuadPart;
        if (!out.Ok) {
            printf("picture %u: hardware failed in phase %u (timeout %u, status 0x%x, commands %u of %u)\n",
                   t->jobs - 1, out.Stage, out.TimedOut, out.Status, out.CfStatus, out.CfNum);
            return -1;
        }
    }
#endif
    return 0;
}

#ifdef _WIN32
/* Where a picture differs from the expected one, plane by plane. */
static void Differences(const unsigned char *got, const unsigned char *want, unsigned int w, unsigned int h,
                        unsigned int picture)
{
    static const char *const name[3] = { "luma", "Cb", "Cr" };
    unsigned int plane, x, y;
    for (plane = 0; plane < 3; ++plane) {
        const unsigned int pw = plane ? w / 2 : w, ph = plane ? h / 2 : h;
        unsigned int count = 0, x0 = pw, y0 = ph, x1 = 0, y1 = 0, largest = 0;
        for (y = 0; y < ph; ++y)
            for (x = 0; x < pw; ++x) {
                const int d = (int)got[(size_t)y * pw + x] - (int)want[(size_t)y * pw + x];
                if (!d) continue;
                ++count;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
                if ((unsigned int)(d < 0 ? -d : d) > largest) largest = (unsigned int)(d < 0 ? -d : d);
            }
        if (count)
            printf("picture %u %s: %u of %u differ, x %u-%u, y %u-%u, by up to %u\n",
                   picture, name[plane], count, pw * ph, x0, x1, y0, y1, largest);
        got += (size_t)pw * ph;
        want += (size_t)pw * ph;
    }
}
#endif

static int OnOutput(void *context, unsigned int slot, long long time)
{
    TOOL *t = context;
    (void)time;
    if (t->dump) printf("output %u\n", t->job_of_slot[slot]);
#ifdef _WIN32
    if (t->device) {
        const unsigned int w = t->format.picture_width, h = t->format.picture_height;
        const unsigned int depth = t->format.bit_depth;
        const size_t bytes = (size_t)w * h * 3 / 2 * (depth > 8 ? 2 : 1);
        PI5HEVC_NV12_IN read;
        LARGE_INTEGER frequency, start, stop;
        unsigned char md5[16], *cb, *cr;
        size_t i;
        DWORD returned;
        read.Slot = slot;
        read.Stride = w * (depth > 8 ? 2 : 1);
        read.Depth = depth;
        read.Left = t->format.left;
        read.Top = t->format.top;
        read.Width = w;
        read.Height = h;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        if (!DeviceIoControl(t->device, IOCTL_PI5HEVC_READ_NV12, &read, sizeof(read), t->nv12, (DWORD)bytes,
                             &returned, NULL)) {
            printf("read failed, error %lu\n", GetLastError());
            return -1;
        }
        QueryPerformanceCounter(&stop);
        t->seconds += (double)(stop.QuadPart - start.QuadPart) / (double)frequency.QuadPart;
        if (depth > 8) { /* P010 to the planar 10-bit layout: samples in the low bits */
            const unsigned short *from = (const unsigned short *)t->nv12;
            unsigned short *luma = (unsigned short *)t->i420, *u_plane = luma + (size_t)w * h;
            unsigned short *v_plane = u_plane + (size_t)(w / 2) * (h / 2);
            for (i = 0; i < (size_t)w * h; ++i) luma[i] = (unsigned short)(from[i] >> 6);
            for (i = 0; i < (size_t)(w / 2) * (h / 2); ++i) {
                u_plane[i] = (unsigned short)(from[(size_t)w * h + 2 * i] >> 6);
                v_plane[i] = (unsigned short)(from[(size_t)w * h + 2 * i + 1] >> 6);
            }
        } else {
            memcpy(t->i420, t->nv12, (size_t)w * h);
            cb = t->i420 + (size_t)w * h;
            cr = cb + (size_t)(w / 2) * (h / 2);
            for (i = 0; i < (size_t)(w / 2) * (h / 2); ++i) {
                cb[i] = t->nv12[(size_t)w * h + 2 * i];
                cr[i] = t->nv12[(size_t)w * h + 2 * i + 1];
            }
        }
        if (depth == 8 && t->reference && (size_t)(t->outputs + 1) * bytes <= t->reference_bytes)
            Differences(t->i420, t->reference + (size_t)t->outputs * bytes, w, h, t->outputs);
        if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, NULL, 0, t->i420, (ULONG)bytes, md5, sizeof(md5)) == 0 &&
            t->outputs < t->expected_count && memcmp(md5, t->expected[t->outputs], 16) == 0)
            ++t->matched;
        else if (t->expected_count && t->matched == t->outputs)
            printf("picture %u is the first that differs from software decode\n", t->outputs);
    }
#endif
    ++t->outputs;
    return 0;
}

static unsigned char *Load(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    long length;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) == 0 && (length = ftell(file)) > 0 && fseek(file, 0, SEEK_SET) == 0) {
        data = malloc((size_t)length);
        if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
            free(data);
            data = NULL;
        }
        *size = (size_t)length;
    }
    fclose(file);
    return data;
}

/* ffmpeg -f framemd5: lines of "stream, dts, pts, duration, size, md5". */
static void LoadExpected(TOOL *t, const char *path)
{
    FILE *file = fopen(path, "r");
    char line[256];
    if (!file) return;
    t->expected = malloc(100000 * 16);
    while (t->expected && t->expected_count < 100000 && fgets(line, sizeof(line), file)) {
        char *hex = strrchr(line, ',');
        unsigned int i, value;
        if (line[0] == '#' || !hex) continue;
        while (*++hex == ' ') {}
        for (i = 0; i < 16 && sscanf(hex + 2 * i, "%2x", &value) == 1; ++i)
            t->expected[t->expected_count][i] = (unsigned char)value;
        if (i == 16) ++t->expected_count;
    }
    fclose(file);
}

int main(int argc, char **argv)
{
    static TOOL tool;
    const H265DEC_CALLBACKS callbacks = { OnFormat, OnDecode, OnOutput };
    const char *clip = NULL, *md5 = NULL, *dump = NULL, *yuv = NULL;
    unsigned char *data;
    size_t size = 0;
    H265DEC *decoder;
    int i, result, pass, passes = 1;

    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--md5") && i + 1 < argc) md5 = argv[++i];
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--yuv") && i + 1 < argc) yuv = argv[++i];
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) passes = atoi(argv[++i]);
        else clip = argv[i];
    }
    if (!clip || !(data = Load(clip, &size))) {
        printf("usage: pi5hevcdec [--md5 file.framemd5] [--repeat n] [--dump file.job] clip.hevc\n");
        return 2;
    }
    if (md5) LoadExpected(&tool, md5);
#ifdef _WIN32
    if (yuv) tool.reference = Load(yuv, &tool.reference_bytes);
#else
    (void)yuv;
#endif
    if (dump) {
        tool.dump = fopen(dump, "wb");
        if (!tool.dump) return 2;
    } else {
#ifdef _WIN32
        tool.device = CreateFileA(PI5HEVC_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (tool.device == INVALID_HANDLE_VALUE) {
            printf("cannot open the decoder, error %lu\n", GetLastError());
            return 1;
        }
#endif
    }
    decoder = h265dec_new(&callbacks, &tool);
    if (!decoder) return 1;
    result = 0;
    for (pass = 0; pass < passes && !result; ++pass) {
        h265dec_flush(decoder);
        tool.outputs = tool.matched = 0;
        result = h265dec_decode(decoder, data, size, 0);
        if (h265dec_drain(decoder)) result = -1;
        if (tool.expected_count && (tool.matched != tool.expected_count || tool.outputs != tool.expected_count))
            result = -1;
    }
    printf("%s: %u pictures decoded, %u shown", clip, tool.jobs, tool.outputs);
    if (tool.expected_count) printf(", %u of %u identical to software decode", tool.matched, tool.expected_count);
    if (tool.seconds > 0) printf(", %.0f frames per second", (double)tool.jobs / tool.seconds);
    printf(result ? " - FAILED\n" : "\n");
    h265dec_free(decoder);
    free(data);
    if (tool.dump) fclose(tool.dump);
    return result ? 1 : 0;
}
