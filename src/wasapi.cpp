#include "wasapi.hpp"

#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <tlhelp32.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cwchar>
#include <cwctype>
#include <limits>
#include <unordered_map>

namespace patch_ribbon {
namespace {
constexpr PROPERTYKEY kPkeyAudioEngineDeviceFormat = {
    {0xf19f064d, 0x082c, 0x4e27, {0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c}},
    0
};

std::wstring toLowerWide(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool containsIgnoreCase(std::wstring_view haystack, std::wstring_view needle) {
    return toLowerWide(haystack).find(toLowerWide(needle)) != std::wstring::npos;
}

bool isLauncherOrSystemHost(std::wstring_view exeLower) {
    static constexpr std::wstring_view kDeny[] = {
        L"explorer.exe", L"steam.exe", L"epicgameslauncher.exe", L"battle.net.exe",
        L"eadesktop.exe", L"upc.exe", L"galaxyclient.exe", L"cmd.exe", L"powershell.exe",
        L"pwsh.exe", L"wt.exe", L"conhost.exe", L"svchost.exe", L"services.exe",
        L"wininit.exe", L"csrss.exe", L"runtimebroker.exe", L"applicationframehost.exe",
        L"sihost.exe", L"taskhostw.exe", L"wmiprvse.exe"
    };
    for (const auto d : kDeny) {
        if (exeLower == d) return true;
    }
    return false;
}

bool isHelperHost(std::wstring_view exeLower) {
    return exeLower == L"msedgewebview2.exe";
}

bool processCreationTime(DWORD pid, ULONGLONG& outTime) {
    Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return false;
    FILETIME create{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(h.get(), &create, &exit, &kernel, &user)) return false;
    ULARGE_INTEGER li{};
    li.LowPart = create.dwLowDateTime;
    li.HighPart = create.dwHighDateTime;
    outTime = li.QuadPart;
    return true;
}

struct ProcNodeInfo {
    DWORD parentPid = 0;
    std::wstring exeLower;
};

std::unordered_map<DWORD, ProcNodeInfo> snapshotProcesses() {
    std::unordered_map<DWORD, ProcNodeInfo> map;
    Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) return map;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snap.get(), &entry)) return map;
    do {
        map[entry.th32ProcessID] = {entry.th32ParentProcessID, toLowerWide(entry.szExeFile)};
    } while (Process32NextW(snap.get(), &entry));
    return map;
}

// Creation-time validated ancestor walk to find the true app root PID without climbing into launchers.
DWORD resolveVerifiedRootPid(DWORD pid, const std::unordered_map<DWORD, ProcNodeInfo>& procs,
    std::wstring& outResolvedExePath, std::wstring& outResolvedExeName) {
    auto it = procs.find(pid);
    if (it == procs.end()) return pid;

    const std::wstring startExe = it->second.exeLower;
    const bool startIsHelper = isHelperHost(startExe);
    DWORD bestPid = pid;
    ULONGLONG childCreate = 0;
    if (!processCreationTime(pid, childCreate)) return pid;

    DWORD cur = pid;
    for (int depth = 0; depth < 16; ++depth) {
        auto cit = procs.find(cur);
        if (cit == procs.end()) break;
        const DWORD parent = cit->second.parentPid;
        if (parent == 0 || parent == cur) break;
        auto pit = procs.find(parent);
        if (pit == procs.end()) break;
        if (isLauncherOrSystemHost(pit->second.exeLower)) break;

        ULONGLONG parentCreate = 0;
        if (!processCreationTime(parent, parentCreate) || parentCreate > childCreate) {
            break; // Guard against PID reuse
        }

        if (pit->second.exeLower == startExe) {
            bestPid = parent;
            childCreate = parentCreate;
            cur = parent;
            continue;
        }
        // Unwind WebView2 helper hosts one hop to their actual hosting app
        if (startIsHelper && !isHelperHost(pit->second.exeLower)) {
            bestPid = parent;
            Handle ph(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent));
            if (ph) {
                outResolvedExePath = processFullPath(ph.get());
                outResolvedExeName = processName(ph.get());
            }
            break;
        }
        break;
    }
    return bestPid;
}

WAVEFORMATEXTENSIBLE makeExtensibleFloat(WORD channels, unsigned rate, DWORD channelMask) {
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = channels;
    wf.Format.nSamplesPerSec = rate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = static_cast<WORD>(channels * sizeof(float));
    wf.Format.nAvgBytesPerSec = rate * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = channelMask;
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return wf;
}

