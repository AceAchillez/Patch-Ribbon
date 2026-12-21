// Patch Ribbon Windows 11 Virtual Audio Cable — WaveRT Miniport & Loopback Packet Stream
// Supports 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz, 2ch Stereo & 8ch Multichannel,
// 32-bit IEEE Float, 16-bit PCM, 24-bit packed PCM, 24-in-32 PCM, and 32-bit PCM.

#include "Driver.hpp"

namespace {

using patch_ribbon::cable::DefaultLoopbackRing;
using patch_ribbon::cable::SampleFormat;

// ============================================================================
// WaveRT Pin Data Ranges (Host Streaming Pin + Physical Bridge Pin)
// ============================================================================

static KSDATARANGE_AUDIO g_WavePinDataRangesStream[] = {
    // 1. 32-bit IEEE Float, 2ch Stereo, 44.1 kHz .. 192 kHz
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        2,
        32,
        32,
        PR_MIN_SAMPLE_RATE,
        PR_MAX_SAMPLE_RATE
    },
    // 2. 32-bit IEEE Float, 8ch Multichannel, 44.1 kHz .. 192 kHz
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        PR_MAX_CHANNELS,
        32,
        32,
        PR_MIN_SAMPLE_RATE,
        PR_MAX_SAMPLE_RATE
    },
    // 3. 16/24/32-bit PCM (including 24-in-32 container), 2ch Stereo, 44.1 kHz .. 192 kHz
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        2,
        16,
        32,
        PR_MIN_SAMPLE_RATE,
        PR_MAX_SAMPLE_RATE
    },
    // 4. 16/24/32-bit PCM (including 24-in-32 container), 8ch Multichannel, 44.1 kHz .. 192 kHz
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        PR_MAX_CHANNELS,
        16,
        32,
        PR_MIN_SAMPLE_RATE,
        PR_MAX_SAMPLE_RATE
    }
};

static PKSDATARANGE g_WavePinDataRangePointersStream[] = {
    PKSDATARANGE(&g_WavePinDataRangesStream[0]),
    PKSDATARANGE(&g_WavePinDataRangesStream[1]),
    PKSDATARANGE(&g_WavePinDataRangesStream[2]),
    PKSDATARANGE(&g_WavePinDataRangesStream[3])
};

static KSDATARANGE g_WavePinDataRangesBridge[] = {
    {
        sizeof(KSDATARANGE),
        0,
        0,
        0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
    }
};

static PKSDATARANGE g_WavePinDataRangePointersBridge[] = {
    &g_WavePinDataRangesBridge[0]
};

// Render filter pins: Pin 0 = Host Sink (Render In), Pin 1 = Bridge Source -> Topology
static PCPIN_DESCRIPTOR g_WaveRenderPins[] = {
    {
        1, 1, 0,
        nullptr,
        {
            0, nullptr, 0, nullptr,
            SIZEOF_ARRAY(g_WavePinDataRangePointersStream),
            g_WavePinDataRangePointersStream,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            nullptr,
            0
        }
    },
    {
        0, 0, 0,
        nullptr,
        {
            0, nullptr, 0, nullptr,
            SIZEOF_ARRAY(g_WavePinDataRangePointersBridge),
            g_WavePinDataRangePointersBridge,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            nullptr,
            0
        }
    }
};

// Capture filter pins: Pin 0 = Host Source (Capture Out), Pin 1 = Bridge Sink <- Topology
static PCPIN_DESCRIPTOR g_WaveCapturePins[] = {
    {
        1, 1, 0,
        nullptr,
        {
            0, nullptr, 0, nullptr,
            SIZEOF_ARRAY(g_WavePinDataRangePointersStream),
            g_WavePinDataRangePointersStream,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            nullptr,
            0
        }
    },
    {
        0, 0, 0,
        nullptr,
        {
            0, nullptr, 0, nullptr,
            SIZEOF_ARRAY(g_WavePinDataRangePointersBridge),
            g_WavePinDataRangePointersBridge,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            nullptr,
            0
        }
    }
};

static PCNODE_DESCRIPTOR g_WaveRenderNodes[] = {
    { 0, nullptr, &KSNODETYPE_DAC, nullptr }
};

static PCNODE_DESCRIPTOR g_WaveCaptureNodes[] = {
    { 0, nullptr, &KSNODETYPE_ADC, nullptr }
};

static PCCONNECTION_DESCRIPTOR g_WaveRenderConnections[] = {
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, PCFILTER_NODE, 1 }
};

static PCCONNECTION_DESCRIPTOR g_WaveCaptureConnections[] = {
    { PCFILTER_NODE, 1, 0, 1 },
    { 0, 0, PCFILTER_NODE, 0 }
};

static GUID g_WaveRenderCategories[] = {
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_RENDER),
    STATICGUIDOF(KSCATEGORY_REALTIME)
};

static GUID g_WaveCaptureCategories[] = {
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_CAPTURE),
    STATICGUIDOF(KSCATEGORY_REALTIME)
};

