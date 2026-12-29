// SPDX-License-Identifier: GPL-2.0
// pi5hevcmfttest [--windows] clip.mp4 clip.framemd5
// Decodes through pi5hevcmft.dll (next to this program), or with --windows through whatever
// Windows itself picks, and compares every picture with software decode.
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

DEFINE_GUID(CLSID_Pi5HevcDecoder, 0x7c1e5c0a, 0x3b5f, 0x4b7e, 0x9c, 0x0d, 0x5a, 0x1d, 0x2e, 0x8f, 0x6b, 0x41);

static void Check(HRESULT hr, const char *what)
{
    if (SUCCEEDED(hr)) return;
    printf("%s failed: 0x%08lx\n", what, (unsigned long)hr);
    exit(1);
}

static std::vector<std::string> expected;
static unsigned int shown, matched;
static bool deep; /* P010 pictures, checked as 10-bit planar */

static std::string Md5(const std::vector<BYTE> &data)
{
    BYTE digest[16] = {};
    BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, (PUCHAR)data.data(), (ULONG)data.size(), digest, sizeof(digest));
    char text[33];
    for (int i = 0; i < 16; ++i) sprintf_s(text + 2 * i, 3, "%02x", digest[i]);
    return text;
}

/* Where the time goes: reading the file, decoding, fetching pictures, checking them. */
static double spent[4];
struct Timed {
    int part;
    LARGE_INTEGER from;
    explicit Timed(int p) : part(p) { QueryPerformanceCounter(&from); }
    ~Timed()
    {
        LARGE_INTEGER to, f;
        QueryPerformanceCounter(&to);
        QueryPerformanceFrequency(&f);
        spent[part] += (double)(to.QuadPart - from.QuadPart) * 1000 / (double)f.QuadPart;
    }
};

static void Picture(IMFSample *sample, UINT32 w, UINT32 h)
{
    Timed timed(3);
    IMFMediaBuffer *buffer = nullptr;
    BYTE *data = nullptr;
    DWORD bytes = 0;
    Check(sample->ConvertToContiguousBuffer(&buffer), "contiguous buffer");
    Check(buffer->Lock(&data, nullptr, &bytes), "lock");
    /* Decoders may pad the height; chroma follows the padded luma. */
    const size_t line = (size_t)w * (deep ? 2 : 1);
    const UINT32 rows = (UINT32)(bytes / line * 2 / 3);
    std::vector<BYTE> planar(line * h * 3 / 2);
    memcpy(planar.data(), data, line * h);
    const BYTE *chroma = data + line * (rows >= h ? rows : h);
    const size_t samples = (size_t)w * h, quarter = samples / 4;
    if (deep) {
        unsigned short *to = (unsigned short *)planar.data();
        const unsigned short *from = (const unsigned short *)chroma;
        for (size_t i = 0; i < samples; ++i) to[i] >>= 6;
        for (size_t i = 0; i < quarter; ++i) {
            to[samples + i] = (unsigned short)(from[2 * i] >> 6);
            to[samples + quarter + i] = (unsigned short)(from[2 * i + 1] >> 6);
        }
    } else {
        for (size_t i = 0; i < quarter; ++i) {
            planar[samples + i] = chroma[2 * i];
            planar[samples + quarter + i] = chroma[2 * i + 1];
        }
    }
    buffer->Unlock();
    buffer->Release();
    if (shown < expected.size() && Md5(planar) == expected[shown]) ++matched;
    else if (shown - matched == 0) printf("picture %u is the first that differs\n", shown);
    ++shown;
}

static void Size(IMFMediaType *type, UINT32 *w, UINT32 *h)
{
    GUID subtype = {};
    type->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (subtype == MFVideoFormat_P010) deep = true;
    Check(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, w, h), "frame size");
}

static void Pull(IMFTransform *decoder, UINT32 *w, UINT32 *h)
{
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER output = {};
        DWORD status = 0;
        HRESULT hr;
        {
            Timed timed(2);
            hr = decoder->ProcessOutput(0, 1, &output, &status);
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            IMFMediaType *type = nullptr;
            Check(decoder->GetOutputAvailableType(0, 0, &type), "new output type");
            Check(decoder->SetOutputType(0, type, 0), "set new output type");
            Size(type, w, h);
            type->Release();
            continue;
        }
        Check(hr, "ProcessOutput");
        Picture(output.pSample, *w, *h);
        output.pSample->Release();
    }
}

static void List()
{
    MFT_REGISTER_TYPE_INFO input = { MFMediaType_Video, MFVideoFormat_HEVC };
    IMFActivate **activate = nullptr;
    UINT32 count = 0;
    Check(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
                        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                    &input, nullptr, &activate, &count), "MFTEnumEx");
    printf("H.265 decoders Windows offers, first choice first:\n");
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t name[256] = L"?";
        activate[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr);
        printf("  %u. %ls\n", i + 1, name);
        activate[i]->Release();
    }
    CoTaskMemFree(activate);
}