DWORD extractChannelMask(const WAVEFORMATEX& format) {
    if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        format.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        return reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).dwChannelMask;
    }
    if (format.nChannels == 1) return SPEAKER_FRONT_CENTER;
    if (format.nChannels == 2) return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return 0;
}

class Activation final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
public:
    explicit Activation(Handle completionEvent) : done(std::move(completionEvent)) {}

    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        ComPtr<IUnknown> activated;
        HRESULT activationResult = E_FAIL;
        result = operation->GetActivateResult(&activationResult, &activated);
        if (SUCCEEDED(result)) result = activationResult;
        if (SUCCEEDED(result)) result = activated.As(&client);
        SetEvent(done.get());
        return S_OK;
    }

    Handle done;
    HRESULT result = E_FAIL;
    ComPtr<IAudioClient> client;
};

class NotificationClient final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    IMMNotificationClient, Microsoft::WRL::FtmBase> {
public:
    explicit NotificationClient(DeviceNotifier::Callback cb) : callback(std::move(cb)) {}

    STDMETHODIMP OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD) override {
        fire(pwstrDeviceId, L"state");
        return S_OK;
    }
    STDMETHODIMP OnDeviceAdded(LPCWSTR pwstrDeviceId) override {
        fire(pwstrDeviceId, L"added");
        return S_OK;
    }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR pwstrDeviceId) override {
        fire(pwstrDeviceId, L"removed");
        return S_OK;
    }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR pwstrDefaultDeviceId) override {
        fire(pwstrDefaultDeviceId, L"default");
        return S_OK;
    }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY) override {
        fire(pwstrDeviceId, L"property");
        return S_OK;
    }

private:
    void fire(LPCWSTR id, const wchar_t* kind) {
        if (callback) callback(id ? std::wstring(id) : std::wstring(), kind);
    }
    DeviceNotifier::Callback callback;
};

ComPtr<IMMDeviceCollection> devices(IMMDeviceEnumerator* enumerator, DWORD states, EDataFlow flow) {
    ComPtr<IMMDeviceCollection> collection;
    check(enumerator->EnumAudioEndpoints(flow, states, &collection),
        flow == eCapture ? L"Enumerate capture devices" : L"Enumerate playback devices");
    return collection;
}

std::wstring defaultEndpointId(IMMDeviceEnumerator* enumerator, EDataFlow flow) {
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(flow, eMultimedia, &device)) || !device) return {};
    LPWSTR rawId = nullptr;
    if (FAILED(device->GetId(&rawId)) || !rawId) return {};
    std::unique_ptr<wchar_t, TaskMemoryDeleter> id(rawId);
    return id.get();
}

std::wstring queryVersionString(const std::wstring& exePath, const wchar_t* field) {
    if (exePath.empty()) return {};
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(exePath.c_str(), &handle);
    if (!size) return {};
    std::vector<BYTE> buffer(size);
    if (!GetFileVersionInfoW(exePath.c_str(), 0, size, buffer.data())) return {};
    struct LangCodePage { WORD language; WORD codePage; };
    LangCodePage* translations = nullptr;
    UINT transBytes = 0;
    if (!VerQueryValueW(buffer.data(), L"\\VarFileInfo\\Translation",
            reinterpret_cast<void**>(&translations), &transBytes) || transBytes < sizeof(LangCodePage)) {
        return {};
    }
    wchar_t subBlock[128];
    swprintf_s(subBlock, L"\\StringFileInfo\\%04x%04x\\%s",
        translations[0].language, translations[0].codePage, field);
    LPWSTR value = nullptr;
    UINT chars = 0;
    if (VerQueryValueW(buffer.data(), subBlock, reinterpret_cast<void**>(&value), &chars) && value && chars > 1) {
        std::wstring result(value);
        while (!result.empty() && std::iswspace(result.back())) result.pop_back();
        while (!result.empty() && std::iswspace(result.front())) result.erase(result.begin());
        return result;
    }
    return {};
}
} // namespace

void check(HRESULT result, const wchar_t* action) {
    if (FAILED(result)) throw AudioError{action, result};
}

std::wstring describe(const AudioError& error) {
    wchar_t code[11];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(error.code));
    return std::wstring(error.action) + L" (" + code + L")";
}