static PCFILTER_DESCRIPTOR g_WaveRenderFilterDescriptor = {
    0,
    nullptr,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_WaveRenderPins),
    g_WaveRenderPins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(g_WaveRenderNodes),
    g_WaveRenderNodes,
    SIZEOF_ARRAY(g_WaveRenderConnections),
    g_WaveRenderConnections,
    SIZEOF_ARRAY(g_WaveRenderCategories),
    g_WaveRenderCategories
};

static PCFILTER_DESCRIPTOR g_WaveCaptureFilterDescriptor = {
    0,
    nullptr,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_WaveCapturePins),
    g_WaveCapturePins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(g_WaveCaptureNodes),
    g_WaveCaptureNodes,
    SIZEOF_ARRAY(g_WaveCaptureConnections),
    g_WaveCaptureConnections,
    SIZEOF_ARRAY(g_WaveCaptureCategories),
    g_WaveCaptureCategories
};

// ============================================================================
// Audio Format Parsing & Validation
// ============================================================================

struct ParsedWaveFormat {
    ULONG        sampleRate;
    ULONG        channels;
    ULONG        blockAlign;
    ULONG        bitsPerSample;
    ULONG        validBitsPerSample;
    SampleFormat sampleFormat;
};

NTSTATUS ParseAndValidateWaveFormat(
    _In_  PKSDATAFORMAT     DataFormat,
    _Out_ ParsedWaveFormat* Out) {
    if (DataFormat == nullptr || Out == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DataFormat->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(DataFormat->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(DataFormat->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
        return STATUS_INVALID_PARAMETER;
    }

    const WAVEFORMATEX* wfx = &(reinterpret_cast<const KSDATAFORMAT_WAVEFORMATEX*>(DataFormat)->WaveFormatEx);
    if (!PrIsSupportedSampleRate(wfx->nSamplesPerSec) ||
        !PrIsSupportedChannelCount(wfx->nChannels)) {
        return STATUS_NO_MATCH;
    }

    BOOLEAN isFloat = FALSE;
    ULONG validBits = wfx->wBitsPerSample;

    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = TRUE;
    } else if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
        isFloat = FALSE;
    } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
               DataFormat->FormatSize >= sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEXTENSIBLE) &&
               wfx->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
        const WAVEFORMATEXTENSIBLE* wfxe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        if (IsEqualGUIDAligned(wfxe->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            isFloat = TRUE;
        } else if (IsEqualGUIDAligned(wfxe->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            isFloat = FALSE;
        } else {
            return STATUS_NO_MATCH;
        }
        if (wfxe->Samples.wValidBitsPerSample != 0) {
            validBits = wfxe->Samples.wValidBitsPerSample;
        }
    } else {
        return STATUS_NO_MATCH;
    }

    SampleFormat fmt = SampleFormat::Float32;
    if (isFloat) {
        if (wfx->wBitsPerSample != 32 || validBits != 32) {
            return STATUS_NO_MATCH;
        }
        fmt = SampleFormat::Float32;
    } else {
        if (wfx->wBitsPerSample == 16 && validBits == 16) {
            fmt = SampleFormat::Pcm16;
        } else if (wfx->wBitsPerSample == 24 && validBits == 24) {
            fmt = SampleFormat::Pcm24;
        } else if (wfx->wBitsPerSample == 32 && validBits == 24) {
            fmt = SampleFormat::Pcm24In32;
        } else if (wfx->wBitsPerSample == 32 && validBits == 32) {
            fmt = SampleFormat::Pcm32;
        } else {
            return STATUS_NO_MATCH;
        }
    }

    const ULONG expectedBlockAlign = wfx->nChannels * (wfx->wBitsPerSample / 8);
    if (wfx->nBlockAlign != expectedBlockAlign || expectedBlockAlign == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    Out->sampleRate         = wfx->nSamplesPerSec;
    Out->channels           = wfx->nChannels;
    Out->blockAlign         = wfx->nBlockAlign;
    Out->bitsPerSample      = wfx->wBitsPerSample;
    Out->validBitsPerSample = validBits;
    Out->sampleFormat       = fmt;
    return STATUS_SUCCESS;
}

class CWaveMiniport;

// ============================================================================
// CWaveMiniportStream — WaveRT Notification Stream Connected to Cable Ring
// ============================================================================

class CWaveMiniportStream final
    : public IMiniportWaveRTStreamNotification,
      public CUnknown {
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CWaveMiniportStream);
    PR_DEFINE_POOL_NEW_DELETE();

    ~CWaveMiniportStream() override {
        StopTimerAndDrain();

        if (m_AudioBufferMdl != nullptr && m_PortStream != nullptr) {
            m_PortStream->FreePagesFromMdl(m_AudioBufferMdl);
            m_AudioBufferMdl = nullptr;
            m_BufferVa = nullptr;
            m_BufferSize = 0;
        }

        if (m_PortStream != nullptr) {
            m_PortStream->Release();
            m_PortStream = nullptr;
        }
        if (m_Adapter != nullptr) {
            m_Adapter->Release();
            m_Adapter = nullptr;
        }
        if (m_MiniportUnknown != nullptr) {
            m_MiniportUnknown->Release();
            m_MiniportUnknown = nullptr;
        }
    }

    NTSTATUS Init(
        _In_ PUNKNOWN            MiniportUnknown,
        _In_ PPATCHRIBBONADAPTER Adapter,
        _In_ PPORTWAVERTSTREAM   PortStream,
        _In_ const EndpointDescriptor* Endpoint,
        _In_ BOOLEAN             Capture,
        _In_ PKSDATAFORMAT       DataFormat) {
        PAGED_CODE();

        if (MiniportUnknown == nullptr || Adapter == nullptr ||
            PortStream == nullptr || Endpoint == nullptr || DataFormat == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        NTSTATUS status = ParseAndValidateWaveFormat(DataFormat, &m_Format);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        m_MiniportUnknown = MiniportUnknown;
        m_MiniportUnknown->AddRef();

        m_Adapter = Adapter;
        m_Adapter->AddRef();

        m_PortStream = PortStream;
        m_PortStream->AddRef();

        m_CableId = Endpoint->cableId;
        m_Capture = Capture;
        m_Ring    = m_Adapter->GetCableRing(m_CableId);
        if (m_Ring == nullptr) {
            return STATUS_DEVICE_NOT_READY;
        }

        m_State               = KSSTATE_STOP;
        m_AudioBufferMdl      = nullptr;
        m_BufferVa            = nullptr;
        m_BufferSize          = 0;
        m_NotificationCount   = 0;
        m_LinearPositionBytes = 0;
        m_RingOffsetBytes     = 0;
        m_FrameRemainder      = 0;
        m_LastTransferQpc.QuadPart = 0;
        m_QpcFreq.QuadPart    = 0;
        m_TimerRunning        = FALSE;

        KeInitializeSpinLock(&m_Lock);
        KeInitializeTimerEx(&m_Timer, SynchronizationTimer);
        KeInitializeDpc(&m_Dpc, TimerDpcRoutine, this);
        RtlZeroMemory(m_NotificationEvents, sizeof(m_NotificationEvents));

        // Render stream configures the canonical cable ring's active sample rate & channel count.
        if (!m_Capture) {
            m_Ring->reset(m_Format.sampleRate, m_Format.channels);
        }

        return STATUS_SUCCESS;
    }

    // IMiniportWaveRTStream
    STDMETHODIMP_(NTSTATUS) SetFormat(_In_ PKSDATAFORMAT DataFormat) override {
        PAGED_CODE();

        ParsedWaveFormat parsed{};
        NTSTATUS status = ParseAndValidateWaveFormat(DataFormat, &parsed);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        m_Format = parsed;
        m_FrameRemainder = 0;
        KeReleaseSpinLock(&m_Lock, oldIrql);

        if (!m_Capture && m_Ring != nullptr) {
            m_Ring->reset(m_Format.sampleRate, m_Format.channels);
        }

        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) SetState(_In_ KSSTATE State) override {
        PAGED_CODE();

        if (State == m_State) {
            return STATUS_SUCCESS;
        }

        if (State == KSSTATE_RUN) {
            KIRQL oldIrql = PASSIVE_LEVEL;
            KeAcquireSpinLock(&m_Lock, &oldIrql);
            m_LastTransferQpc = KeQueryPerformanceCounter(&m_QpcFreq);
            m_FrameRemainder  = 0;
            m_State           = KSSTATE_RUN;
            m_TimerRunning    = TRUE;
            KeReleaseSpinLock(&m_Lock, oldIrql);

            LARGE_INTEGER dueTime{};
            dueTime.QuadPart = -static_cast<LONGLONG>(PR_TIMER_PERIOD_MS) * 10000LL;
            KeSetTimerEx(&m_Timer, dueTime, PR_TIMER_PERIOD_MS, &m_Dpc);
        } else {
            StopTimerAndDrain();

            KIRQL oldIrql = PASSIVE_LEVEL;
            KeAcquireSpinLock(&m_Lock, &oldIrql);
            m_State = State;
            if (State == KSSTATE_STOP) {
                m_LinearPositionBytes = 0;
                m_RingOffsetBytes     = 0;
                m_FrameRemainder      = 0;
                if (m_BufferVa != nullptr && m_BufferSize > 0) {
                    RtlZeroMemory(m_BufferVa, m_BufferSize);
                }
            }
            KeReleaseSpinLock(&m_Lock, oldIrql);
        }

        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(_Out_ PKSAUDIO_POSITION Position) override {
        if (Position == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);

        if (m_State == KSSTATE_RUN) {
            TransferPendingAudioLocked();
        }

        Position->PlayOffset  = m_LinearPositionBytes;
        Position->WriteOffset = m_LinearPositionBytes;

        KeReleaseSpinLock(&m_Lock, oldIrql);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(
        _In_  ULONG                RequestedSize,
        _Out_ PMDL*                AudioBufferMdl,
        _Out_ ULONG*               ActualSize,
        _Out_ ULONG*               OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE* CacheType) override {
        PAGED_CODE();
        return AllocateBufferInternal(0, RequestedSize, AudioBufferMdl, ActualSize, OffsetFromFirstPage, CacheType);
    }

    STDMETHODIMP_(VOID) FreeAudioBuffer(
        _In_opt_ PMDL AudioBufferMdl,
        _In_     ULONG BufferSize) override {
        PAGED_CODE();
        FreeBufferInternal(AudioBufferMdl, BufferSize);
    }

    STDMETHODIMP_(VOID) GetHWLatency(_Out_ KSRTAUDIO_HWLATENCY* Latency) override {
        if (Latency == nullptr) return;
        Latency->FifoSize     = m_Format.blockAlign * 16;
        Latency->ChipsetDelay = 0;
        Latency->CodecDelay   = 0;
    }

    STDMETHODIMP_(NTSTATUS) GetPositionRegister(_Out_ KSRTAUDIO_HWREGISTER* Register) override {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_UNSUCCESSFUL;
    }

    STDMETHODIMP_(NTSTATUS) GetClockRegister(_Out_ KSRTAUDIO_HWREGISTER* Register) override {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_UNSUCCESSFUL;
    }

    // IMiniportWaveRTStreamNotification
    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(
        _In_  ULONG                NotificationCount,
        _In_  ULONG                RequestedSize,
        _Out_ PMDL*                AudioBufferMdl,
        _Out_ ULONG*               ActualSize,
        _Out_ ULONG*               OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE* CacheType) override {
        PAGED_CODE();

        if (NotificationCount == 0 || NotificationCount > 2) {
            return STATUS_INVALID_PARAMETER;
        }
        return AllocateBufferInternal(NotificationCount, RequestedSize, AudioBufferMdl, ActualSize, OffsetFromFirstPage, CacheType);
    }

    STDMETHODIMP_(VOID) FreeBufferWithNotification(
        _In_opt_ PMDL AudioBufferMdl,
        _In_     ULONG BufferSize) override {
        PAGED_CODE();
        FreeBufferInternal(AudioBufferMdl, BufferSize);
    }

    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(_In_ PKEVENT NotificationEvent) override {
        if (NotificationEvent == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
        for (ULONG i = 0; i < PR_MAX_NOTIFICATION_EVENTS; ++i) {
            if (m_NotificationEvents[i] == NotificationEvent) {
                status = STATUS_SUCCESS;
                break;
            }
            if (m_NotificationEvents[i] == nullptr) {
                m_NotificationEvents[i] = NotificationEvent;
                status = STATUS_SUCCESS;
                break;
            }
        }
        KeReleaseSpinLock(&m_Lock, oldIrql);
        return status;
    }

    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(_In_ PKEVENT NotificationEvent) override {
        if (NotificationEvent == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        NTSTATUS status = STATUS_NOT_FOUND;
        for (ULONG i = 0; i < PR_MAX_NOTIFICATION_EVENTS; ++i) {
            if (m_NotificationEvents[i] == NotificationEvent) {
                m_NotificationEvents[i] = nullptr;
                status = STATUS_SUCCESS;
                break;
            }
        }
        KeReleaseSpinLock(&m_Lock, oldIrql);
        return status;
    }

private:
    NTSTATUS AllocateBufferInternal(
        _In_  ULONG                NotificationCount,
        _In_  ULONG                RequestedSize,
        _Out_ PMDL*                AudioBufferMdl,
        _Out_ ULONG*               ActualSize,
        _Out_ ULONG*               OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE* CacheType) {
        PAGED_CODE();

        if (AudioBufferMdl == nullptr || ActualSize == nullptr ||
            OffsetFromFirstPage == nullptr || CacheType == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        *AudioBufferMdl      = nullptr;
        *ActualSize          = 0;
        *OffsetFromFirstPage = 0;
        *CacheType           = MmCached;

        if (RequestedSize == 0 || m_Format.blockAlign == 0) {
            return STATUS_INVALID_PARAMETER;
        }

        // Cap RequestedSize to GetDeviceDescription().MaximumLength (1 MiB) before alignment
        // rounding to guard against ULONG addition overflow.
        constexpr ULONG kMaxWaveRtBufferBytes = 0x100000;

        // Ensure buffer size is aligned to whole audio frames (and even multiple for NotificationCount == 2).
        const ULONG alignUnit = (NotificationCount > 1)
            ? (m_Format.blockAlign * NotificationCount)
            : m_Format.blockAlign;
        if (alignUnit == 0 || alignUnit > kMaxWaveRtBufferBytes) {
            return STATUS_INVALID_PARAMETER;
        }

        const ULONG maxAlignedSize = (kMaxWaveRtBufferBytes / alignUnit) * alignUnit;
        const ULONG clampedRequest = (RequestedSize > maxAlignedSize) ? maxAlignedSize : RequestedSize;
        ULONG alignedSize = ((clampedRequest + alignUnit - 1) / alignUnit) * alignUnit;
        if (alignedSize < PAGE_SIZE) {
            const ULONG minPageAligned = ((PAGE_SIZE + alignUnit - 1) / alignUnit) * alignUnit;
            alignedSize = (minPageAligned <= maxAlignedSize) ? minPageAligned : maxAlignedSize;
        }

        PHYSICAL_ADDRESS highAddress{};
        highAddress.QuadPart = MAXLONGLONG;

        PMDL mdl = m_PortStream->AllocatePagesForMdl(highAddress, alignedSize);
        if (mdl == nullptr) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        PVOID va = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
        if (va == nullptr) {
            m_PortStream->FreePagesFromMdl(mdl);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        RtlZeroMemory(va, alignedSize);

        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        m_AudioBufferMdl      = mdl;
        m_BufferVa            = static_cast<PUCHAR>(va);
        m_BufferSize          = alignedSize;
        m_NotificationCount   = NotificationCount;
        m_RingOffsetBytes     = 0;
        m_LinearPositionBytes = 0;
        KeReleaseSpinLock(&m_Lock, oldIrql);

        *AudioBufferMdl      = mdl;
        *ActualSize          = alignedSize;
        *OffsetFromFirstPage = 0;
        *CacheType           = MmCached;
        return STATUS_SUCCESS;
    }

    VOID FreeBufferInternal(_In_opt_ PMDL AudioBufferMdl, _In_ ULONG BufferSize) {
        PAGED_CODE();
        UNREFERENCED_PARAMETER(BufferSize);

        StopTimerAndDrain();

        PMDL mdlToFree = nullptr;
        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        mdlToFree = (AudioBufferMdl != nullptr) ? AudioBufferMdl : m_AudioBufferMdl;
        if (mdlToFree == m_AudioBufferMdl) {
            m_AudioBufferMdl    = nullptr;
            m_BufferVa          = nullptr;
            m_BufferSize        = 0;
            m_NotificationCount = 0;
        }
        KeReleaseSpinLock(&m_Lock, oldIrql);

        if (mdlToFree != nullptr && m_PortStream != nullptr) {
            m_PortStream->FreePagesFromMdl(mdlToFree);
        }
    }

    VOID StopTimerAndDrain() {
        PAGED_CODE();

        BOOLEAN wasRunning = FALSE;
        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        wasRunning = m_TimerRunning;
        m_TimerRunning = FALSE;
        KeReleaseSpinLock(&m_Lock, oldIrql);

        if (wasRunning) {
            KeCancelTimer(&m_Timer);
            KeFlushQueuedDpcs();
        }
    }

    static KDEFERRED_ROUTINE TimerDpcRoutine;

    VOID OnTimerDpc() {
        KIRQL oldIrql = PASSIVE_LEVEL;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        if (m_TimerRunning && m_State == KSSTATE_RUN) {
            TransferPendingAudioLocked();
        }
        KeReleaseSpinLock(&m_Lock, oldIrql);
    }

    // Must be called with m_Lock held (at DISPATCH_LEVEL).
    // Transfers elapsed frames between this WaveRT cyclic buffer and the cable's lock-free ring.
    VOID TransferPendingAudioLocked() {
        if (m_BufferVa == nullptr || m_BufferSize == 0 || m_Ring == nullptr || m_QpcFreq.QuadPart <= 0) {
            return;
        }

        LARGE_INTEGER nowQpc = KeQueryPerformanceCounter(nullptr);
        const LONGLONG deltaQpc = nowQpc.QuadPart - m_LastTransferQpc.QuadPart;
        if (deltaQpc <= 0) {
            return;
        }
        m_LastTransferQpc = nowQpc;

        // Exact drift-free 64-bit QPC -> frame accumulator.
        const ULONGLONG freq = static_cast<ULONGLONG>(m_QpcFreq.QuadPart);
        const ULONGLONG numerator = static_cast<ULONGLONG>(deltaQpc) * static_cast<ULONGLONG>(m_Format.sampleRate) + m_FrameRemainder;
        ULONGLONG framesToTransfer = numerator / freq;
        m_FrameRemainder = numerator % freq;

        if (framesToTransfer == 0) {
            return;
        }

        // Clamp single DPC catch-up burst to one full WaveRT cyclic buffer to remain bounded.
        const ULONG bufferFrames = m_BufferSize / m_Format.blockAlign;
        if (framesToTransfer > bufferFrames) {
            framesToTransfer = bufferFrames;
        }

        const ULONGLONG prevLinear = m_LinearPositionBytes;
        ULONG remainingFrames = static_cast<ULONG>(framesToTransfer);

        while (remainingFrames > 0) {
            const ULONG contiguousBytes  = m_BufferSize - m_RingOffsetBytes;
            const ULONG contiguousFrames = contiguousBytes / m_Format.blockAlign;
            const ULONG chunkFrames      = (remainingFrames < contiguousFrames) ? remainingFrames : contiguousFrames;
            const ULONG chunkBytes       = chunkFrames * m_Format.blockAlign;
            PUCHAR      dmaPtr           = m_BufferVa + m_RingOffsetBytes;

            if (!m_Capture) {
                // Render endpoint ("Patch Ribbon Cable X In"): push audio into loopback ring.
                m_Ring->writeBytes(dmaPtr, chunkFrames, m_Format.sampleFormat, m_Format.channels);
            } else {
                // Capture endpoint ("Patch Ribbon Cable X Out"): pull audio (or exact silence) from ring.
                m_Ring->readBytes(dmaPtr, chunkFrames, m_Format.sampleFormat, m_Format.channels);
            }

            m_RingOffsetBytes += chunkBytes;
            if (m_RingOffsetBytes >= m_BufferSize) {
                m_RingOffsetBytes = 0;
            }
            m_LinearPositionBytes += chunkBytes;
            remainingFrames -= chunkFrames;
        }

        // Signal WaveRT notification events whenever a notification boundary is crossed.
        if (m_NotificationCount > 0) {
            const ULONG notifyBytes = m_BufferSize / m_NotificationCount;
            if (notifyBytes > 0 && (prevLinear / notifyBytes) != (m_LinearPositionBytes / notifyBytes)) {
                for (ULONG i = 0; i < PR_MAX_NOTIFICATION_EVENTS; ++i) {
                    if (m_NotificationEvents[i] != nullptr) {
                        KeSetEvent(m_NotificationEvents[i], 0, FALSE);
                    }
                }
            }
        }
    }

    PUNKNOWN                     m_MiniportUnknown = nullptr;
    PPATCHRIBBONADAPTER          m_Adapter         = nullptr;
    PPORTWAVERTSTREAM            m_PortStream      = nullptr;
    DefaultLoopbackRing*         m_Ring            = nullptr;
    patch_ribbon::cable::CableId m_CableId         = patch_ribbon::cable::CableId::CableA;
    BOOLEAN                      m_Capture         = FALSE;

    ParsedWaveFormat             m_Format{};
    KSSTATE                      m_State           = KSSTATE_STOP;

    PMDL                         m_AudioBufferMdl  = nullptr;
    PUCHAR                       m_BufferVa        = nullptr;
    ULONG                        m_BufferSize      = 0;
    ULONG                        m_NotificationCount = 0;

    ULONGLONG                    m_LinearPositionBytes = 0;
    ULONG                        m_RingOffsetBytes     = 0;
    ULONGLONG                    m_FrameRemainder      = 0;
    LARGE_INTEGER                m_LastTransferQpc{};
    LARGE_INTEGER                m_QpcFreq{};

    KSPIN_LOCK                   m_Lock{};
    KTIMER                       m_Timer{};
    KDPC                         m_Dpc{};
    BOOLEAN                      m_TimerRunning = FALSE;
    PKEVENT                      m_NotificationEvents[PR_MAX_NOTIFICATION_EVENTS]{};
};

_Use_decl_annotations_
VOID CWaveMiniportStream::TimerDpcRoutine(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2) {
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    auto* stream = static_cast<CWaveMiniportStream*>(DeferredContext);
    if (stream != nullptr) {
        stream->OnTimerDpc();
    }
}

STDMETHODIMP CWaveMiniportStream::NonDelegatingQueryInterface(
    _In_  REFIID Interface,
    _Out_ PVOID* Object) {
    PAGED_CODE();

    if (Object == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERTSTREAMNOTIFICATION(this)));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream)) {
        *Object = PVOID(PMINIPORTWAVERTSTREAM(this));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStreamNotification)) {
        *Object = PVOID(PMINIPORTWAVERTSTREAMNOTIFICATION(this));
    } else {
        *Object = nullptr;
        return STATUS_NOINTERFACE;
    }

    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

// ============================================================================
// CWaveMiniport — IMiniportWaveRT Implementation
// ============================================================================

class CWaveMiniport final
    : public IMiniportWaveRT,
      public CUnknown {
public:
    DECLARE_STD_UNKNOWN();
    PR_DEFINE_POOL_NEW_DELETE();

    CWaveMiniport(PUNKNOWN UnknownOuter, const EndpointDescriptor* Endpoint, PPATCHRIBBONADAPTER Adapter)
        : CUnknown(UnknownOuter),
          m_Endpoint(Endpoint),
          m_Adapter(Adapter),
          m_Port(nullptr) {
        if (m_Adapter != nullptr) {
            m_Adapter->AddRef();
        }
    }

    ~CWaveMiniport() override {
        if (m_Port != nullptr) {
            m_Port->Release();
            m_Port = nullptr;
        }
        if (m_Adapter != nullptr) {
            m_Adapter->Release();
            m_Adapter = nullptr;
        }
    }

    // IMiniport
    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR* Description) override {
        PAGED_CODE();
        if (Description == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }
        *Description = (m_Endpoint->direction == EndpointDirection::Render)
            ? &g_WaveRenderFilterDescriptor
            : &g_WaveCaptureFilterDescriptor;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_  ULONG          PinId,
        _In_  PKSDATARANGE   ClientDataRange,
        _In_  PKSDATARANGE   MyDataRange,
        _In_  ULONG          OutputBufferLength,
        _Out_opt_ PVOID      ResultantFormat,
        _Out_ PULONG         ResultantFormatLength) override {
        PAGED_CODE();

        if (PinId != 0 || ClientDataRange == nullptr || MyDataRange == nullptr || ResultantFormatLength == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        if (ClientDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO) ||
            MyDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO) ||
            !IsEqualGUIDAligned(ClientDataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
            !IsEqualGUIDAligned(ClientDataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
            return STATUS_NO_MATCH;
        }

        const auto* clientAudio = reinterpret_cast<const KSDATARANGE_AUDIO*>(ClientDataRange);
        const auto* myAudio     = reinterpret_cast<const KSDATARANGE_AUDIO*>(MyDataRange);

        const BOOLEAN clientWildSub = IsEqualGUIDAligned(ClientDataRange->SubFormat, KSDATAFORMAT_SUBTYPE_WILDCARD) ? TRUE : FALSE;
        if (!clientWildSub && !IsEqualGUIDAligned(ClientDataRange->SubFormat, MyDataRange->SubFormat)) {
            return STATUS_NO_MATCH;
        }

        const ULONG maxChannels = (clientAudio->MaximumChannels < myAudio->MaximumChannels)
            ? clientAudio->MaximumChannels
            : myAudio->MaximumChannels;
        if (maxChannels < 2) {
            return STATUS_NO_MATCH;
        }
        const ULONG chosenChannels = (maxChannels >= PR_MAX_CHANNELS && myAudio->MaximumChannels >= PR_MAX_CHANNELS)
            ? PR_MAX_CHANNELS
            : 2;

        // Pick highest mutually supported sample rate from our canonical set, preferring 48 kHz if in range.
        const ULONG minFreq = (clientAudio->MinimumSampleFrequency > myAudio->MinimumSampleFrequency)
            ? clientAudio->MinimumSampleFrequency
            : myAudio->MinimumSampleFrequency;
        const ULONG maxFreq = (clientAudio->MaximumSampleFrequency < myAudio->MaximumSampleFrequency)
            ? clientAudio->MaximumSampleFrequency
            : myAudio->MaximumSampleFrequency;
        if (minFreq > maxFreq) {
            return STATUS_NO_MATCH;
        }

        static const ULONG kPreferredRates[] = { 48000, 96000, 44100, 88200, 192000, 176400 };
        ULONG chosenRate = 0;
        for (ULONG i = 0; i < RTL_NUMBER_OF(kPreferredRates); ++i) {
            if (kPreferredRates[i] >= minFreq && kPreferredRates[i] <= maxFreq) {
                chosenRate = kPreferredRates[i];
                break;
            }
        }
        if (chosenRate == 0) {
            return STATUS_NO_MATCH;
        }

        const BOOLEAN isFloat = IsEqualGUIDAligned(MyDataRange->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) ? TRUE : FALSE;
        ULONG chosenBits = 32;
        if (!isFloat) {
            const ULONG minBits = (clientAudio->MinimumBitsPerSample > myAudio->MinimumBitsPerSample)
                ? clientAudio->MinimumBitsPerSample
                : myAudio->MinimumBitsPerSample;
            const ULONG maxBits = (clientAudio->MaximumBitsPerSample < myAudio->MaximumBitsPerSample)
                ? clientAudio->MaximumBitsPerSample
                : myAudio->MaximumBitsPerSample;
            if (minBits > maxBits) {
                return STATUS_NO_MATCH;
            }
            if (maxBits >= 32 && minBits <= 32) {
                chosenBits = 32;
            } else if (maxBits >= 24 && minBits <= 24) {
                chosenBits = 24;
            } else if (maxBits >= 16 && minBits <= 16) {
                chosenBits = 16;
            } else {
                return STATUS_NO_MATCH;
            }
        }

        const ULONG requiredSize = sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEXTENSIBLE);
        *ResultantFormatLength = requiredSize;
        if (OutputBufferLength == 0) {
            return STATUS_BUFFER_OVERFLOW;
        }
        if (OutputBufferLength < requiredSize || ResultantFormat == nullptr) {
            return STATUS_BUFFER_TOO_SMALL;
        }

        auto* outFmt = static_cast<KSDATAFORMAT_WAVEFORMATEXTENSIBLE*>(ResultantFormat);
        RtlZeroMemory(outFmt, requiredSize);

        outFmt->DataFormat.FormatSize = requiredSize;
        outFmt->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
        outFmt->DataFormat.SubFormat   = MyDataRange->SubFormat;
        outFmt->DataFormat.Specifier   = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

        WAVEFORMATEXTENSIBLE& wfxe = outFmt->WaveFormatExt;
        wfxe.Format.wFormatTag      = WAVE_FORMAT_EXTENSIBLE;
        wfxe.Format.nChannels       = static_cast<WORD>(chosenChannels);
        wfxe.Format.nSamplesPerSec  = chosenRate;
        wfxe.Format.wBitsPerSample  = static_cast<WORD>(chosenBits);
        wfxe.Format.nBlockAlign     = static_cast<WORD>(chosenChannels * (chosenBits / 8));
        wfxe.Format.nAvgBytesPerSec = chosenRate * wfxe.Format.nBlockAlign;
        wfxe.Format.cbSize          = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wfxe.Samples.wValidBitsPerSample = static_cast<WORD>(chosenBits);
        wfxe.dwChannelMask          = (chosenChannels == PR_MAX_CHANNELS)
            ? KSAUDIO_SPEAKER_7POINT1_SURROUND
            : KSAUDIO_SPEAKER_STEREO;
        wfxe.SubFormat              = MyDataRange->SubFormat;

        return STATUS_SUCCESS;
    }

    // IMiniportWaveRT
    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN      UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTWAVERT   Port) override {
        PAGED_CODE();
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);

        if (Port == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        m_Port = Port;
        m_Port->AddRef();
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM* OutStream,
        _In_  PPORTWAVERTSTREAM      PortStream,
        _In_  ULONG                  Pin,
        _In_  BOOLEAN                Capture,
        _In_  PKSDATAFORMAT          DataFormat) override {
        PAGED_CODE();

        if (OutStream == nullptr || PortStream == nullptr || DataFormat == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }
        *OutStream = nullptr;

        if (Pin != 0) {
            return STATUS_INVALID_PARAMETER;
        }

        const BOOLEAN expectedCapture = (m_Endpoint->direction == EndpointDirection::Capture) ? TRUE : FALSE;
        if (Capture != expectedCapture) {
            return STATUS_INVALID_PARAMETER;
        }

        auto* stream = new CWaveMiniportStream(nullptr);
        if (stream == nullptr) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        NTSTATUS status = stream->Init(
            PUNKNOWN(PMINIPORTWAVERT(this)),
            m_Adapter,
            PortStream,
            m_Endpoint,
            Capture,
            DataFormat);

        if (!NT_SUCCESS(status)) {
            delete stream;
            return status;
        }

        *OutStream = PMINIPORTWAVERTSTREAM(stream);
        (*OutStream)->AddRef();
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription) override {
        PAGED_CODE();

        if (DeviceDescription == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        RtlZeroMemory(DeviceDescription, sizeof(DEVICE_DESCRIPTION));
        DeviceDescription->Version          = DEVICE_DESCRIPTION_VERSION2;
        DeviceDescription->Master           = TRUE;
        DeviceDescription->ScatterGather    = TRUE;
        DeviceDescription->Dma32BitAddresses = TRUE;
        DeviceDescription->Dma64BitAddresses = TRUE;
        DeviceDescription->InterfaceType    = Internal;
        DeviceDescription->MaximumLength    = 0x100000;
        return STATUS_SUCCESS;
    }

private:
    const EndpointDescriptor* m_Endpoint;
    PPATCHRIBBONADAPTER       m_Adapter;
    PPORTWAVERT               m_Port;
};

STDMETHODIMP CWaveMiniport::NonDelegatingQueryInterface(
    _In_  REFIID Interface,
    _Out_ PVOID* Object) {
    PAGED_CODE();

    if (Object == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERT(this)));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniport)) {
        *Object = PVOID(PMINIPORT(this));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT)) {
        *Object = PVOID(PMINIPORTWAVERT(this));
    } else {
        *Object = nullptr;
        return STATUS_NOINTERFACE;
    }

    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

} // namespace

#pragma code_seg("PAGE")
NTSTATUS CreateWaveMiniport(
    _Out_ PUNKNOWN*                 Unknown,
    _In_  const EndpointDescriptor* Endpoint,
    _In_  PPATCHRIBBONADAPTER       Adapter) {
    PAGED_CODE();

    if (Unknown == nullptr || Endpoint == nullptr || Adapter == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    auto* miniport = new CWaveMiniport(nullptr, Endpoint, Adapter);
    if (miniport == nullptr) {
        *Unknown = nullptr;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *Unknown = PUNKNOWN(PMINIPORTWAVERT(miniport));
    (*Unknown)->AddRef();
    return STATUS_SUCCESS;
}
#pragma code_seg()
