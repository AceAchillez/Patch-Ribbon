// Patch Ribbon Windows 11 Virtual Audio Cable — PortCls / WaveRT Driver Declarations
// Target: Windows 11 x64 (WDK 10.0.26100.0, Universal Audio Driver, PortCls WaveRT)

#pragma once

#include <ntddk.h>
#include <wdm.h>
#include <portcls.h>
#include <stdunk.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksdebug.h>
#include <ntstrsafe.h>

#include "RingBuffer.hpp"

// Pool tag ('PRcb' in little-endian memory)
#define PR_POOL_TAG 'bcRP'

// 2 virtual cables x 2 directions (Render + Capture) x 2 subdevices (Wave + Topology) = 8 miniports
#define PR_MAX_MINIPORTS 8

// Maximum registered WaveRT notification events per stream
#define PR_MAX_NOTIFICATION_EVENTS 8

// WaveRT periodic timer cadence (5 ms = 240 frames @ 48 kHz)
#define PR_TIMER_PERIOD_MS 5

// Supported audio limits (44.1 kHz through 192 kHz, up to 8 channels)
#define PR_MIN_SAMPLE_RATE 44100
#define PR_MAX_SAMPLE_RATE 192000
#define PR_DEFAULT_SAMPLE_RATE 48000
#define PR_MAX_CHANNELS 8

// Endpoint direction for each virtual cable
enum class EndpointDirection : UINT32 {
    Render  = 0, // Playback endpoint ("Patch Ribbon Cable X In")  -> writes into loopback ring
    Capture = 1, // Recording endpoint ("Patch Ribbon Cable X Out") -> reads from loopback ring
};

struct EndpointDescriptor {
    patch_ribbon::cable::CableId cableId;
    EndpointDirection            direction;
    PCWSTR                       waveSubdeviceName;
    PCWSTR                       topoSubdeviceName;
    const GUID*                  pinNameGuid;
    const GUID*                  componentGuid;
};

// ============================================================================
// GUIDs — Must stay synchronized with PatchRibbonCable.inf [Strings]
// ============================================================================

// MediaCategories friendly-name GUIDs (referenced by Topology bridge pins & INF)
// {7B84A101-4F3C-4E12-9A01-504154434801}
DEFINE_GUID(PR_GUID_CABLE_A_IN,
    0x7b84a101, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x01);

// {7B84A102-4F3C-4E12-9A01-504154434802}
DEFINE_GUID(PR_GUID_CABLE_A_OUT,
    0x7b84a102, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x02);

// {7B84A103-4F3C-4E12-9A01-504154434803}
DEFINE_GUID(PR_GUID_CABLE_B_IN,
    0x7b84a103, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x03);

// {7B84A104-4F3C-4E12-9A01-504154434804}
DEFINE_GUID(PR_GUID_CABLE_B_OUT,
    0x7b84a104, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x04);

// Private adapter COM interface GUID
// {7B84A200-4F3C-4E12-9A01-504154434810}
DEFINE_GUID(IID_IPatchRibbonAdapter,
    0x7b84a200, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x10);

// KSCOMPONENTID product/component GUIDs
// {7B84A301-4F3C-4E12-9A01-504154434821}
DEFINE_GUID(PR_COMPONENT_GUID_CABLE_A_IN,
    0x7b84a301, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x21);

// {7B84A302-4F3C-4E12-9A01-504154434822}
DEFINE_GUID(PR_COMPONENT_GUID_CABLE_A_OUT,
    0x7b84a302, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x22);

// {7B84A303-4F3C-4E12-9A01-504154434823}
DEFINE_GUID(PR_COMPONENT_GUID_CABLE_B_IN,
    0x7b84a303, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x23);

// {7B84A304-4F3C-4E12-9A01-504154434824}
DEFINE_GUID(PR_COMPONENT_GUID_CABLE_B_OUT,
    0x7b84a304, 0x4f3c, 0x4e12, 0x9a, 0x01, 0x50, 0x41, 0x54, 0x43, 0x48, 0x24);

// ============================================================================
// Non-Paged NX Pool Allocator Helper (WDK 10.0.26100.0 ExAllocatePool2)
// ============================================================================

inline PVOID PrAllocNonPaged(SIZE_T size) noexcept {
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, PR_POOL_TAG);
}

inline VOID PrFreePool(PVOID ptr) noexcept {
    if (ptr != nullptr) {
        ExFreePoolWithTag(ptr, PR_POOL_TAG);
    }
}

// Mixin ensuring CUnknown `delete this` frees with ExFreePoolWithTag(PR_POOL_TAG)
// (required for Driver Verifier pool-tracking compliance).
#define PR_DEFINE_POOL_NEW_DELETE()                                            \
    static void* operator new(SIZE_T size) noexcept {                          \
        return PrAllocNonPaged(size);                                          \
    }                                                                          \
    static void operator delete(void* ptr) noexcept {                          \
        PrFreePool(ptr);                                                       \
    }                                                                          \
    static void operator delete(void* ptr, SIZE_T) noexcept {                  \
        PrFreePool(ptr);                                                       \
    }

// ============================================================================
// Shared Adapter Interface (owns Cable A & Cable B loopback rings & power state)
// ============================================================================

DECLARE_INTERFACE_(IPatchRibbonAdapter, IUnknown) {
    STDMETHOD_(NTSTATUS, Init)(
        THIS_
        _In_ PDEVICE_OBJECT DeviceObject
    ) PURE;

    STDMETHOD_(PDEVICE_OBJECT, GetDeviceObject)(
        THIS
    ) PURE;

    STDMETHOD_(patch_ribbon::cable::DefaultLoopbackRing*, GetCableRing)(
        THIS_
        _In_ patch_ribbon::cable::CableId CableId
    ) PURE;

    STDMETHOD_(DEVICE_POWER_STATE, GetPowerState)(
        THIS
    ) PURE;
};

typedef IPatchRibbonAdapter* PPATCHRIBBONADAPTER;

// ============================================================================
// Factory & Entrypoint Declarations
// ============================================================================

extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" DRIVER_ADD_DEVICE PrAddDevice;

NTSTATUS PrStartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp,
    _In_ PRESOURCELIST  ResourceList
);

NTSTATUS CreateAdapterCommon(
    _Out_ PUNKNOWN*   Unknown,
    _In_  REFCLSID    ClassId,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_  POOL_TYPE   PoolType
);

NTSTATUS CreateWaveMiniport(
    _Out_ PUNKNOWN*                 Unknown,
    _In_  const EndpointDescriptor* Endpoint,
    _In_  PPATCHRIBBONADAPTER       Adapter
);

NTSTATUS CreateTopologyMiniport(
    _Out_ PUNKNOWN*                 Unknown,
    _In_  const EndpointDescriptor* Endpoint,
    _In_  PPATCHRIBBONADAPTER       Adapter
);

// Helper: test whether sample rate is one of 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz
inline BOOLEAN PrIsSupportedSampleRate(ULONG sampleRate) noexcept {
    return patch_ribbon::cable::isSupportedSampleRate(sampleRate) ? TRUE : FALSE;
}

// Helper: test whether channel count is supported (2ch stereo or 8ch multichannel)
inline BOOLEAN PrIsSupportedChannelCount(ULONG channels) noexcept {
    return (channels == 2 || channels == 8) ? TRUE : FALSE;
}
