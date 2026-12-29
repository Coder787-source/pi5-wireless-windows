// SPDX-License-Identifier: GPL-2.0
// A Media Foundation video decoder for H.265 that runs on the Pi 5's HEVC hardware, so that
// Windows' own video pipeline can use it. Main and Main 10 (8 and 10 bits, 4:2:0) up to
// 4096x4096, giving NV12, or P010 for 10-bit streams; anything else
// is refused when the types are negotiated, so that another decoder is chosen instead.
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <roapi.h>
#include <hstring.h>
#include <inspectable.h>
#include <activation.h>
#include <windows.media.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../pi5hevc_ioctl.h"
extern "C" {
#include "../user/h265dec.h"
#include "../user/h265.h"
}

// {7C1E5C0A-3B5F-4B7E-9C0D-5A1D2E8F6B41}
DEFINE_GUID(CLSID_Pi5HevcDecoder, 0x7c1e5c0a, 0x3b5f, 0x4b7e, 0x9c, 0x0d, 0x5a, 0x1d, 0x2e, 0x8f, 0x6b, 0x41);
static const wchar_t ClsidText[] = L"{7C1E5C0A-3B5F-4B7E-9C0D-5A1D2E8F6B41}";
static const wchar_t FriendlyName[] = L"Pi 5 HEVC hardware decoder";

static HMODULE Module;
static long Objects;

template <class T> static void Release(T *&p)
{
    if (p) p->Release();
    p = nullptr;
}