std::wstring friendlyAudioError(HRESULT code, const wchar_t* action) {
    switch (code) {
    case AUDCLNT_E_DEVICE_INVALIDATED:
    case AUDCLNT_E_RESOURCES_INVALIDATED:
        return L"Audio device disconnected or changed format — waiting to reconnect.";
    case AUDCLNT_E_DEVICE_IN_USE:
        return L"Device is in exclusive use by another app — close it or pick another output.";
    case AUDCLNT_E_UNSUPPORTED_FORMAT:
        return L"Device format is unsupported for this route — check Windows Sound sample rate.";
    case AUDCLNT_E_SERVICE_NOT_RUNNING:
        return L"Windows Audio service stopped — waiting for it to resume.";
    case E_ACCESSDENIED:
        return L"Access denied capturing this process (it may be elevated or protected).";
    case HRESULT_FROM_WIN32(ERROR_TIMEOUT):
        return L"Timed out activating Windows audio stream — retrying automatically.";
    default:
        return describe(AudioError{action, code});
    }
}

bool endpointLost(HRESULT result) {
    return result == AUDCLNT_E_DEVICE_INVALIDATED || result == AUDCLNT_E_RESOURCES_INVALIDATED ||
        result == AUDCLNT_E_ENDPOINT_CREATE_FAILED || result == AUDCLNT_E_SERVICE_NOT_RUNNING ||
        result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || result == E_NOTFOUND;
}

bool isRetryableAudioError(HRESULT result) {
    if (endpointLost(result)) return true;
    return result == AUDCLNT_E_DEVICE_IN_USE ||
        result == HRESULT_FROM_WIN32(ERROR_TIMEOUT) ||
        result == AUDCLNT_E_CPUUSAGE_EXCEEDED ||
        result == AUDCLNT_E_OUT_OF_ORDER;
}

bool isFloatFormat(const WAVEFORMATEX& format) {
    if (format.wBitsPerSample != 32) return false;
    if (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        format.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto& ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format);
        return ext.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    }
    return false;
}

bool isVirtualEndpointName(std::wstring_view name) {
    return containsIgnoreCase(name, L"vb-audio") ||
        containsIgnoreCase(name, L"vb-cable") ||
        containsIgnoreCase(name, L"cable in") ||
        containsIgnoreCase(name, L"cable out") ||
        containsIgnoreCase(name, L"voicemeeter") ||
        containsIgnoreCase(name, L"virtual") ||
        containsIgnoreCase(name, L"omnibus") ||
        containsIgnoreCase(name, L"loopback");
}

Apartment::Apartment(DWORD coinit) {
    const HRESULT hr = CoInitializeEx(nullptr, coinit);
    if (hr == RPC_E_CHANGED_MODE) {
        initialized = false;
        return;
    }
    check(hr, L"Initialize COM");
    initialized = true;
}

Apartment::~Apartment() {
    if (initialized) CoUninitialize();
}

MmcssGuard::MmcssGuard(const wchar_t* taskName) {
    DWORD taskIndex = 0;
    taskHandle = AvSetMmThreadCharacteristicsW(taskName, &taskIndex);
    if (taskHandle) {
        AvSetMmThreadPriority(taskHandle, AVRT_PRIORITY_HIGH);
    }
}

MmcssGuard::~MmcssGuard() {
    if (taskHandle) AvRevertMmThreadCharacteristics(taskHandle);
}

Handle makeEvent(bool manual) {
    Handle event(CreateEventW(nullptr, manual, FALSE, nullptr));
    if (!event) check(HRESULT_FROM_WIN32(GetLastError()), L"Create event");
    return event;
}

ComPtr<IMMDeviceEnumerator> makeEnumerator() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
        L"Create Windows audio device enumerator");
    return enumerator;
}

Endpoint readEndpoint(IMMDevice* device, bool isCapture, const std::wstring& defaultId) {
    LPWSTR rawId = nullptr;
    check(device->GetId(&rawId), L"Read endpoint ID");
    std::unique_ptr<wchar_t, TaskMemoryDeleter> id(rawId);
    Endpoint endpoint;
    endpoint.id = id.get();
    endpoint.name = id.get();
    endpoint.isCapture = isCapture;
    endpoint.isDefault = !defaultId.empty() && endpoint.id == defaultId;
    check(device->GetState(&endpoint.state), L"Read endpoint state");
    ComPtr<IPropertyStore> properties;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
        PROPVARIANT property{};
        if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &property)) && property.vt == VT_LPWSTR) {
            endpoint.name = property.pwszVal;
        }
        PropVariantClear(&property);
        PROPVARIANT fmtProp{};
        if (SUCCEEDED(properties->GetValue(kPkeyAudioEngineDeviceFormat, &fmtProp)) &&
            fmtProp.vt == VT_BLOB && fmtProp.blob.cbSize >= sizeof(WAVEFORMATEX) && fmtProp.blob.pBlobData) {
            const auto* wf = reinterpret_cast<const WAVEFORMATEX*>(fmtProp.blob.pBlobData);
            if (wf->nChannels > 0) endpoint.channels = wf->nChannels;
            if (wf->nSamplesPerSec > 0) endpoint.sampleRate = wf->nSamplesPerSec;
        }
        PropVariantClear(&fmtProp);
    }
    endpoint.isVirtual = isVirtualEndpointName(endpoint.name);
    return endpoint;
}

