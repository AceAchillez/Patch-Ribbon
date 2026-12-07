#include "wasapi.hpp"

#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cerrno>
#include <cwchar>
#include <cwctype>
#include <limits>

namespace patch_ribbon {
namespace {
constexpr PROPERTYKEY kPkeyAudioEngineDeviceFormat = {
    {0xf19f064d, 0x082c, 0x4e27, {0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c}},
    0
};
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
}

void check(HRESULT result, const wchar_t* action) {
    if (FAILED(result)) throw AudioError{action, result};
}

std::wstring describe(const AudioError& error) {
    wchar_t code[11];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(error.code));
    return std::wstring(error.action) + L" (" + code + L")";
}

bool endpointLost(HRESULT result) {
    return result == AUDCLNT_E_DEVICE_INVALIDATED || result == AUDCLNT_E_RESOURCES_INVALIDATED ||
        result == AUDCLNT_E_ENDPOINT_CREATE_FAILED || result == AUDCLNT_E_SERVICE_NOT_RUNNING ||
        result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || result == E_NOTFOUND;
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
        std::wstring tail = clean.substr(clean.size() - 4);
        std::transform(tail.begin(), tail.end(), tail.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        if (tail == L".exe") clean.resize(clean.size() - 4);
    }
    if (!clean.empty()) clean[0] = static_cast<wchar_t>(std::towupper(clean[0]));
    return clean.empty() ? L"Unknown app" : clean;
}

std::vector<Session> listSessions(IMMDeviceEnumerator* enumerator) {
    const auto collection = devices(enumerator, DEVICE_STATE_ACTIVE, eRender);
    UINT count = 0;
    check(collection->GetCount(&count), L"Count playback devices");
    std::vector<Session> sessions;
    const DWORD selfPid = GetCurrentProcessId();
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessionList;
        if (FAILED(collection->Item(index, &device)) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) ||
            FAILED(manager->GetSessionEnumerator(&sessionList))) continue;
        const auto endpoint = readEndpoint(device.Get());
        int sessionCount = 0;
        if (FAILED(sessionList->GetCount(&sessionCount))) continue;
        for (int number = 0; number < sessionCount; ++number) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> control2;
            AudioSessionState state;
            DWORD pid = 0;
            if (FAILED(sessionList->GetSession(number, &control)) || FAILED(control.As(&control2)) ||
                FAILED(control->GetState(&state)) || state == AudioSessionStateExpired ||
                control2->GetProcessId(&pid) != S_OK || pid == 0 || pid == selfPid) continue;
            Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            if (!process) continue;
            Session s;
            s.pid = pid;
            s.exePath = processFullPath(process.get());
            s.app = processName(process.get());
            s.endpoint = endpoint.name;
            s.endpointId = endpoint.id;
            s.active = (state == AudioSessionStateActive);

            LPWSTR rawDisplay = nullptr;
            std::wstring sessDisplay;
            if (SUCCEEDED(control->GetDisplayName(&rawDisplay)) && rawDisplay) {
                std::unique_ptr<wchar_t, TaskMemoryDeleter> disp(rawDisplay);
                sessDisplay = disp.get();
            }
            s.displayName = friendlyAppName(s.exePath, s.app, sessDisplay);

            ComPtr<ISimpleAudioVolume> vol;
            if (SUCCEEDED(control.As(&vol))) {
                BOOL m = FALSE;
                float v = 1.0f;
                if (SUCCEEDED(vol->GetMute(&m))) s.muted = (m != FALSE);
                if (SUCCEEDED(vol->GetMasterVolume(&v))) s.volume = v;
            }
            ComPtr<IAudioMeterInformation> meter;
            if (SUCCEEDED(control.As(&meter))) {
                float pk = 0.0f;
                if (SUCCEEDED(meter->GetPeakValue(&pk))) s.peak = pk;
            }
            sessions.push_back(std::move(s));
        }
    }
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

ComPtr<IAudioClient> activateProcessCapture(DWORD pid, HANDLE stopEvent) {
    auto handler = Microsoft::WRL::Make<Activation>(makeEvent());
    if (!handler) check(E_OUTOFMEMORY, L"Allocate capture activation");
    AUDIOCLIENT_ACTIVATION_PARAMS parameters{};
    parameters.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    parameters.ProcessLoopbackParams.TargetProcessId = pid;
    parameters.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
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
    if (allowMultichannel && mix->nChannels > 2 && mix->wBitsPerSample == 32) {
        renderRate = mix->nSamplesPerSec;
        renderChannels = mix->nChannels;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            duration, 0, mix.get(), nullptr), L"Initialize multichannel output");
    } else {
        if (!allowMultichannel && !isStereo(*mix)) {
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
    const WORD desiredChannels = mix->nChannels >= 2 ? 2 : 1;
    const WORD bytesPerFrame = desiredChannels * sizeof(float);
    WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, desiredChannels, targetRate,
        targetRate * bytesPerFrame, bytesPerFrame, 32, 0};
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        lowLatencyRenderDuration, 0, &format, nullptr);
    if (SUCCEEDED(hr)) {
        channels = desiredChannels;
        rate = targetRate;
    } else {
        channels = mix->nChannels;
        rate = mix->nSamplesPerSec;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            lowLatencyRenderDuration, 0, mix.get(), nullptr), L"Initialize capture device");
    }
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