/* With PI5HEVC_TIMING set in the environment, the cost of each step is printed at the end. */
static LONGLONG Now()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static HANDLE OpenDevice()
{
    HANDLE h = CreateFileW(L"\\\\.\\Pi5Hevc", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) /* app containers may only read; the requests need no more */
        h = CreateFileW(L"\\\\.\\Pi5Hevc", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    return h;
}

struct Frame {
    IMFSample *sample;
    UINT32 width, height, depth;
    Frame *next;
};

class Decoder final : public IMFTransform, public ABI::Windows::Media::IMediaExtension {
public:
    Decoder()
    {
        InitializeCriticalSection(&lock);
        InterlockedIncrement(&Objects);
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFTransform)) {
            *out = static_cast<IMFTransform *>(this);
            AddRef();
            return S_OK;
        }
        if (iid == __uuidof(IInspectable) || iid == __uuidof(ABI::Windows::Media::IMediaExtension)) {
            *out = static_cast<ABI::Windows::Media::IMediaExtension *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&references); }
    STDMETHODIMP_(ULONG) Release() override
    {
        const long n = InterlockedDecrement(&references);
        if (!n) delete this;
        return (ULONG)n;
    }

    // Store apps such as Media Player create the decoder as a Windows Runtime class from a package.
    STDMETHODIMP GetIids(ULONG *count, IID **iids) override
    {
        if (!count || !iids) return E_POINTER;
        *count = 0;
        *iids = nullptr;
        return S_OK;
    }
    STDMETHODIMP GetRuntimeClassName(HSTRING *name) override { return WindowsCreateString(L"Pi5HevcDecMft", 13, name); }
    STDMETHODIMP GetTrustLevel(TrustLevel *level) override
    {
        if (!level) return E_POINTER;
        *level = BaseTrust;
        return S_OK;
    }
    STDMETHODIMP SetProperties(ABI::Windows::Foundation::Collections::IPropertySet *) override { return S_OK; }

    // IMFTransform: one input, one output.
    STDMETHODIMP GetStreamLimits(DWORD *inMin, DWORD *inMax, DWORD *outMin, DWORD *outMax) override
    {
        if (!inMin || !inMax || !outMin || !outMax) return E_POINTER;
        *inMin = *inMax = *outMin = *outMax = 1;
        return S_OK;
    }
    STDMETHODIMP GetStreamCount(DWORD *in, DWORD *out) override
    {
        if (!in || !out) return E_POINTER;
        *in = *out = 1;
        return S_OK;
    }
    STDMETHODIMP GetStreamIDs(DWORD, DWORD *, DWORD, DWORD *) override { return E_NOTIMPL; }
    STDMETHODIMP GetInputStreamInfo(DWORD id, MFT_INPUT_STREAM_INFO *info) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!info) return E_POINTER;
        memset(info, 0, sizeof(*info));
        info->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES;
        return S_OK;
    }
    STDMETHODIMP GetOutputStreamInfo(DWORD id, MFT_OUTPUT_STREAM_INFO *info) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!info) return E_POINTER;
        memset(info, 0, sizeof(*info));
        info->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                        MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
        info->cbSize = PictureBytes();
        return S_OK;
    }
    STDMETHODIMP GetAttributes(IMFAttributes **) override { return E_NOTIMPL; }
    STDMETHODIMP GetInputStreamAttributes(DWORD, IMFAttributes **) override { return E_NOTIMPL; }
    STDMETHODIMP GetOutputStreamAttributes(DWORD, IMFAttributes **) override { return E_NOTIMPL; }
    STDMETHODIMP DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP AddInputStreams(DWORD, DWORD *) override { return E_NOTIMPL; }

    STDMETHODIMP GetInputAvailableType(DWORD id, DWORD index, IMFMediaType **out) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!out) return E_POINTER;
        if (index > 1) return MF_E_NO_MORE_TYPES;
        IMFMediaType *type = nullptr;
        HRESULT hr = MFCreateMediaType(&type);
        if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, index ? MFVideoFormat_HEVC_ES : MFVideoFormat_HEVC);
        if (FAILED(hr)) ::Release(type);
        *out = type;
        return hr;
    }

    STDMETHODIMP SetInputType(DWORD id, IMFMediaType *type, DWORD flags) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        Lock hold(lock);
        if (!type) {
            if (!(flags & MFT_SET_TYPE_TEST_ONLY)) Reset();
            return S_OK;
        }
        GUID major = {}, subtype = {};
        UINT32 w = 0, h = 0;
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major)) || major != MFMediaType_Video ||
            FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
            (subtype != MFVideoFormat_HEVC && subtype != MFVideoFormat_HEVC_ES))
            return MF_E_INVALIDMEDIATYPE;
        if (FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h)) || !w || !h || w > PI5HEVC_MAX_WIDTH || h > PI5HEVC_MAX_HEIGHT ||
            (w & 1) || (h & 1))
            return MF_E_INVALIDMEDIATYPE;
        UINT8 *header = nullptr;
        UINT32 headerBytes = 0;
        type->GetAllocatedBlob(MF_MT_MPEG_SEQUENCE_HEADER, &header, &headerBytes);
        UINT32 depth = MFGetAttributeUINT32(type, MF_MT_VIDEO_PROFILE, 0) == 2 ? 10 : 8; /* Main 10 */
        HRESULT hr = Supported(header, headerBytes, &depth) ? S_OK : MF_E_INVALIDMEDIATYPE;
        if (SUCCEEDED(hr)) {
            const HANDLE probe = OpenDevice(); /* no driver, no decoder */
            if (probe == INVALID_HANDLE_VALUE) hr = MF_E_INVALIDMEDIATYPE;
            else CloseHandle(probe);
        }
        if (SUCCEEDED(hr) && !(flags & MFT_SET_TYPE_TEST_ONLY)) {
            Reset();
            width = w;
            height = h;
            streamDepth = depth;
            outputDepth = 8;
            hr = MFCreateMediaType(&inputType);
            if (SUCCEEDED(hr)) hr = type->CopyAllItems(inputType);
            if (SUCCEEDED(hr)) {
                sequence = header;
                sequenceBytes = headerBytes;
                header = nullptr;
            }
        }
        CoTaskMemFree(header);
        return hr;
    }

    STDMETHODIMP GetOutputAvailableType(DWORD id, DWORD index, IMFMediaType **out) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!out) return E_POINTER;
        Lock hold(lock);
        if (!inputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        /* 10-bit streams are best given as they are; NV12 is for whoever cannot take that. */
        if (index >= (streamDepth > 8 ? 2u : 1u)) return MF_E_NO_MORE_TYPES;
        return MakeOutputType(streamDepth > 8 && !index ? 10 : 8, out);
    }

    STDMETHODIMP SetOutputType(DWORD id, IMFMediaType *type, DWORD flags) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        Lock hold(lock);
        if (!type) {
            if (!(flags & MFT_SET_TYPE_TEST_ONLY)) DropOutput();
            return S_OK;
        }
        if (!inputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        GUID major = {}, subtype = {};
        UINT32 w = 0, h = 0;
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major)) || major != MFMediaType_Video ||
            FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
            (subtype != MFVideoFormat_NV12 && !(subtype == MFVideoFormat_P010 && streamDepth > 8)) ||
            FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h)) || w != width || h != height)
            return MF_E_INVALIDMEDIATYPE;
        if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;
        DropOutput();
        outputDepth = subtype == MFVideoFormat_P010 ? 10 : 8;
        const HRESULT hr = MakeOutputType(outputDepth, &outputType);
        if (SUCCEEDED(hr)) Recycle();
        return hr;
    }

    STDMETHODIMP GetInputCurrentType(DWORD id, IMFMediaType **out) override { return Current(id, inputType, out); }
    STDMETHODIMP GetOutputCurrentType(DWORD id, IMFMediaType **out) override { return Current(id, outputType, out); }

    STDMETHODIMP GetInputStatus(DWORD id, DWORD *flags) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!flags) return E_POINTER;
        Lock hold(lock);
        *flags = first ? 0 : MFT_INPUT_STATUS_ACCEPT_DATA;
        return S_OK;
    }
    STDMETHODIMP GetOutputStatus(DWORD *flags) override
    {
        if (!flags) return E_POINTER;
        Lock hold(lock);
        *flags = first ? MFT_OUTPUT_STATUS_SAMPLE_READY : 0;
        return S_OK;
    }
    STDMETHODIMP SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    STDMETHODIMP ProcessEvent(DWORD, IMFMediaEvent *) override { return E_NOTIMPL; }

    STDMETHODIMP ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR) override
    {
        Lock hold(lock);
        switch (message) {
        case MFT_MESSAGE_COMMAND_FLUSH:
            DropFrames();
            if (decoder) h265dec_flush(decoder);
            fed = false;
            break;
        case MFT_MESSAGE_COMMAND_DRAIN:
            if (decoder && h265dec_drain(decoder)) return E_FAIL;
            break;
        default:
            break;
        }
        return S_OK;
    }

    STDMETHODIMP ProcessInput(DWORD id, IMFSample *sample, DWORD flags) override
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!sample) return E_POINTER;
        if (flags) return E_INVALIDARG;
        Lock hold(lock);
        if (!inputType || !outputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        if (first) return MF_E_NOTACCEPTING;
        HRESULT hr = Start();
        if (FAILED(hr)) return hr;

        LONGLONG time = 0, length = 0;
        sample->GetSampleTime(&time);
        if (SUCCEEDED(sample->GetSampleDuration(&length)) && length > 0) duration = length;
        IMFMediaBuffer *buffer = nullptr;
        hr = sample->ConvertToContiguousBuffer(&buffer);
        if (FAILED(hr)) return hr;
        BYTE *data = nullptr;
        DWORD bytes = 0;
        hr = buffer->Lock(&data, nullptr, &bytes);
        if (SUCCEEDED(hr)) {
            if (!fed && sequence) h265dec_decode(decoder, sequence, sequenceBytes, time);
            fed = true;
            failure = S_OK;
            /* A damaged picture is skipped, not fatal; losing the hardware is. */
            h265dec_decode(decoder, data, bytes, time);
            hr = failure;
            buffer->Unlock();
        }
        buffer->Release();
        return hr;
    }

    STDMETHODIMP ProcessOutput(DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *output, DWORD *status) override
    {
        if (flags || count != 1 || !output || !status) return E_INVALIDARG;
        Lock hold(lock);
        *status = 0;
        if (first && (first->width != width || first->height != height || first->depth != outputDepth)) {
            /* The stream is not what the container said, or has changed. */
            width = first->width;
            height = first->height;
            outputDepth = first->depth;
            output->dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
            DropOutput();
            return MF_E_TRANSFORM_STREAM_CHANGE;
        }
        if (!outputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        if (!first) return MF_E_TRANSFORM_NEED_MORE_INPUT;
        Frame *frame = first;
        first = frame->next;
        if (!first) last = nullptr;
        output->pSample = frame->sample; /* the reference moves to the caller */
        output->dwStatus = first ? MFT_OUTPUT_DATA_BUFFER_INCOMPLETE : 0;
        output->pEvents = nullptr;
        delete frame;
        return S_OK;
    }

private:
    struct Lock {
        CRITICAL_SECTION &section;
        explicit Lock(CRITICAL_SECTION &s) : section(s) { EnterCriticalSection(&section); }
        ~Lock() { LeaveCriticalSection(&section); }
    };

    ~Decoder()
    {
        Reset();
        DeleteCriticalSection(&lock);
        InterlockedDecrement(&Objects);
    }

    void DropFrames()
    {
        while (first) {
            Frame *frame = first;
            first = frame->next;
            frame->sample->Release();
            delete frame;
        }
        last = nullptr;
    }

    void Reset()
    {
        if (pictures && GetEnvironmentVariableW(L"PI5HEVC_TIMING", nullptr, 0)) {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            const double each = 1000.0 / (double)f.QuadPart / pictures;
            printf("decoder, ms per picture: hardware %.2f, buffer %.2f, copy %.2f; setup %.0f ms once\n",
                   spentDecode * each, spentBuffer * each, spentRead * each,
                   (double)spentSetup * 1000.0 / (double)f.QuadPart);
            spentSetup = spentDecode = spentBuffer = spentRead = 0;
            pictures = 0;
        }
        DropFrames();
        if (decoder) h265dec_free(decoder);
        decoder = nullptr;
        if (device != INVALID_HANDLE_VALUE) CloseHandle(device);
        device = INVALID_HANDLE_VALUE;
        CoTaskMemFree(sequence);
        sequence = nullptr;
        sequenceBytes = 0;
        ::Release(inputType);
        DropOutput();
        fed = false;
    }

    void DropOutput()
    {
        ::Release(allocator); /* samples still out keep their own reference */
        ::Release(outputType);
    }

    void Recycle()
    {
        if (FAILED(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&allocator)))) return;
        if (FAILED(allocator->InitializeSampleAllocatorEx(2, 24, nullptr, outputType))) ::Release(allocator);
    }

    HRESULT Start()
    {
        if (decoder) return S_OK;
        device = OpenDevice();
        if (device == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        const H265DEC_CALLBACKS callbacks = { OnFormat, OnDecode, OnOutput };
        decoder = h265dec_new(&callbacks, this);
        return decoder ? S_OK : E_OUTOFMEMORY;
    }

    /* Refuse what the hardware path cannot do while another decoder can still be chosen. */
    static bool Supported(const UINT8 *data, size_t size, UINT32 *depth)
    {
        if (!data) return true;
        H265_PARAMETERS *parameters = static_cast<H265_PARAMETERS *>(calloc(1, sizeof(H265_PARAMETERS)));
        if (!parameters) return false;
        bool ok = true;
        for (size_t i = 0; i + 3 < size; ++i) {
            if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
            size_t end = i + 3;
            while (end + 3 <= size && !(!data[end] && !data[end + 1] && data[end + 2] == 1)) ++end;
            if (end + 3 > size) end = size;
            const UINT8 *nal = data + i + 3;
            if (((nal[0] >> 1) & 63) != 33) continue;
            if (h265_parse_sps(parameters, nal, end - i - 3)) ok = false;
            else
                for (unsigned int k = 0; k < H265_MAX_SPS; ++k)
                    if (parameters->sps[k].valid) *depth = parameters->sps[k].c.bit_depth_luma_minus8 + 8u;
        }
        free(parameters);
        return ok;
    }

    static int OnFormat(void *context, const H265_FORMAT *f)
    {
        Decoder *d = static_cast<Decoder *>(context);
        PI5HEVC_SESSION_IN session = { f->width, f->height, f->slots, f->bit_depth };
        DWORD returned;
        const LONGLONG from = Now();
        if (!DeviceIoControl(d->device, IOCTL_PI5HEVC_SESSION, &session, sizeof(session), nullptr, 0,
                             &returned, nullptr)) {
            d->failure = HRESULT_FROM_WIN32(GetLastError());
            return -1;
        }
        d->format = *f;
        d->streamDepth = f->bit_depth;
        d->spentSetup += Now() - from;
        return 0;
    }

    static int OnDecode(void *context, const void *job, size_t bytes)
    {
        Decoder *d = static_cast<Decoder *>(context);
        PI5HEVC_DECODE_OUT out = {};
        DWORD returned;
        const LONGLONG from = Now();
        const BOOL sent = DeviceIoControl(d->device, IOCTL_PI5HEVC_DECODE, const_cast<void *>(job), (DWORD)bytes,
                                          &out, sizeof(out), &returned, nullptr);
        d->spentDecode += Now() - from;
        if (!sent) {
            d->failure = HRESULT_FROM_WIN32(GetLastError());
            return -1;
        }
        return out.Ok ? 0 : -1;
    }

    static int OnOutput(void *context, unsigned int slot, long long time)
    {
        Decoder *d = static_cast<Decoder *>(context);
        const UINT32 w = d->format.picture_width, h = d->format.picture_height;
        const UINT32 depth = d->format.bit_depth > 8 && d->outputDepth > 8 ? 10 : 8;
        IMFMediaBuffer *buffer = nullptr;
        IMF2DBuffer *flat = nullptr;
        IMFSample *sample = nullptr;
        BYTE *data = nullptr;
        LONG pitch = 0;
        DWORD bytes = 0, returned = 0;
        int result = -1;

        const LONGLONG from = Now();
        LONGLONG reading = 0;
        HRESULT hr = S_OK;
        if (d->allocator && w == d->width && h == d->height && depth == d->outputDepth &&
            SUCCEEDED(d->allocator->AllocateSample(&sample)))
            hr = sample->GetBufferByIndex(0, &buffer);
        else { /* none free, or a size that is not negotiated yet */
            hr = MFCreate2DMediaBuffer(w, h, depth > 8 ? MFVideoFormat_P010.Data1 : MFVideoFormat_NV12.Data1,
                                       FALSE, &buffer);
            if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
            if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer);
        }
        if (SUCCEEDED(hr)) hr = buffer->QueryInterface(IID_PPV_ARGS(&flat));
        if (SUCCEEDED(hr)) hr = flat->GetContiguousLength(&bytes);
        if (SUCCEEDED(hr)) hr = flat->Lock2D(&data, &pitch);
        if (SUCCEEDED(hr)) {
            PI5HEVC_NV12_IN read = { slot, (unsigned int)pitch, d->format.left, d->format.top, w, h, depth };
            reading = Now();
            const BOOL ok = pitch > 0 &&
                DeviceIoControl(d->device, IOCTL_PI5HEVC_READ_NV12, &read, sizeof(read), data,
                                (DWORD)pitch * (h + h / 2), &returned, nullptr);
            const LONGLONG read_ = Now() - reading;
            d->spentRead += read_;
            d->spentBuffer += reading - from;
            ++d->pictures;
            flat->Unlock2D();
            if (!ok) hr = E_FAIL;
        }
        if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(bytes);
        if (SUCCEEDED(hr)) hr = sample->SetSampleTime(time);
        if (SUCCEEDED(hr) && d->duration) hr = sample->SetSampleDuration(d->duration);
        if (SUCCEEDED(hr)) {
            Frame *frame = new (std::nothrow) Frame{ sample, w, h, depth, nullptr };
            if (frame) {
                if (d->last) d->last->next = frame;
                else d->first = frame;
                d->last = frame;
                sample = nullptr;
                result = 0;
            }
        }
        if (result) d->failure = FAILED(hr) ? hr : E_OUTOFMEMORY;
        ::Release(sample);
        ::Release(flat);
        ::Release(buffer);
        return result;
    }

    UINT32 PictureBytes() const { return width * height * 3 / 2 * (outputDepth > 8 ? 2 : 1); }

    HRESULT MakeOutputType(UINT32 depth, IMFMediaType **out)
    {
        /* How the colours are meant, HDR included, goes through as the container described it. */
        static const GUID *const colour[] = {
            &MF_MT_VIDEO_PRIMARIES, &MF_MT_TRANSFER_FUNCTION, &MF_MT_YUV_MATRIX, &MF_MT_VIDEO_NOMINAL_RANGE,
            &MF_MT_VIDEO_CHROMA_SITING, &MF_MT_VIDEO_LIGHTING, &MF_MT_MAX_LUMINANCE_LEVEL,
            &MF_MT_MAX_FRAME_AVERAGE_LUMINANCE_LEVEL, &MF_MT_MAX_MASTERING_LUMINANCE,
            &MF_MT_MIN_MASTERING_LUMINANCE, &MF_MT_CUSTOM_VIDEO_PRIMARIES, &MF_MT_VIDEO_ROTATION
        };
        IMFMediaType *type = nullptr;
        UINT32 numerator = 0, denominator = 0;
        HRESULT hr = MFCreateMediaType(&type);
        if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, depth > 8 ? MFVideoFormat_P010 : MFVideoFormat_NV12);
        if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_SAMPLE_SIZE, width * height * 3 / 2 * (depth > 8 ? 2 : 1));
        if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_DEFAULT_STRIDE, width * (depth > 8 ? 2 : 1));
        if (SUCCEEDED(hr) && inputType &&
            SUCCEEDED(MFGetAttributeRatio(inputType, MF_MT_FRAME_RATE, &numerator, &denominator)))
            hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, numerator, denominator);
        if (SUCCEEDED(hr) && inputType &&
            SUCCEEDED(MFGetAttributeRatio(inputType, MF_MT_PIXEL_ASPECT_RATIO, &numerator, &denominator)))
            hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, numerator, denominator);
        for (const GUID *key : colour) {
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(hr) && inputType && SUCCEEDED(inputType->GetItem(*key, &value)))
                hr = type->SetItem(*key, value);
            PropVariantClear(&value);
        }
        if (FAILED(hr)) ::Release(type);
        *out = type;
        return hr;
    }

    HRESULT Current(DWORD id, IMFMediaType *source, IMFMediaType **out)
    {
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        if (!out) return E_POINTER;
        Lock hold(lock);
        if (!source) return MF_E_TRANSFORM_TYPE_NOT_SET;
        IMFMediaType *type = nullptr;
        HRESULT hr = MFCreateMediaType(&type);
        if (SUCCEEDED(hr)) hr = source->CopyAllItems(type);
        if (FAILED(hr)) ::Release(type);
        *out = type;
        return hr;
    }

    long references = 1;
    CRITICAL_SECTION lock;
    IMFMediaType *inputType = nullptr, *outputType = nullptr;
    IMFVideoSampleAllocatorEx *allocator = nullptr;
    UINT8 *sequence = nullptr;
    UINT32 sequenceBytes = 0;
    UINT32 width = 0, height = 0;
    UINT32 streamDepth = 8, outputDepth = 8;
    HANDLE device = INVALID_HANDLE_VALUE;
    H265DEC *decoder = nullptr;
    H265_FORMAT format = {};
    Frame *first = nullptr, *last = nullptr;
    LONGLONG duration = 0;
    HRESULT failure = S_OK;
    bool fed = false;
    LONGLONG spentDecode = 0, spentBuffer = 0, spentRead = 0, spentSetup = 0;
    unsigned int pictures = 0;
};