std::vector<Endpoint> listEndpoints(IMMDeviceEnumerator* enumerator, DWORD states, EDataFlow flow) {
    const auto collection = devices(enumerator, states, flow);
    const auto defId = defaultEndpointId(enumerator, flow);
    UINT count = 0;
    check(collection->GetCount(&count), L"Count audio devices");
    std::vector<Endpoint> endpoints;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(collection->Item(index, &device))) {
            endpoints.push_back(readEndpoint(device.Get(), flow == eCapture, defId));
        }
    }
    return endpoints;
}

std::wstring processFullPath(HANDLE process) {
    wchar_t path[32768];
    DWORD length = ARRAYSIZE(path);
    if (!QueryFullProcessImageNameW(process, 0, path, &length)) return {};
    return std::wstring(path, length);
}

std::wstring processName(HANDLE process) {
    const auto full = processFullPath(process);
    if (full.empty()) return L"Unknown app";
    const auto slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? full : full.substr(slash + 1);
}

// Resilient identity key: strips Squirrel `app-1.2.3` and MSIX version folder segments so
// app updates keep matching the same identity key.
std::wstring normalizeAppIdentity(const std::wstring& exePath, const std::wstring& exeName) {
    if (exePath.empty()) return toLowerWide(exeName);
    std::wstring low = toLowerWide(exePath);
    std::wstring out;
    std::size_t pos = 0;
    while (pos < low.size()) {
        std::size_t sep = low.find_first_of(L"\\/", pos);
        std::wstring seg = (sep == std::wstring::npos) ? low.substr(pos) : low.substr(pos, sep - pos);
        // Strip Squirrel `app-1.0.xxxx` version directory
        if (seg.rfind(L"app-", 0) == 0 && seg.size() > 4 && std::iswdigit(seg[4])) {
            seg = L"app-*";
        }
        // Strip MSIX `Publisher.Name_1.2.3.4_x64__hash` version segment
        if (low.find(L"\\windowsapps\\") != std::wstring::npos && seg.find(L'_') != std::wstring::npos) {
            const auto firstUs = seg.find(L'_');
            const auto lastUs = seg.rfind(L"__");
            if (lastUs != std::wstring::npos && firstUs < lastUs) {
                seg = seg.substr(0, firstUs) + seg.substr(lastUs);
            }
        }
        if (!out.empty()) out.push_back(L'\\');
        out += seg;
        if (sep == std::wstring::npos) break;
        pos = sep + 1;
    }
    return out;
}

std::wstring friendlyAppName(const std::wstring& exePath, const std::wstring& fallbackExe,
    const std::wstring& sessionDisplayName) {
    if (!sessionDisplayName.empty() && sessionDisplayName[0] != L'@' &&
        sessionDisplayName.find(L"%windir%") == std::wstring::npos) {
        return sessionDisplayName;
    }
    if (!exePath.empty()) {
        auto desc = queryVersionString(exePath, L"FileDescription");
        if (!desc.empty() && desc.size() <= 40) return desc;
        auto prod = queryVersionString(exePath, L"ProductName");
        if (!prod.empty() && prod.size() <= 40) return prod;
    }
    std::wstring clean = fallbackExe;
    if (clean.size() > 4) {
        std::wstring tail = toLowerWide(clean.substr(clean.size() - 4));
        if (tail == L".exe") clean.resize(clean.size() - 4);
    }
    if (!clean.empty()) clean[0] = static_cast<wchar_t>(std::towupper(clean[0]));
    return clean.empty() ? L"Unknown app" : clean;
}

std::vector<Session> listSessions(IMMDeviceEnumerator* enumerator) {
    return SessionInventory{}.poll(enumerator, true);
}

