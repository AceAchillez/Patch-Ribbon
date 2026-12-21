// Patch Ribbon Windows 11 Virtual Audio Cable — Adapter Common, Subdevice Registration & Power

#include "Driver.hpp"

namespace {

// Four endpoints across 2 independent virtual audio cables:
//   Cable A: "Patch Ribbon Cable A In" (Render)  <--> "Patch Ribbon Cable A Out" (Capture)
//   Cable B: "Patch Ribbon Cable B In" (Render)  <--> "Patch Ribbon Cable B Out" (Capture)
static const EndpointDescriptor g_Endpoints[] = {
    {
        patch_ribbon::cable::CableId::CableA,
        EndpointDirection::Render,
        L"WaveCableAIn",
        L"TopoCableAIn",
        &PR_GUID_CABLE_A_IN,
        &PR_COMPONENT_GUID_CABLE_A_IN,
    },
    {
        patch_ribbon::cable::CableId::CableA,
        EndpointDirection::Capture,
        L"WaveCableAOut",
        L"TopoCableAOut",
        &PR_GUID_CABLE_A_OUT,
        &PR_COMPONENT_GUID_CABLE_A_OUT,
    },
    {
        patch_ribbon::cable::CableId::CableB,
        EndpointDirection::Render,
        L"WaveCableBIn",
        L"TopoCableBIn",
        &PR_GUID_CABLE_B_IN,
        &PR_COMPONENT_GUID_CABLE_B_IN,
    },
    {
        patch_ribbon::cable::CableId::CableB,
        EndpointDirection::Capture,
        L"WaveCableBOut",
        L"TopoCableBOut",
        &PR_GUID_CABLE_B_OUT,
        &PR_COMPONENT_GUID_CABLE_B_OUT,
    },
};

struct PrCableBankStorage final : patch_ribbon::cable::VirtualCableBank {
    PR_DEFINE_POOL_NEW_DELETE();
};

class CAdapterCommon final
    : public IPatchRibbonAdapter,
      public IAdapterPowerManagement,
      public CUnknown {
public:
    DECLARE_STD_UNKNOWN();
    PR_DEFINE_POOL_NEW_DELETE();

    explicit CAdapterCommon(PUNKNOWN UnknownOuter)
        : CUnknown(UnknownOuter),
          m_DeviceObject(nullptr),
          m_PowerState(PowerDeviceD0),
          m_CableBank(nullptr) {}

    ~CAdapterCommon() override {
        delete m_CableBank;
        m_CableBank = nullptr;
    }

    // IPatchRibbonAdapter
    STDMETHODIMP_(NTSTATUS) Init(_In_ PDEVICE_OBJECT DeviceObject) override {
        PAGED_CODE();

        if (DeviceObject == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }

        m_DeviceObject = DeviceObject;
        m_PowerState = PowerDeviceD0;

        // Allocate the isolated Cable A & Cable B loopback rings in non-paged NX pool
        // so both WaveRT DPC callbacks can safely access them at DISPATCH_LEVEL.
        m_CableBank = new PrCableBankStorage();
        if (m_CableBank == nullptr) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        m_CableBank->cable(patch_ribbon::cable::CableId::CableA).reset(PR_DEFAULT_SAMPLE_RATE, 2);
        m_CableBank->cable(patch_ribbon::cable::CableId::CableB).reset(PR_DEFAULT_SAMPLE_RATE, 2);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(PDEVICE_OBJECT) GetDeviceObject() override {
        return m_DeviceObject;
    }

    STDMETHODIMP_(patch_ribbon::cable::DefaultLoopbackRing*) GetCableRing(
        _In_ patch_ribbon::cable::CableId CableId) override {
        if (m_CableBank == nullptr) {
            return nullptr;
        }
        return &m_CableBank->cable(CableId);
    }

    STDMETHODIMP_(DEVICE_POWER_STATE) GetPowerState() override {
        return m_PowerState;
    }

    // IAdapterPowerManagement
    STDMETHODIMP_(VOID) PowerChangeState(_In_ POWER_STATE NewState) override {
        if (NewState.DeviceState != m_PowerState) {
            KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
                       "PatchRibbonCable: PowerChangeState D%d -> D%d\n",
                       static_cast<int>(m_PowerState) - 1,
                       static_cast<int>(NewState.DeviceState) - 1));
            m_PowerState = NewState.DeviceState;

            // Flush stale ring contents when leaving D0 so resume starts with clean silence.
            if (m_PowerState != PowerDeviceD0 && m_CableBank != nullptr) {
                auto& ringA = m_CableBank->cable(patch_ribbon::cable::CableId::CableA);
                auto& ringB = m_CableBank->cable(patch_ribbon::cable::CableId::CableB);
                ringA.reset(ringA.sampleRate(), ringA.channels());
                ringB.reset(ringB.sampleRate(), ringB.channels());
            }
        }
    }