class Factory final : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IClassFactory)) {
            *out = static_cast<IClassFactory *>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown *outer, REFIID iid, void **out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        Decoder *decoder = new (std::nothrow) Decoder();
        if (!decoder) return E_OUTOFMEMORY;
        const HRESULT hr = decoder->QueryInterface(iid, out);
        decoder->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lockIt) override
    {
        if (lockIt) InterlockedIncrement(&Objects);
        else InterlockedDecrement(&Objects);
        return S_OK;
    }
};

static Factory TheFactory;

class ActivationFactory final : public IActivationFactory {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IInspectable) || iid == __uuidof(IActivationFactory)) {
            *out = static_cast<IActivationFactory *>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetIids(ULONG *count, IID **iids) override
    {
        if (!count || !iids) return E_POINTER;
        *count = 0;
        *iids = nullptr;
        return S_OK;
    }
    STDMETHODIMP GetRuntimeClassName(HSTRING *name) override { return WindowsCreateString(L"Pi5HevcDecMft", 13, name); }
    STDMETHODIMP GetTrustLevel(TrustLevel *level) override
    {
        if (!level) return E_POINTER;
        *level = BaseTrust;
        return S_OK;
    }
    STDMETHODIMP ActivateInstance(IInspectable **instance) override
    {
        if (!instance) return E_POINTER;
        *instance = nullptr;
        Decoder *decoder = new (std::nothrow) Decoder();
        if (!decoder) return E_OUTOFMEMORY;
        *instance = static_cast<ABI::Windows::Media::IMediaExtension *>(decoder); /* the caller owns the first reference */
        return S_OK;
    }
};