struct SessionInventory::Cache {
    // Never call COM or touch control-thread objects in a notification.
    class Changes final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
        IAudioSessionNotification, Microsoft::WRL::FtmBase> {
    public:
        std::atomic<bool> dirty{true};
        STDMETHODIMP OnSessionCreated(IAudioSessionControl*) override {
            dirty.store(true, std::memory_order_release);
            return S_OK;
        }
    };
    struct Stream {
        ComPtr<IAudioSessionControl2> control;
        ComPtr<ISimpleAudioVolume> volume;
        ComPtr<IAudioMeterInformation> meter;
    };
    struct Device {
        Endpoint endpoint;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<Changes> changes;
        std::vector<Stream> streams;
        ULONGLONG rescanAt = 0;

        Device(Endpoint ep, ComPtr<IAudioSessionManager2> m)
            : endpoint(std::move(ep)), manager(std::move(m)), changes(Microsoft::WRL::Make<Changes>()) {
            if (changes && FAILED(manager->RegisterSessionNotification(changes.Get()))) changes.Reset();
        }
        ~Device() {
            if (changes) manager->UnregisterSessionNotification(changes.Get());
        }
        bool refresh(ULONGLONG now) {
            if (changes && !changes->dirty.exchange(false) && now < rescanAt) return true;
            ComPtr<IAudioSessionEnumerator> list;
            int count = 0;
            // GetCount also starts notifications. When registration failed,
            // keep the original 250 ms enumeration fallback.
            if (FAILED(manager->GetSessionEnumerator(&list)) || FAILED(list->GetCount(&count))) return false;
            streams.clear();
            for (int i = 0; i < count; ++i) {
                ComPtr<IAudioSessionControl> control;
                Stream stream;
                if (FAILED(list->GetSession(i, &control)) || FAILED(control.As(&stream.control))) continue;
                control.As(&stream.volume);
                control.As(&stream.meter);
                streams.push_back(std::move(stream));
            }
            rescanAt = now + 2000;
            return true;
        }
    };
    struct Identity {
        ULONGLONG created = 0, rootCreated = 0;
        Handle process, root;
        Session metadata;
        std::wstring display;

        bool stillRunning() const {
            return process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT &&
                (metadata.pid == metadata.rootPid ||
                 (root && WaitForSingleObject(root.get(), 0) == WAIT_TIMEOUT));
        }
    };
    std::vector<std::unique_ptr<Device>> devices;
    std::unordered_map<DWORD, Identity> identities;
    bool retry = true;
};

SessionInventory::SessionInventory() : cache(std::make_unique<Cache>()) {}
SessionInventory::~SessionInventory() = default;