int main(int argc, char **argv)
{
    const bool windows = argc > 1 && !strcmp(argv[1], "--windows");
    if (argc != (windows ? 4 : 3)) {
        printf("pi5hevcmfttest [--windows] clip.mp4 clip.framemd5\n");
        return 2;
    }
    FILE *list = nullptr;
    char line[512];
    if (fopen_s(&list, argv[argc - 1], "r")) return printf("cannot read %s\n", argv[argc - 1]), 2;
    while (fgets(line, sizeof(line), list)) {
        const char *comma = strrchr(line, ',');
        if (line[0] == '#' || !comma) continue;
        ++comma;
        while (*comma == ' ') ++comma;
        expected.emplace_back(comma, strcspn(comma, "\r\n"));
    }
    fclose(list);

    Check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
    Check(MFStartup(MF_VERSION), "Media Foundation");
    List();

    wchar_t path[MAX_PATH], full[MAX_PATH];
    MultiByteToWideChar(CP_ACP, 0, argv[argc - 2], -1, path, MAX_PATH);
    GetFullPathNameW(path, MAX_PATH, full, nullptr);
    IMFSourceReader *reader = nullptr;
    Check(MFCreateSourceReaderFromURL(full, nullptr, &reader), "open clip");
    const DWORD video = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    UINT32 w = 0, h = 0;
    IMFTransform *decoder = nullptr;
    LARGE_INTEGER start, end, frequency;

    if (windows) {
        IMFMediaType *type = nullptr;
        Check(MFCreateMediaType(&type), "type");
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        /* The clip's own depth decides: ask for P010 first, which only a 10-bit clip can give. */
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_P010);
        if (FAILED(reader->SetCurrentMediaType(video, nullptr, type))) {
            type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
            Check(reader->SetCurrentMediaType(video, nullptr, type), "ask for NV12");
        }
        type->Release();
        Check(reader->GetCurrentMediaType(video, &type), "current type");
        Size(type, &w, &h);
        {
            GUID got = {};
            type->GetGUID(MF_MT_SUBTYPE, &got);
            deep = got == MFVideoFormat_P010;
        }
        type->Release();
        IMFSourceReaderEx *ex = nullptr;
        if (SUCCEEDED(reader->QueryInterface(IID_PPV_ARGS(&ex)))) {
            GUID category;
            IMFTransform *used = nullptr;
            for (DWORD i = 0; SUCCEEDED(ex->GetTransformForStream(video, i, &category, &used)); ++i) {
                IMFAttributes *attributes = nullptr;
                wchar_t name[256] = L"(no name)";
                if (SUCCEEDED(used->GetAttributes(&attributes))) {
                    attributes->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr);
                    attributes->Release();
                }
                if (category == MFT_CATEGORY_VIDEO_DECODER) printf("Windows chose: %ls\n", name);
                used->Release();
            }
            ex->Release();
        }
    } else {
        const HMODULE library = LoadLibraryExW(L"pi5hevcmft.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
        if (!library) return printf("cannot load pi5hevcmft.dll\n"), 1;
        typedef HRESULT(STDAPICALLTYPE *GetClassObject)(REFCLSID, REFIID, void **);
        const GetClassObject get = (GetClassObject)(void *)GetProcAddress(library, "DllGetClassObject");
        IClassFactory *factory = nullptr;
        Check(get(CLSID_Pi5HevcDecoder, IID_PPV_ARGS(&factory)), "class factory");
        Check(factory->CreateInstance(nullptr, IID_PPV_ARGS(&decoder)), "create decoder");
        factory->Release();
        IMFMediaType *type = nullptr;
        Check(reader->GetNativeMediaType(video, 0, &type), "clip type");
        Check(reader->SetCurrentMediaType(video, nullptr, type), "compressed output");
        type->Release();
        Check(reader->GetCurrentMediaType(video, &type), "current type");
        Check(decoder->SetInputType(0, type, 0), "SetInputType");
        type->Release();
        Check(decoder->GetOutputAvailableType(0, 0, &type), "output type");
        Check(decoder->SetOutputType(0, type, 0), "SetOutputType");
        Size(type, &w, &h);
        type->Release();
    }

    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (;;) {
        DWORD flags = 0;
        IMFSample *sample = nullptr;
        {
            Timed timed(0);
            Check(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample), "ReadSample");
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            IMFMediaType *type = nullptr;
            if (windows && SUCCEEDED(reader->GetCurrentMediaType(video, &type))) {
                Size(type, &w, &h);
                type->Release();
            }
        }
        if (sample) {
            if (windows) Picture(sample, w, h);
            else {
                {
                    Timed timed(1);
                    Check(decoder->ProcessInput(0, sample, 0), "ProcessInput");
                }
                Pull(decoder, &w, &h);
            }
            sample->Release();
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    if (decoder) {
        Check(decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), "drain");
        Pull(decoder, &w, &h);
        decoder->Release();
    }
    QueryPerformanceCounter(&end);
    printf("Pi 5 decoder loaded: %s\n", GetModuleHandleW(L"pi5hevcmft.dll") ? "yes" : "no");
    reader->Release();

    const double seconds = (double)(end.QuadPart - start.QuadPart) / (double)frequency.QuadPart;
    const bool passed = shown == expected.size() && matched == shown;
    printf("%ux%u: %u of %zu pictures identical to software decode, %.0f per second - %s\n", w, h, matched,
           expected.size(), seconds > 0 ? shown / seconds : 0, passed ? "PASSED" : "FAILED");
    if (shown)
        printf("per picture, ms: file %.2f, decode %.2f, fetch %.2f, check %.2f\n", spent[0] / shown,
               spent[1] / shown, spent[2] / shown, spent[3] / shown);
    MFShutdown();
    return passed ? 0 : 1;
}