static ActivationFactory TheActivation;

STDAPI DllGetActivationFactory(HSTRING classId, IActivationFactory **factory)
{
    if (!classId || !factory) return E_INVALIDARG;
    *factory = nullptr;
    UINT32 length = 0;
    const wchar_t *text = WindowsGetStringRawBuffer(classId, &length);
    if (length != 13 || !text || wcsncmp(text, L"Pi5HevcDecMft", 13)) return CLASS_E_CLASSNOTAVAILABLE;
    *factory = &TheActivation;
    return S_OK;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (clsid != CLSID_Pi5HevcDecoder) return CLASS_E_CLASSNOTAVAILABLE;
    return TheFactory.QueryInterface(iid, out);
}

STDAPI DllCanUnloadNow()
{
    return Objects ? S_FALSE : S_OK;
}

static LONG SetString(HKEY root, const wchar_t *path, const wchar_t *name, const wchar_t *value)
{
    return RegSetKeyValueW(root, path, name, REG_SZ, value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
}

STDAPI DllRegisterServer()
{
    wchar_t module[MAX_PATH], key[128];
    if (!GetModuleFileNameW(Module, module, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());
    swprintf_s(key, L"SOFTWARE\\Classes\\CLSID\\%s", ClsidText);
    LONG error = SetString(HKEY_LOCAL_MACHINE, key, nullptr, FriendlyName);
    swprintf_s(key, L"SOFTWARE\\Classes\\CLSID\\%s\\InprocServer32", ClsidText);
    if (!error) error = SetString(HKEY_LOCAL_MACHINE, key, nullptr, module);
    if (!error) error = SetString(HKEY_LOCAL_MACHINE, key, L"ThreadingModel", L"Both");
    if (error) return HRESULT_FROM_WIN32(error);
    MFT_REGISTER_TYPE_INFO input[2] = { { MFMediaType_Video, MFVideoFormat_HEVC },
                                        { MFMediaType_Video, MFVideoFormat_HEVC_ES } };
    MFT_REGISTER_TYPE_INFO output[2] = { { MFMediaType_Video, MFVideoFormat_NV12 },
                                         { MFMediaType_Video, MFVideoFormat_P010 } };
    return MFTRegister(CLSID_Pi5HevcDecoder, MFT_CATEGORY_VIDEO_DECODER, const_cast<LPWSTR>(FriendlyName),
                       MFT_ENUM_FLAG_SYNCMFT, 2, input, 2, output, nullptr);
}

STDAPI DllUnregisterServer()
{
    wchar_t key[128];
    MFTUnregister(CLSID_Pi5HevcDecoder);
    swprintf_s(key, L"SOFTWARE\\Classes\\CLSID\\%s", ClsidText);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        Module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
