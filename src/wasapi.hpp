#pragma once

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace free_route {
using Microsoft::WRL::ComPtr;
constexpr unsigned sampleRate = 44100;
constexpr REFERENCE_TIME renderDuration = 300'000; // 30 ms, in 100 ns units

struct Stereo {
    float left;
    float right;
};

struct AudioError {
    const wchar_t* action;
    HRESULT code;
};

void check(HRESULT result, const wchar_t* action);
std::wstring describe(const AudioError& error);
bool endpointLost(HRESULT result);

class Apartment {
public:
    Apartment();
    ~Apartment();
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
};

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;
Handle makeEvent(bool manual = false);

struct TaskMemoryDeleter {
    void operator()(void* memory) const { CoTaskMemFree(memory); }
};
using WaveFormat = std::unique_ptr<WAVEFORMATEX, TaskMemoryDeleter>;

struct Endpoint {
    std::wstring id;
    std::wstring name;
    DWORD state;
};

struct Session {
    DWORD pid;
    std::wstring app;
    std::wstring endpoint;
    bool active;
    std::wstring endpointId;
};

ComPtr<IMMDeviceEnumerator> makeEnumerator();
Endpoint readEndpoint(IMMDevice* device);
std::vector<Endpoint> listEndpoints(IMMDeviceEnumerator* enumerator, DWORD states);
std::vector<Session> listSessions(IMMDeviceEnumerator* enumerator);
std::wstring processName(HANDLE process);
ComPtr<IMMDevice> openEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId);
bool isEndpointActive(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId);
WaveFormat getMixFormat(IAudioClient* client);
ComPtr<IAudioClient> endpointClient(IMMDevice* device);
ComPtr<IAudioClient> activateProcessCapture(DWORD pid, HANDLE stopEvent);
WAVEFORMATEX captureFormat();
bool isStereo(const WAVEFORMATEX& format, bool requireFloat = false);
unsigned parseNumber(std::wstring_view value);

class Renderer {
public:
    explicit Renderer(IMMDevice* device);
    ~Renderer();
    void start();
    UINT32 available() const;

    Handle event = makeEvent();
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 bufferFrames = 0;
    DWORD mixRate = 0;
};
}
