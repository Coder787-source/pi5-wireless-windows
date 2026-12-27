// PortCls WaveRT render driver for the Pi 5's HDMI output: 48 kHz, 16-bit stereo.
#include <ntddk.h>
#include <initguid.h>
#define PC_IMPLEMENTATION
#include <portcls.h>
#include "hw.h"

#define TAG 'duA5'
#define FRAME_BYTES 4u

inline void *__cdecl operator new(size_t, void *p) noexcept { return p; }
void __cdecl operator delete(void *, size_t) noexcept {}

template <class T> static T *Make()
{
    void *p = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(T), TAG);
    return p ? new (p) T() : NULL;
}

#define UNKNOWN_IMPL(Class)                                                     \
    LONG refs;                                                                  \
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&refs); }       \
    STDMETHODIMP_(ULONG) Release()                                              \
    {                                                                           \
        ULONG left = InterlockedDecrement(&refs);                               \
        if (!left) { Cleanup(); ExFreePoolWithTag(this, TAG); }                 \
        return left;                                                            \
    }

// ---- descriptors -------------------------------------------------------------

static KSDATARANGE_AUDIO PcmRange = {
    { sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
      STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) },
    2, 16, 16, 48000, 48000
};
static KSDATARANGE AnalogRange = {
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};
static PKSDATARANGE PcmRanges[] = { (PKSDATARANGE)&PcmRange };
static PKSDATARANGE AnalogRanges[] = { &AnalogRange };

static PCPIN_DESCRIPTOR WavePins[] = {
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 1, PcmRanges, KSPIN_DATAFLOW_IN,
                       KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, AnalogRanges, KSPIN_DATAFLOW_OUT,
                       KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
};
static PCPIN_DESCRIPTOR TopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, AnalogRanges, KSPIN_DATAFLOW_IN,
                       KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, AnalogRanges, KSPIN_DATAFLOW_OUT,
                       KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL, 0 } },
};
static PCCONNECTION_DESCRIPTOR Through[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };

static PCFILTER_DESCRIPTOR WaveFilter = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(WavePins), WavePins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL, ARRAYSIZE(Through), Through, 0, NULL
};
static PCFILTER_DESCRIPTOR TopoFilter = {
    0, NULL, sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(TopoPins), TopoPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL, ARRAYSIZE(Through), Through, 0, NULL
};

// ---- topology miniport -------------------------------------------------------

class Topology : public IMiniportTopology {
public:
    UNKNOWN_IMPL(Topology)
    void Cleanup() {}

    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) ||
            IsEqualGUIDAligned(iid, IID_IMiniportTopology)) {
            *out = static_cast<IMiniportTopology *>(this);
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *out) { *out = &TopoFilter; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG)
    {
        return STATUS_NOT_IMPLEMENTED;
    }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) { return STATUS_SUCCESS; }
};

// ---- stream ------------------------------------------------------------------

class Wave;

