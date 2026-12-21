#pragma once

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace patch_ribbon {
using Microsoft::WRL::ComPtr;
constexpr unsigned sampleRate = 44100;             // Legacy console/signal test default
constexpr unsigned engineSampleRate = 48000;       // Native studio rate for multi-route engine
constexpr REFERENCE_TIME renderDuration = 300'000; // 30 ms, in 100 ns units
constexpr REFERENCE_TIME lowLatencyRenderDuration = 100'000; // 10 ms, in 100 ns units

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
std::wstring friendlyAudioError(HRESULT code, const wchar_t* action);
bool endpointLost(HRESULT result);
bool isRetryableAudioError(HRESULT result);
bool isFloatFormat(const WAVEFORMATEX& format);
bool isPatchRibbonCableName(std::wstring_view name);
bool isVirtualEndpointName(std::wstring_view name);

enum class PcmSampleKind {
    Unknown = 0,
    Float32,
    Pcm16,
    Pcm24Packed,
    Pcm24In32,
    Pcm32,
    Pcm8
};

struct WaveFormatInfo {
    PcmSampleKind kind = PcmSampleKind::Unknown;
    unsigned channels = 0;
    unsigned sampleRate = 0;
    unsigned containerBits = 0;
    unsigned validBits = 0;
    unsigned blockAlign = 0;
    bool isFloat = false;
};

WaveFormatInfo classifyWaveFormat(const WAVEFORMATEX& format, std::size_t formatBytes = sizeof(WAVEFORMATEXTENSIBLE));
void decodePcmToFloat(PcmSampleKind kind, const BYTE* src, std::size_t frames, unsigned channels, unsigned blockAlign, float* dst);
void encodeFloatToPcm(PcmSampleKind kind, const float* src, std::size_t frames, unsigned channels, unsigned blockAlign, BYTE* dst);

class Apartment {
public:
    explicit Apartment(DWORD coinit = COINIT_MULTITHREADED);
    ~Apartment();
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
private:
    bool initialized = false;
};

class MmcssGuard {
public:
    explicit MmcssGuard(const wchar_t* taskName = L"Pro Audio");
    ~MmcssGuard();
    MmcssGuard(const MmcssGuard&) = delete;
    MmcssGuard& operator=(const MmcssGuard&) = delete;
    bool active() const { return taskHandle != nullptr; }
private:
    HANDLE taskHandle = nullptr;
};

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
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
    DWORD state = 0;
    bool isCapture = false;
    bool isDefault = false;
    bool isVirtual = false;
    bool isPatchRibbonCable = false;
    bool isFloat = true;
    unsigned channels = 2;
    unsigned sampleRate = 48000;
    unsigned bitDepth = 32;
};

struct Session {
    DWORD pid = 0;
    DWORD rootPid = 0;
    std::wstring app;
    std::wstring endpoint;
    bool active = false;
    std::wstring endpointId;
    std::wstring displayName;
    std::wstring exePath;
    std::wstring identityKey;
    bool muted = false;
    float volume = 1.0f;
    float peak = 0.0f;
};

ComPtr<IMMDeviceEnumerator> makeEnumerator();
Endpoint readEndpoint(IMMDevice* device, bool isCapture = false, const std::wstring& defaultId = {});
std::vector<Endpoint> listEndpoints(IMMDeviceEnumerator* enumerator, DWORD states, EDataFlow flow = eRender);
std::vector<Session> listSessions(IMMDeviceEnumerator* enumerator);

// Owned by the control thread and destroyed before its COM apartment.
class SessionInventory {
public:
    SessionInventory();
    ~SessionInventory();
    std::vector<Session> poll(IMMDeviceEnumerator* enumerator, bool refreshDevices);
private:
    struct Cache;
    std::unique_ptr<Cache> cache;
};
bool setSessionMute(IMMDeviceEnumerator* enumerator, DWORD pid, const std::wstring& endpointId, bool mute);
std::wstring processName(HANDLE process);
std::wstring processFullPath(HANDLE process);
std::wstring normalizeAppIdentity(const std::wstring& exePath, const std::wstring& exeName);
std::wstring friendlyAppName(const std::wstring& exePath, const std::wstring& fallbackExe, const std::wstring& sessionDisplayName);
ComPtr<IMMDevice> openEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId);
bool isEndpointActive(IMMDeviceEnumerator* enumerator, const std::wstring& endpointId);
WaveFormat getMixFormat(IAudioClient* client);
ComPtr<IAudioClient> endpointClient(IMMDevice* device);
ComPtr<IAudioClient> activateProcessCapture(DWORD pid, HANDLE stopEvent);
ComPtr<IAudioClient> activateSystemLoopbackCapture(HANDLE stopEvent);
WAVEFORMATEX captureFormat();
WAVEFORMATEX floatStereoFormat(unsigned rate = engineSampleRate);
bool isStereo(const WAVEFORMATEX& format, bool requireFloat = false);
unsigned parseNumber(std::wstring_view value);

class DeviceNotifier {
public:
    using Callback = std::function<void(const std::wstring& endpointId, const wchar_t* kind)>;
    DeviceNotifier(IMMDeviceEnumerator* enumerator, Callback callback);
    ~DeviceNotifier();
    DeviceNotifier(const DeviceNotifier&) = delete;
    DeviceNotifier& operator=(const DeviceNotifier&) = delete;

private:
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMNotificationClient> client;
};

class Renderer {
public:
    explicit Renderer(IMMDevice* device, unsigned requestedRate = sampleRate, REFERENCE_TIME duration = renderDuration, bool allowMultichannel = false);
    ~Renderer();
    void start();
    UINT32 available() const;
    void writeFloatFrames(BYTE* dst, const float* interleavedFloat, UINT32 frames) const;

    Handle event = makeEvent();
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;   // null when the endpoint offers none
    UINT64 clockFrequency = 0;   // units of clock position per second
    UINT32 bufferFrames = 0;
    DWORD mixRate = 0;
    unsigned renderRate = sampleRate;
    unsigned renderChannels = 2;
    unsigned renderBitDepth = 32;
    unsigned bytesPerFrame = sizeof(Stereo);
    PcmSampleKind sampleKind = PcmSampleKind::Float32;
    REFERENCE_TIME streamLatency = 0;
};

class CaptureDevice {
public:
    explicit CaptureDevice(IMMDevice* device, unsigned targetRate = engineSampleRate);
    ~CaptureDevice();
    void start();
    void decodeToFloat(const BYTE* src, UINT32 frames, float* outInterleaved) const;

    Handle event = makeEvent();
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    UINT32 bufferFrames = 0;
    unsigned channels = 2;
    unsigned rate = engineSampleRate;
    unsigned bitDepth = 32;
    unsigned bytesPerFrame = sizeof(Stereo);
    PcmSampleKind sampleKind = PcmSampleKind::Float32;
};
}