std::vector<Session> SessionInventory::poll(IMMDeviceEnumerator* enumerator, bool refreshDevices) {
    if (refreshDevices || cache->retry) {
        const auto collection = devices(enumerator, DEVICE_STATE_ACTIVE, eRender);
        UINT count = 0;
        check(collection->GetCount(&count), L"Count playback devices");
        cache->devices.clear();
        cache->retry = false;
        for (UINT index = 0; index < count; ++index) {
            ComPtr<IMMDevice> device;
            ComPtr<IAudioSessionManager2> manager;
            if (FAILED(collection->Item(index, &device)) ||
                FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager))) {
                cache->retry = true;
                continue;
            }
            cache->devices.push_back(std::make_unique<Cache::Device>(readEndpoint(device.Get()), std::move(manager)));
        }
    }
    // Read live session values on every tick. Only resolve the process tree and
    // executable resources when an identity is new or its original root exited.
    std::unordered_map<DWORD, ProcNodeInfo> procs;
    std::vector<Session> sessions;
    const DWORD selfPid = GetCurrentProcessId();
    const auto now = GetTickCount64();
    for (const auto& device : cache->devices) {
        if (!device->refresh(now)) {
            cache->retry = true;
            continue;
        }
        const auto& endpoint = device->endpoint;
        for (const auto& [control, vol, meter] : device->streams) {
            AudioSessionState state;
            DWORD pid = 0;
            if (FAILED(control->GetState(&state))) {
                device->rescanAt = 0;
                continue;
            }
            if (state == AudioSessionStateExpired ||
                control->GetProcessId(&pid) != S_OK || pid == 0 || pid == selfPid) continue;
            LPWSTR rawDisplay = nullptr;
            std::wstring sessDisplay;
            if (SUCCEEDED(control->GetDisplayName(&rawDisplay)) && rawDisplay) {
                std::unique_ptr<wchar_t, TaskMemoryDeleter> disp(rawDisplay);
                sessDisplay = disp.get();
            }
            auto& entry = cache->identities[pid];
            auto& meta = entry.metadata;
            // A retained process handle follows the original lifetime even
            // when a numeric PID is reused. Fall back to creation times if
            // SYNCHRONIZE access is unavailable for either process.
            ULONGLONG created = 0, rootCreated = 0;
            if (!entry.stillRunning() &&
                (!processCreationTime(pid, created) || entry.created != created || !meta.pid ||
                 (meta.rootPid != pid && (!processCreationTime(meta.rootPid, rootCreated) ||
                                         rootCreated != entry.rootCreated)))) {
                Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
                const bool waitable = bool(process);
                if (!process) process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
                if (!process) continue;
                if (procs.empty()) procs = snapshotProcesses();
                meta.pid = pid;
                meta.exePath = processFullPath(process.get());
                meta.app = processName(process.get());
                meta.rootPid = resolveVerifiedRootPid(pid, procs, meta.exePath, meta.app);
                meta.identityKey = normalizeAppIdentity(meta.exePath, meta.app);
                meta.displayName.clear();
                entry.created = created;
                entry.rootCreated = 0;
                entry.process = waitable ? std::move(process) : Handle{};
                entry.root.reset();
                if (meta.rootPid != pid) {
                    entry.root.reset(OpenProcess(SYNCHRONIZE, FALSE, meta.rootPid));
                    processCreationTime(meta.rootPid, entry.rootCreated);
                }
            }
            if (entry.display != sessDisplay || meta.displayName.empty()) {
                meta.displayName = friendlyAppName(meta.exePath, meta.app, sessDisplay);
                entry.display = sessDisplay;
            }
            Session s = meta;
            s.endpoint = endpoint.name;
            s.endpointId = endpoint.id;
            s.active = (state == AudioSessionStateActive);

            if (vol) {
                BOOL m = FALSE;
                float v = 1.0f;
                if (SUCCEEDED(vol->GetMute(&m))) s.muted = (m != FALSE);
                if (SUCCEEDED(vol->GetMasterVolume(&v))) s.volume = v;
            }
            if (meter) {
                float pk = 0.0f;
                if (SUCCEEDED(meter->GetPeakValue(&pk))) s.peak = pk;
            }
            sessions.push_back(std::move(s));
        }
    }
    std::erase_if(cache->identities, [&](const auto& pair) {
        return std::none_of(sessions.begin(), sessions.end(), [&](const Session& s) { return s.pid == pair.first; });
    });
    return sessions;
}

bool setSessionMute(IMMDeviceEnumerator* enumerator, DWORD pid, const std::wstring& endpointId, bool mute) {
    bool changed = false;
    const auto collection = devices(enumerator, DEVICE_STATE_ACTIVE, eRender);
    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) return false;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessionList;
        if (FAILED(collection->Item(index, &device))) continue;
        const auto ep = readEndpoint(device.Get());
        if (!endpointId.empty() && ep.id != endpointId) continue;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) ||
            FAILED(manager->GetSessionEnumerator(&sessionList))) continue;
        int sessionCount = 0;
        if (FAILED(sessionList->GetCount(&sessionCount))) continue;
        for (int number = 0; number < sessionCount; ++number) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> control2;
            DWORD sPid = 0;
            if (FAILED(sessionList->GetSession(number, &control)) || FAILED(control.As(&control2)) ||
                control2->GetProcessId(&sPid) != S_OK || sPid != pid) continue;
            ComPtr<ISimpleAudioVolume> vol;
            if (SUCCEEDED(control.As(&vol))) {
                if (SUCCEEDED(vol->SetMute(mute ? TRUE : FALSE, nullptr))) changed = true;
            }
        }
    }
    return changed;
}

ComPtr<IMMDevice> openEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId) {
    ComPtr<IMMDevice> device;
    check(enumerator->GetDevice(endpointId.c_str(), &device), L"Find selected output");
    return device;
}

bool isEndpointActive(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId) {
    ComPtr<IMMDevice> device;
    const HRESULT result = enumerator->GetDevice(endpointId.c_str(), &device);
    if (endpointLost(result)) return false;
    check(result, L"Find selected output");
    DWORD state = 0;
    check(device->GetState(&state), L"Read selected output state");
    return state == DEVICE_STATE_ACTIVE;
}