    STDMETHODIMP_(NTSTATUS) QueryPowerChangeState(_In_ POWER_STATE NewStateQuery) override {
        UNREFERENCED_PARAMETER(NewStateQuery);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) QueryDeviceCapabilities(_Inout_ PDEVICE_CAPABILITIES PowerDeviceCaps) override {
        if (PowerDeviceCaps == nullptr) {
            return STATUS_INVALID_PARAMETER;
        }
        return STATUS_SUCCESS;
    }

private:
    PDEVICE_OBJECT      m_DeviceObject;
    DEVICE_POWER_STATE  m_PowerState;
    PrCableBankStorage* m_CableBank;
};

STDMETHODIMP CAdapterCommon::NonDelegatingQueryInterface(
    _In_ REFIID  Interface,
    _Out_ PVOID* Object) {
    PAGED_CODE();

    if (Object == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = PVOID(PUNKNOWN(PPATCHRIBBONADAPTER(this)));
    } else if (IsEqualGUIDAligned(Interface, IID_IPatchRibbonAdapter)) {
        *Object = PVOID(PPATCHRIBBONADAPTER(this));
    } else if (IsEqualGUIDAligned(Interface, IID_IAdapterPowerManagement)) {
        *Object = PVOID(PADAPTERPOWERMANAGEMENT(this));
    } else {
        *Object = nullptr;
        return STATUS_NOINTERFACE;
    }

    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

// Helper to instantiate a PortCls port, bind a miniport, and register the subdevice.
#pragma code_seg("PAGE")
NTSTATUS InstallSubdevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp,
    _In_ PWSTR          Name,
    _In_ REFGUID        PortClassId,
    _In_ PUNKNOWN       MiniportUnknown,
    _In_ PUNKNOWN       AdapterUnknown,
    _In_ PRESOURCELIST  ResourceList,
    _Out_ PUNKNOWN*     OutPortUnknown) {
    PAGED_CODE();

    *OutPortUnknown = nullptr;

    PPORT port = nullptr;
    NTSTATUS status = PcNewPort(&port, PortClassId);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = port->Init(DeviceObject, Irp, MiniportUnknown, AdapterUnknown, ResourceList);
    if (NT_SUCCESS(status)) {
        status = PcRegisterSubdevice(DeviceObject, Name, port);
    }

    if (NT_SUCCESS(status)) {
        status = port->QueryInterface(IID_IUnknown, reinterpret_cast<PVOID*>(OutPortUnknown));
    }

    port->Release();
    return status;
}

