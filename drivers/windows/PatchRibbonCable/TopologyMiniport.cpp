// Patch Ribbon Windows 11 Virtual Audio Cable — Topology Miniport
// Exposes a clean pin-to-pin bridge topology (no unapplied hardware volume/mute nodes)
// so Windows Audio Engine applies glitch-free float32 software volume and mute directly.

#include "Driver.hpp"

namespace {

static KSDATARANGE g_TopoPinDataRangesBridge[] = {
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

static PKSDATARANGE g_TopoPinDataRangePointersBridge[] = {
    &g_TopoPinDataRangesBridge[0]
};

static GUID g_TopoCategories[] = {
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_TOPOLOGY)
};

class CTopologyMiniport final
    : public IMiniportTopology,
      public CUnknown {
public:
    DECLARE_STD_UNKNOWN();
    PR_DEFINE_POOL_NEW_DELETE();

    CTopologyMiniport(PUNKNOWN UnknownOuter, const EndpointDescriptor* Endpoint, PPATCHRIBBONADAPTER Adapter)
        : CUnknown(UnknownOuter),
          m_Endpoint(Endpoint),
          m_Adapter(Adapter),
          m_Port(nullptr) {
        if (m_Adapter != nullptr) {
            m_Adapter->AddRef();
        }
        BuildFilterDescriptor();
    }

    ~CTopologyMiniport() override {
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
        *Description = &m_FilterDescriptor;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_  ULONG        PinId,
        _In_  PKSDATARANGE ClientDataRange,
        _In_  PKSDATARANGE MyDataRange,
        _In_  ULONG        OutputBufferLength,
        _Out_opt_ PVOID    ResultantFormat,
        _Out_ PULONG       ResultantFormatLength) override {
        PAGED_CODE();
        UNREFERENCED_PARAMETER(PinId);
        UNREFERENCED_PARAMETER(ClientDataRange);
        UNREFERENCED_PARAMETER(MyDataRange);
        UNREFERENCED_PARAMETER(OutputBufferLength);
        UNREFERENCED_PARAMETER(ResultantFormat);
        UNREFERENCED_PARAMETER(ResultantFormatLength);
        return STATUS_NOT_IMPLEMENTED;
    }

    // IMiniportTopology
    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN       UnknownAdapter,
        _In_ PRESOURCELIST  ResourceList,
        _In_ PPORTTOPOLOGY  Port) override {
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

private:
    VOID BuildFilterDescriptor() {
        RtlZeroMemory(m_Pins, sizeof(m_Pins));
        RtlZeroMemory(m_Connections, sizeof(m_Connections));
        RtlZeroMemory(&m_FilterDescriptor, sizeof(m_FilterDescriptor));

        if (m_Endpoint->direction == EndpointDirection::Render) {
            // Render topology: Pin 0 (In <- Wave bridge) -> Pin 1 (Out: Speaker / Cable X In)
            m_Pins[0].KsPinDescriptor.DataRangesCount = SIZEOF_ARRAY(g_TopoPinDataRangePointersBridge);
            m_Pins[0].KsPinDescriptor.DataRanges      = g_TopoPinDataRangePointersBridge;
            m_Pins[0].KsPinDescriptor.DataFlow        = KSPIN_DATAFLOW_IN;
            m_Pins[0].KsPinDescriptor.Communication   = KSPIN_COMMUNICATION_NONE;
            m_Pins[0].KsPinDescriptor.Category        = &KSCATEGORY_AUDIO;
            m_Pins[0].KsPinDescriptor.Name            = nullptr;

            m_Pins[1].KsPinDescriptor.DataRangesCount = SIZEOF_ARRAY(g_TopoPinDataRangePointersBridge);
            m_Pins[1].KsPinDescriptor.DataRanges      = g_TopoPinDataRangePointersBridge;
            m_Pins[1].KsPinDescriptor.DataFlow        = KSPIN_DATAFLOW_OUT;
            m_Pins[1].KsPinDescriptor.Communication   = KSPIN_COMMUNICATION_NONE;
            m_Pins[1].KsPinDescriptor.Category        = &KSNODETYPE_SPEAKER;
            m_Pins[1].KsPinDescriptor.Name            = nullptr;
        } else {
            // Capture topology: Pin 0 (In: Microphone / Cable X Out) -> Pin 1 (Out -> Wave bridge)
            m_Pins[0].KsPinDescriptor.DataRangesCount = SIZEOF_ARRAY(g_TopoPinDataRangePointersBridge);
            m_Pins[0].KsPinDescriptor.DataRanges      = g_TopoPinDataRangePointersBridge;
            m_Pins[0].KsPinDescriptor.DataFlow        = KSPIN_DATAFLOW_IN;
            m_Pins[0].KsPinDescriptor.Communication   = KSPIN_COMMUNICATION_NONE;
            m_Pins[0].KsPinDescriptor.Category        = &KSNODETYPE_MICROPHONE;
            m_Pins[0].KsPinDescriptor.Name            = nullptr;

            m_Pins[1].KsPinDescriptor.DataRangesCount = SIZEOF_ARRAY(g_TopoPinDataRangePointersBridge);
            m_Pins[1].KsPinDescriptor.DataRanges      = g_TopoPinDataRangePointersBridge;
            m_Pins[1].KsPinDescriptor.DataFlow        = KSPIN_DATAFLOW_OUT;
            m_Pins[1].KsPinDescriptor.Communication   = KSPIN_COMMUNICATION_NONE;
            m_Pins[1].KsPinDescriptor.Category        = &KSCATEGORY_AUDIO;
            m_Pins[1].KsPinDescriptor.Name            = nullptr;
        }

        // Direct pin-to-pin bridge: Windows Audio Engine handles software volume/mute cleanly.
        m_Connections[0] = { PCFILTER_NODE, 0, PCFILTER_NODE, 1 };

        m_FilterDescriptor.Version         = 0;
        m_FilterDescriptor.AutomationTable = nullptr;
        m_FilterDescriptor.PinSize         = sizeof(PCPIN_DESCRIPTOR);
        m_FilterDescriptor.PinCount        = SIZEOF_ARRAY(m_Pins);
        m_FilterDescriptor.Pins            = m_Pins;
        m_FilterDescriptor.NodeSize        = sizeof(PCNODE_DESCRIPTOR);
        m_FilterDescriptor.NodeCount       = 0;
        m_FilterDescriptor.Nodes           = nullptr;
        m_FilterDescriptor.ConnectionCount = SIZEOF_ARRAY(m_Connections);
        m_FilterDescriptor.Connections     = m_Connections;
        m_FilterDescriptor.CategoryCount   = SIZEOF_ARRAY(g_TopoCategories);
        m_FilterDescriptor.Categories      = g_TopoCategories;
    }

    const EndpointDescriptor* m_Endpoint;
    PPATCHRIBBONADAPTER       m_Adapter;
    PPORTTOPOLOGY             m_Port;

    PCPIN_DESCRIPTOR          m_Pins[2];
    PCCONNECTION_DESCRIPTOR   m_Connections[1];
    PCFILTER_DESCRIPTOR       m_FilterDescriptor;
};

STDMETHODIMP CTopologyMiniport::NonDelegatingQueryInterface(
    _In_  REFIID Interface,
    _Out_ PVOID* Object) {
    PAGED_CODE();

    if (Object == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = PVOID(PUNKNOWN(PMINIPORTTOPOLOGY(this)));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniport)) {
        *Object = PVOID(PMINIPORT(this));
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportTopology)) {
        *Object = PVOID(PMINIPORTTOPOLOGY(this));
    } else {
        *Object = nullptr;
        return STATUS_NOINTERFACE;
    }

    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

} // namespace

#pragma code_seg("PAGE")
NTSTATUS CreateTopologyMiniport(
    _Out_ PUNKNOWN*                 Unknown,
    _In_  const EndpointDescriptor* Endpoint,
    _In_  PPATCHRIBBONADAPTER       Adapter) {
    PAGED_CODE();

    if (Unknown == nullptr || Endpoint == nullptr || Adapter == nullptr) {
        return STATUS_INVALID_PARAMETER;
    }

    auto* miniport = new CTopologyMiniport(nullptr, Endpoint, Adapter);
    if (miniport == nullptr) {
        *Unknown = nullptr;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *Unknown = PUNKNOWN(PMINIPORTTOPOLOGY(miniport));
    (*Unknown)->AddRef();
    return STATUS_SUCCESS;
}
#pragma code_seg()