WaveFormat getMixFormat(IAudioClient* client) {
    WAVEFORMATEX* format = nullptr;
    check(client->GetMixFormat(&format), L"Read output mix format");
    return WaveFormat(format);
}

ComPtr<IAudioClient> endpointClient(IMMDevice* device) {
    ComPtr<IAudioClient> client;
    check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), L"Activate endpoint audio client");
    return client;
}

static ComPtr<IAudioClient> activateLoopbackWithMode(DWORD pid, PROCESS_LOOPBACK_MODE mode, HANDLE stopEvent) {
    auto handler = Microsoft::WRL::Make<Activation>(makeEvent());
    if (!handler) check(E_OUTOFMEMORY, L"Allocate capture activation");
    AUDIOCLIENT_ACTIVATION_PARAMS parameters{};
    parameters.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    parameters.ProcessLoopbackParams.TargetProcessId = pid;
    parameters.ProcessLoopbackParams.ProcessLoopbackMode = mode;
    PROPVARIANT property{};
    property.vt = VT_BLOB;
    property.blob.cbSize = sizeof(parameters);
    property.blob.pBlobData = reinterpret_cast<BYTE*>(&parameters);
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    check(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
        &property, handler.Get(), &operation), L"Request process loopback");
    const HANDLE events[] = {stopEvent, handler->done.get()};
    switch (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 5000)) {
    case WAIT_OBJECT_0: return {};
    case WAIT_OBJECT_0 + 1:
        check(handler->result, L"Activate process loopback");
        return handler->client;
    case WAIT_TIMEOUT: check(HRESULT_FROM_WIN32(ERROR_TIMEOUT), L"Wait for process loopback"); break;
    default: check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for process loopback"); break;
    }
    return {};
}

ComPtr<IAudioClient> activateProcessCapture(DWORD pid, HANDLE stopEvent) {
    return activateLoopbackWithMode(pid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE, stopEvent);
}

ComPtr<IAudioClient> activateSystemLoopbackCapture(HANDLE stopEvent) {
    return activateLoopbackWithMode(GetCurrentProcessId(), PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE, stopEvent);
}

WAVEFORMATEX captureFormat() {
    constexpr WORD bytesPerFrame = 2 * sizeof(std::int16_t);
    return {WAVE_FORMAT_PCM, 2, sampleRate, sampleRate * bytesPerFrame, bytesPerFrame, 16, 0};
}

WAVEFORMATEX floatStereoFormat(unsigned rate) {
    constexpr WORD bytesPerFrame = sizeof(Stereo);
    return {WAVE_FORMAT_IEEE_FLOAT, 2, rate, rate * bytesPerFrame, bytesPerFrame, 32, 0};
}

bool isStereo(const WAVEFORMATEX& format, bool requireFloat) {
    if (format.nChannels != 2) return false;
    if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        if (format.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return false;
        const auto& extended = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format);
        if (extended.dwChannelMask != 0 && extended.dwChannelMask != (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT)) {
            return false;
        }
        return !requireFloat || (extended.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && format.wBitsPerSample == 32);
    }
    return !requireFloat || (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT && format.wBitsPerSample == 32);
}

DeviceNotifier::DeviceNotifier(IMMDeviceEnumerator* enumerator, Callback callback)
    : enumerator(enumerator) {
    client = Microsoft::WRL::Make<NotificationClient>(std::move(callback));
    if (this->enumerator && client) {
        this->enumerator->RegisterEndpointNotificationCallback(client.Get());
    }
}

DeviceNotifier::~DeviceNotifier() {
    if (enumerator && client) {
        enumerator->UnregisterEndpointNotificationCallback(client.Get());
    }
}