NTSTATUS RegisterEndpointPair(
    _In_ PDEVICE_OBJECT            DeviceObject,
    _In_ PIRP                      Irp,
    _In_ PRESOURCELIST             ResourceList,
    _In_ PPATCHRIBBONADAPTER       Adapter,
    _In_ const EndpointDescriptor* Endpoint) {
    PAGED_CODE();

    PUNKNOWN waveMiniport = nullptr;
    PUNKNOWN topoMiniport = nullptr;
    PUNKNOWN wavePort     = nullptr;
    PUNKNOWN topoPort     = nullptr;

    NTSTATUS status = CreateWaveMiniport(&waveMiniport, Endpoint, Adapter);
    if (!NT_SUCCESS(status)) {
        goto Cleanup;
    }

    status = CreateTopologyMiniport(&topoMiniport, Endpoint, Adapter);
    if (!NT_SUCCESS(status)) {
        goto Cleanup;
    }

    status = InstallSubdevice(
        DeviceObject,
        Irp,
        const_cast<PWSTR>(Endpoint->waveSubdeviceName),
        CLSID_PortWaveRT,
        waveMiniport,
        Adapter,
        ResourceList,
        &wavePort);
    if (!NT_SUCCESS(status)) {
        goto Cleanup;
    }

    status = InstallSubdevice(
        DeviceObject,
        Irp,
        const_cast<PWSTR>(Endpoint->topoSubdeviceName),
        CLSID_PortTopology,
        topoMiniport,
        Adapter,
        ResourceList,
        &topoPort);
    if (!NT_SUCCESS(status)) {
        goto Cleanup;
    }

    // Physical pin bridge between WaveRT filter and Topology filter:
    //   Render:  Wave Bridge Pin (1) -> Topology Bridge Input Pin (0)
    //   Capture: Topology Bridge Output Pin (1) -> Wave Bridge Pin (1)
    if (Endpoint->direction == EndpointDirection::Render) {
        status = PcRegisterPhysicalConnection(DeviceObject, wavePort, 1, topoPort, 0);
    } else {
        status = PcRegisterPhysicalConnection(DeviceObject, topoPort, 1, wavePort, 1);
    }

Cleanup:
    if (topoPort != nullptr)     topoPort->Release();
    if (wavePort != nullptr)     wavePort->Release();
    if (topoMiniport != nullptr) topoMiniport->Release();
    if (waveMiniport != nullptr) waveMiniport->Release();
    return status;
}

} // namespace

#pragma code_seg("PAGE")
NTSTATUS CreateAdapterCommon(
    _Out_ PUNKNOWN*   Unknown,
    _In_  REFCLSID    ClassId,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_  POOL_TYPE   PoolType) {
    PAGED_CODE();
    UNREFERENCED_PARAMETER(ClassId);
    UNREFERENCED_PARAMETER(PoolType);

    if (Unknown == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    CAdapterCommon* adapter = new CAdapterCommon(UnknownOuter);
    if (adapter == nullptr) {
        *Unknown = nullptr;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *Unknown = PUNKNOWN(PPATCHRIBBONADAPTER(adapter));
    (*Unknown)->AddRef();
    return STATUS_SUCCESS;
}

#pragma code_seg("PAGE")
NTSTATUS PrStartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp,
    _In_ PRESOURCELIST  ResourceList) {
    PAGED_CODE();

    KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
               "PatchRibbonCable: StartDevice DO=%p\n", DeviceObject));

    PUNKNOWN unknownAdapter = nullptr;
    PPATCHRIBBONADAPTER adapter = nullptr;
    NTSTATUS status = CreateAdapterCommon(&unknownAdapter, IID_IUnknown, nullptr, NonPagedPoolNx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = unknownAdapter->QueryInterface(IID_IPatchRibbonAdapter, reinterpret_cast<PVOID*>(&adapter));
    if (!NT_SUCCESS(status)) {
        unknownAdapter->Release();
        return status;
    }

    status = adapter->Init(DeviceObject);
    if (!NT_SUCCESS(status)) {
        adapter->Release();
        unknownAdapter->Release();
        return status;
    }

    // Register adapter power management with PortCls (PortCls holds a reference until device remove).
    status = PcRegisterAdapterPowerManagement(unknownAdapter, DeviceObject);
    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_WARNING_LEVEL,
                   "PatchRibbonCable: PcRegisterAdapterPowerManagement failed (0x%08X)\n", status));
        adapter->Release();
        unknownAdapter->Release();
        return status;
    }

    // Register all 4 endpoints (Cable A In/Out, Cable B In/Out).
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(g_Endpoints); ++i) {
        status = RegisterEndpointPair(DeviceObject, Irp, ResourceList, adapter, &g_Endpoints[i]);
        if (!NT_SUCCESS(status)) {
            KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_ERROR_LEVEL,
                       "PatchRibbonCable: RegisterEndpointPair[%Iu] failed (0x%08X)\n", i, status));
            break;
        }
    }

    // Release our local StartDevice references; PortCls & registered miniports hold their own.
    adapter->Release();
    unknownAdapter->Release();
    return status;
}
#pragma code_seg()
