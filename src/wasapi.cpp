#include "wasapi.hpp"

#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <wrl/implements.h>

#include <cerrno>
#include <cwchar>
#include <limits>

namespace free_route {
namespace {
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

ComPtr<IMMDeviceCollection> devices(IMMDeviceEnumerator* enumerator, DWORD states) {
    ComPtr<IMMDeviceCollection> collection;
    check(enumerator->EnumAudioEndpoints(eRender, states, &collection), L"Enumerate playback devices");
    return collection;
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

Apartment::Apartment() {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), L"Initialize COM");
}

Apartment::~Apartment() { CoUninitialize(); }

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

Endpoint readEndpoint(IMMDevice* device) {
    LPWSTR rawId = nullptr;
    check(device->GetId(&rawId), L"Read endpoint ID");
    std::unique_ptr<wchar_t, TaskMemoryDeleter> id(rawId);
    Endpoint endpoint{id.get(), id.get(), 0};
    check(device->GetState(&endpoint.state), L"Read endpoint state");
    ComPtr<IPropertyStore> properties;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
        PROPVARIANT property{};
        if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &property)) && property.vt == VT_LPWSTR) {
            endpoint.name = property.pwszVal;
        }
        PropVariantClear(&property);
    }
    return endpoint;
}

std::vector<Endpoint> listEndpoints(IMMDeviceEnumerator* enumerator, DWORD states) {
    const auto collection = devices(enumerator, states);
    UINT count = 0;
    check(collection->GetCount(&count), L"Count playback devices");
    std::vector<Endpoint> endpoints;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(collection->Item(index, &device))) endpoints.push_back(readEndpoint(device.Get()));
    }
    return endpoints;
}

std::wstring processName(HANDLE process) {
    wchar_t path[32768];
    DWORD length = ARRAYSIZE(path);
    if (!QueryFullProcessImageNameW(process, 0, path, &length)) return L"Unknown app";
    const std::wstring_view fullPath(path, length);
    return std::wstring(fullPath.substr(fullPath.find_last_of(L"\\/") + 1));
}

std::vector<Session> listSessions(IMMDeviceEnumerator* enumerator) {
    const auto collection = devices(enumerator, DEVICE_STATE_ACTIVE);
    UINT count = 0;
    check(collection->GetCount(&count), L"Count playback devices");
    std::vector<Session> sessions;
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
                control2->GetProcessId(&pid) != S_OK || pid == 0) continue;
            Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            if (process) sessions.push_back({pid, processName(process.get()), endpoint.name,
                state == AudioSessionStateActive, endpoint.id});
        }
    }
    return sessions;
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

Renderer::Renderer(IMMDevice* device) : client(endpointClient(device)) {
    const auto mix = getMixFormat(client.Get());
    if (!isStereo(*mix)) check(AUDCLNT_E_UNSUPPORTED_FORMAT, L"Select an output with a stereo Windows mix format");
    mixRate = mix->nSamplesPerSec;
    constexpr WORD bytesPerFrame = sizeof(Stereo);
    const WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, sampleRate,
        sampleRate * bytesPerFrame, bytesPerFrame, 32, 0};
    check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
        AUDCLNT_STREAMFLAGS_NOPERSIST, renderDuration, 0, &format, nullptr), L"Initialize selected output");
    check(client->SetEventHandle(event.get()), L"Set output event");
    check(client->GetBufferSize(&bufferFrames), L"Read output buffer size");
    check(client->GetService(IID_PPV_ARGS(&render)), L"Get output buffer service");
}

Renderer::~Renderer() { client->Stop(); }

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