class Stream : public IMiniportWaveRTStreamNotification {
public:
    LONG refs;
    Wave *wave;
    HdmiHw *hw;
    PPORTWAVERTSTREAM port;
    PEX_TIMER timer;
    KSPIN_LOCK lock;
    PMDL mdl;
    PUCHAR buffer;
    ULONG size, offset, writeFrame, periods, underruns;
    ULONG64 copied;
    PKEVENT events[4];
    KSSTATE state;

    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release();
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStream) ||
            IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStreamNotification)) {
            *out = static_cast<IMiniportWaveRTStreamNotification *>(this);
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    // Copy from the Windows cyclic buffer into the DMA ring, staying LEAD_FRAMES ahead.
    void Fill(bool initial)
    {
        KIRQL irql;
        KeAcquireSpinLock(&lock, &irql);
        ULONG dmaFrame = initial ? 0 : hw->DmaFrame();
        ULONG ahead = (writeFrame + RING_FRAMES - dmaFrame) % RING_FRAMES;
        if (ahead > RING_FRAMES / 2) { underruns++; writeFrame = dmaFrame; ahead = 0; }
        if (buffer && size && ahead < LEAD_FRAMES) {
            ULONG need = LEAD_FRAMES - ahead;
            ULONG period = periods ? size / periods : size;
            bool crossed = false;
            for (ULONG i = 0; i < need; i++) {
                SHORT *s = (SHORT *)(buffer + offset);
                hw->Put(writeFrame, s[0], s[1]);
                writeFrame = (writeFrame + 1) % RING_FRAMES;
                offset += FRAME_BYTES;
                if (offset >= size) offset = 0;
                if (offset % period == 0) crossed = true;
            }
            copied += need;
            if (crossed)
                for (ULONG i = 0; i < ARRAYSIZE(events); i++)
                    if (events[i]) KeSetEvent(events[i], 0, FALSE);
        }
        KeReleaseSpinLock(&lock, irql);
    }

    static void Tick(PEX_TIMER, PVOID context) { ((Stream *)context)->Fill(false); }

    void Halt()
    {
        if (state != KSSTATE_RUN) return;
        ExCancelTimer(timer, NULL);
        KeFlushQueuedDpcs();
        hw->Stop();
        hw->Silence();
        RegSet(L"FramesPlayed", (ULONG)copied);
        RegSet(L"Underruns", underruns);
    }

    STDMETHODIMP_(NTSTATUS) SetFormat(PKSDATAFORMAT) { return STATUS_NOT_SUPPORTED; }

    STDMETHODIMP_(NTSTATUS) SetState(KSSTATE next)
    {
        if (next == KSSTATE_RUN && state != KSSTATE_RUN) {
            static LONG proven;
            bool guard = !proven;
            if (guard) RegSet(L"Trip", 1, true);        // left set if the first playback kills the system
            writeFrame = 0;
            hw->Silence();
            Fill(true);
            hw->Start();
            state = KSSTATE_RUN;
            ExSetTimer(timer, -20000, 20000, NULL);     // every 2 ms
            if (guard) {
                LARGE_INTEGER wait;
                wait.QuadPart = -3000000;               // 300 ms of playback proves it is safe
                KeDelayExecutionThread(KernelMode, FALSE, &wait);
                RegSet(L"Trip", 0, true);
                proven = 1;
            }
            return STATUS_SUCCESS;
        }
        if (next != KSSTATE_RUN) Halt();
        state = next;
        if (next == KSSTATE_STOP) { offset = 0; copied = 0; }
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(PKSAUDIO_POSITION position)
    {
        position->PlayOffset = offset;
        position->WriteOffset = offset;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) Allocate(ULONG notifications, ULONG requested, PMDL *outMdl, ULONG *actual,
                                     ULONG *first, MEMORY_CACHING_TYPE *cache)
    {
        if (mdl) return STATUS_DEVICE_BUSY;
        ULONG unit = FRAME_BYTES * (notifications ? notifications : 1);
        ULONG bytes = requested - requested % unit;
        if (bytes < LEAD_FRAMES * FRAME_BYTES * 2) bytes = (LEAD_FRAMES * FRAME_BYTES * 2 + unit - 1) / unit * unit;
        PHYSICAL_ADDRESS highest;
        highest.QuadPart = MAXLONGLONG;
        PMDL m = port->AllocatePagesForMdl(highest, bytes);
        if (!m) return STATUS_INSUFFICIENT_RESOURCES;
        PUCHAR p = (PUCHAR)port->MapAllocatedPages(m, MmCached);
        if (!p) { port->FreePagesFromMdl(m); return STATUS_INSUFFICIENT_RESOURCES; }
        RtlZeroMemory(p, bytes);
        mdl = m;
        buffer = p;
        size = bytes;
        offset = 0;
        periods = notifications;
        *outMdl = m;
        *actual = bytes;
        *first = 0;
        *cache = MmCached;
        return STATUS_SUCCESS;
    }

    void Free()
    {
        if (!mdl) return;
        Halt();
        state = KSSTATE_STOP;
        port->UnmapAllocatedPages(buffer, mdl);
        port->FreePagesFromMdl(mdl);
        mdl = NULL;
        buffer = NULL;
        size = 0;
    }

    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(ULONG requested, PMDL *m, ULONG *actual, ULONG *first,
                                                MEMORY_CACHING_TYPE *cache)
    {
        return Allocate(0, requested, m, actual, first, cache);
    }
    STDMETHODIMP_(void) FreeAudioBuffer(PMDL, ULONG) { Free(); }
    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(ULONG count, ULONG requested, PMDL *m, ULONG *actual,
                                                           ULONG *first, MEMORY_CACHING_TYPE *cache)
    {
        return Allocate(count, requested, m, actual, first, cache);
    }
    STDMETHODIMP_(void) FreeBufferWithNotification(PMDL, ULONG) { Free(); }

    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(PKEVENT event)
    {
        for (ULONG i = 0; i < ARRAYSIZE(events); i++)
            if (!events[i]) { events[i] = event; return STATUS_SUCCESS; }
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(PKEVENT event)
    {
        KIRQL irql;
        NTSTATUS status = STATUS_NOT_FOUND;
        KeAcquireSpinLock(&lock, &irql);
        for (ULONG i = 0; i < ARRAYSIZE(events); i++)
            if (events[i] == event) { events[i] = NULL; status = STATUS_SUCCESS; }
        KeReleaseSpinLock(&lock, irql);
        return status;
    }

    STDMETHODIMP_(void) GetHWLatency(KSRTAUDIO_HWLATENCY *latency)
    {
        latency->FifoSize = LEAD_FRAMES * FRAME_BYTES;
        latency->ChipsetDelay = 0;
        latency->CodecDelay = 0;
    }
    STDMETHODIMP_(NTSTATUS) GetPositionRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) GetClockRegister(KSRTAUDIO_HWREGISTER *) { return STATUS_NOT_IMPLEMENTED; }
};

// ---- wave miniport -----------------------------------------------------------

class Wave : public IMiniportWaveRT {
public:
    UNKNOWN_IMPL(Wave)
    HdmiHw hw;
    LONG busy;

    void Cleanup() { hw.Close(); }

    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown) || IsEqualGUIDAligned(iid, IID_IMiniport) ||
            IsEqualGUIDAligned(iid, IID_IMiniportWaveRT)) {
            *out = static_cast<IMiniportWaveRT *>(this);
            AddRef();
            return STATUS_SUCCESS;
        }
        *out = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR *out) { *out = &WaveFilter; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG)
    {
        return STATUS_NOT_IMPLEMENTED;                  // PortCls' default handles plain PCM
    }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) { return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(PDEVICE_DESCRIPTION description)
    {
        RtlZeroMemory(description, sizeof(*description));
        description->Version = DEVICE_DESCRIPTION_VERSION;
        description->Master = TRUE;
        description->Dma32BitAddresses = TRUE;
        description->InterfaceType = Internal;
        description->MaximumLength = 0x100000;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) NewStream(PMINIPORTWAVERTSTREAM *out, PPORTWAVERTSTREAM portStream, ULONG pin,
                                      BOOLEAN capture, PKSDATAFORMAT format)
    {
        if (pin != 0 || capture) return STATUS_INVALID_PARAMETER;
        if (format->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX)) return STATUS_INVALID_PARAMETER;
        WAVEFORMATEX *wf = &((KSDATAFORMAT_WAVEFORMATEX *)format)->WaveFormatEx;
        if (wf->nChannels != 2 || wf->nSamplesPerSec != 48000 || wf->wBitsPerSample != 16)
            return STATUS_NO_MATCH;
        if (InterlockedCompareExchange(&busy, 1, 0)) return STATUS_INSUFFICIENT_RESOURCES;

        Stream *s = Make<Stream>();
        if (!s) { busy = 0; return STATUS_INSUFFICIENT_RESOURCES; }
        s->refs = 1;
        s->wave = this;
        s->hw = &hw;
        s->port = portStream;
        s->state = KSSTATE_STOP;
        KeInitializeSpinLock(&s->lock);
        s->timer = ExAllocateTimer(Stream::Tick, s, EX_TIMER_HIGH_RESOLUTION);
        if (!s->timer) { ExFreePoolWithTag(s, TAG); busy = 0; return STATUS_INSUFFICIENT_RESOURCES; }
        portStream->AddRef();
        AddRef();
        *out = s;
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP_(ULONG) Stream::Release()
{
    ULONG left = InterlockedDecrement(&refs);
    if (!left) {
        Free();
        ExDeleteTimer(timer, TRUE, TRUE, NULL);
        port->Release();
        wave->busy = 0;
        wave->Release();
        ExFreePoolWithTag(this, TAG);
    }
    return left;
}

// ---- adapter -----------------------------------------------------------------

static NTSTATUS Install(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources, PCWSTR name,
                        REFCLSID portClass, PUNKNOWN miniport, PPORT *out)
{
    PPORT port;
    NTSTATUS status = PcNewPort(&port, portClass);
    if (!NT_SUCCESS(status)) return status;
    status = port->Init(device, irp, miniport, NULL, resources);
    if (NT_SUCCESS(status)) status = PcRegisterSubdevice(device, (PWSTR)name, port);
    if (NT_SUCCESS(status)) *out = port;
    else port->Release();
    return status;
}

static NTSTATUS Bring(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources)
{
    Wave *wave = Make<Wave>();
    Topology *topology = Make<Topology>();
    PPORT wavePort = NULL, topoPort = NULL;
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    if (wave) wave->refs = 1;
    if (topology) topology->refs = 1;
    if (wave && topology) status = wave->hw.Open();
    if (NT_SUCCESS(status))
        status = Install(device, irp, resources, L"Topology", CLSID_PortTopology,
                         (PUNKNOWN)static_cast<IMiniportTopology *>(topology), &topoPort);
    if (NT_SUCCESS(status))
        status = Install(device, irp, resources, L"Wave", CLSID_PortWaveRT,
                         (PUNKNOWN)static_cast<IMiniportWaveRT *>(wave), &wavePort);
    if (NT_SUCCESS(status)) status = PcRegisterPhysicalConnection(device, wavePort, 1, topoPort, 0);
    if (wavePort) wavePort->Release();
    if (topoPort) topoPort->Release();
    if (wave) wave->Release();
    if (topology) topology->Release();
    return status;
}

static NTSTATUS StartDevice(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources)
{
    if (RegGet(L"Trip", 0)) return STATUS_DEVICE_HARDWARE_ERROR;    // an earlier attempt took the system down
    RegSet(L"Trip", 1, true);
    NTSTATUS status = Bring(device, irp, resources);
    RegSet(L"StartStatus", (ULONG)status);
    RegSet(L"Trip", 0, true);
    return status;
}

static NTSTATUS AddDevice(PDRIVER_OBJECT driver, PDEVICE_OBJECT pdo)
{
    return PcAddAdapterDevice(driver, pdo, StartDevice, 2, 0);
}

extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    return PcInitializeAdapterDriver(driver, path, AddDevice);
}