Renderer::Renderer(IMMDevice* device, unsigned requestedRate, REFERENCE_TIME duration, bool allowMultichannel)
    : client(endpointClient(device)), renderRate(requestedRate) {
    const auto mix = getMixFormat(client.Get());
    mixRate = mix->nSamplesPerSec;

    if (allowMultichannel) {
        const WORD ch = std::max<WORD>(1, mix->nChannels);
        const bool mixIsTargetFloat = isFloatFormat(*mix) && mix->nSamplesPerSec == requestedRate;
        HRESULT hr = E_FAIL;

        if (mixIsTargetFloat) {
            // Bit-transparent path: device already runs at requested 48 kHz IEEE float
            renderRate = mix->nSamplesPerSec;
            renderChannels = ch;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
                duration, 0, mix.get(), nullptr);
        } else {
            // Request 48 kHz IEEE float preserving device channel count & channel mask via WASAPI AUTOCONVERTPCM
            const DWORD mask = extractChannelMask(*mix);
            WAVEFORMATEXTENSIBLE ext = makeExtensibleFloat(ch, requestedRate, mask);
            renderRate = requestedRate;
            renderChannels = ch;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | AUDCLNT_STREAMFLAGS_NOPERSIST,
                duration, 0, reinterpret_cast<const WAVEFORMATEX*>(&ext), nullptr);

            if (FAILED(hr) && isFloatFormat(*mix)) {
                // WASAPI requires a fresh IAudioClient after a failed Initialize call
                client = endpointClient(device);
                renderRate = mix->nSamplesPerSec;
                renderChannels = ch;
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
                    duration, 0, mix.get(), nullptr);
            }
        }
        check(hr, L"Initialize selected output");
    } else {
        if (!isStereo(*mix)) {
            check(AUDCLNT_E_UNSUPPORTED_FORMAT, L"Select an output with a stereo Windows mix format");
        }
        renderChannels = 2;
        const WAVEFORMATEX format = floatStereoFormat(renderRate);
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
            AUDCLNT_STREAMFLAGS_NOPERSIST, duration, 0, &format, nullptr), L"Initialize selected output");
    }

    check(client->SetEventHandle(event.get()), L"Set output event");
    check(client->GetBufferSize(&bufferFrames), L"Read output buffer size");
    client->GetStreamLatency(&streamLatency);
    check(client->GetService(IID_PPV_ARGS(&render)), L"Get output buffer service");
}

Renderer::~Renderer() {
    if (client) client->Stop();
}

void Renderer::start() {
    BYTE* data = nullptr;
    check(render->GetBuffer(bufferFrames, &data), L"Prime output buffer");
    check(render->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT), L"Prime output with silence");
    check(client->Start(), L"Start selected output");
}

UINT32 Renderer::available() const {
    UINT32 padding = 0;
    check(client->GetCurrentPadding(&padding), L"Read output buffer padding");
    if (padding > bufferFrames) check(E_UNEXPECTED, L"Validate output buffer padding");
    return bufferFrames - padding;
}

CaptureDevice::CaptureDevice(IMMDevice* device, unsigned targetRate)
    : client(endpointClient(device)), rate(targetRate) {
    const auto mix = getMixFormat(client.Get());
    const WORD ch = std::max<WORD>(1, mix->nChannels);
    const bool mixIsTargetFloat = isFloatFormat(*mix) && mix->nSamplesPerSec == targetRate;
    HRESULT hr = E_FAIL;

    if (mixIsTargetFloat) {
        channels = ch;
        rate = mix->nSamplesPerSec;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            lowLatencyRenderDuration, 0, mix.get(), nullptr);
    } else {
        const DWORD mask = extractChannelMask(*mix);
        WAVEFORMATEXTENSIBLE ext = makeExtensibleFloat(ch, targetRate, mask);
        channels = ch;
        rate = targetRate;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            lowLatencyRenderDuration, 0, reinterpret_cast<const WAVEFORMATEX*>(&ext), nullptr);

        if (FAILED(hr) && isFloatFormat(*mix)) {
            // Fresh IAudioClient for native mix fallback
            client = endpointClient(device);
            channels = ch;
            rate = mix->nSamplesPerSec;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                lowLatencyRenderDuration, 0, mix.get(), nullptr);
        }
    }
    check(hr, L"Initialize capture device");
    check(client->SetEventHandle(event.get()), L"Set capture event");
    check(client->GetBufferSize(&bufferFrames), L"Read capture buffer size");
    check(client->GetService(IID_PPV_ARGS(&capture)), L"Get capture buffer service");
}

CaptureDevice::~CaptureDevice() {
    if (client) client->Stop();
}

void CaptureDevice::start() {
    check(client->Start(), L"Start capture device");
}

unsigned parseNumber(std::wstring_view value) {
    if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        check(E_INVALIDARG, L"Expected a positive integer");
    }
    const std::wstring number(value);
    errno = 0;
    const unsigned long result = wcstoul(number.c_str(), nullptr, 10);
    if (errno || result == 0 || result > std::numeric_limits<unsigned>::max()) {
        check(E_INVALIDARG, L"Expected a positive integer");
    }
    return static_cast<unsigned>(result);
}
}
