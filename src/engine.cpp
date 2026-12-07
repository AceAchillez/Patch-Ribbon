#include "engine.hpp"

#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <fstream>

namespace patch_ribbon {
namespace {

constexpr std::size_t kRingSize = 8192; // power of two
constexpr std::size_t kRingMask = kRingSize - 1;
constexpr std::size_t kTargetPrefill = 768;   // ~16 ms at 48 kHz
constexpr std::size_t kDriftHighMark = 2048;  // ~42 ms gentle trim threshold
constexpr std::size_t kHardOverrunMark = 6144;

inline float dbToLinear(float db) {
    if (db <= -60.0f) return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

inline float softLimit(float x) {
    const float ax = std::abs(x);
    if (ax <= 0.98f) return x;
    return (x > 0.0f ? 1.0f : -1.0f) * (0.98f + 0.02f * std::tanh((ax - 0.98f) / 0.02f));
}

bool equalsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

bool includesRouterProcess(DWORD source) {
    DWORD pid = GetCurrentProcessId();
    if (source == pid) return true;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) return false;
    for (unsigned depth = 0; pid && depth < 64; ++depth) {
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(snapshot.get(), &entry)) break;
        while (entry.th32ProcessID != pid) {
            if (!Process32NextW(snapshot.get(), &entry)) return false;
        }
        pid = entry.th32ParentProcessID;
        if (pid == source) return true;
    }
    return false;
}

struct AtomicMeter {
    std::atomic<float> peakL{0.0f};
    std::atomic<float> peakR{0.0f};
    std::atomic<float> rmsL{0.0f};
    std::atomic<float> rmsR{0.0f};

    static void raise(std::atomic<float>& slot, float v) {
        float cur = slot.load(std::memory_order_relaxed);
        while (v > cur && !slot.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
    }

    void report(float pL, float pR, float rL, float rR) {
        raise(peakL, pL);
        raise(peakR, pR);
        rmsL.store(rL, std::memory_order_relaxed);
        rmsR.store(rR, std::memory_order_relaxed);
    }

    struct Reading { float peakL, peakR, rmsL, rmsR; };
    Reading take() {
        return {
            peakL.exchange(0.0f, std::memory_order_relaxed),
            peakR.exchange(0.0f, std::memory_order_relaxed),
            rmsL.load(std::memory_order_relaxed),
            rmsR.load(std::memory_order_relaxed)
        };
    }

    void clear() {
        peakL.store(0.0f, std::memory_order_relaxed);
        peakR.store(0.0f, std::memory_order_relaxed);
        rmsL.store(0.0f, std::memory_order_relaxed);
        rmsR.store(0.0f, std::memory_order_relaxed);
    }
};

// Lock-free SPSC stereo ring buffer with adaptive clock-drift trim
class StereoRing {
public:
    void reset() {
        readPos.store(writePos.load(std::memory_order_acquire), std::memory_order_release);
        primed.store(false, std::memory_order_release);
    }

    void push(const Stereo* frames, UINT32 count, std::atomic<unsigned>& overruns) {
        if (!count) return;
        const std::size_t w = writePos.load(std::memory_order_relaxed);
        const std::size_t r = readPos.load(std::memory_order_acquire);
        const std::size_t used = w - r;
        if (used + count > kRingSize - 1) {
            // Advance read cursor softly to keep recent audio instead of wiping to silence
            const std::size_t newR = (w + count) - kTargetPrefill;
            readPos.store(newR, std::memory_order_release);
            ++overruns;
        }
        std::size_t pos = w;
        if (frames) {
            for (UINT32 i = 0; i < count; ++i) {
                buffer[pos & kRingMask] = frames[i];
                ++pos;
            }
        } else {
            for (UINT32 i = 0; i < count; ++i) {
                buffer[pos & kRingMask] = Stereo{0.0f, 0.0f};
                ++pos;
            }
        }
        writePos.store(pos, std::memory_order_release);
    }

    bool pop(Stereo* out, UINT32 count, std::atomic<unsigned>& underruns) {
        std::size_t r = readPos.load(std::memory_order_relaxed);
        const std::size_t w = writePos.load(std::memory_order_acquire);
        std::size_t avail = w - r;

        if (!primed.load(std::memory_order_relaxed)) {
            if (avail < std::max<std::size_t>(kTargetPrefill, count)) {
                std::fill(out, out + count, Stereo{0.0f, 0.0f});
                return false;
            }
            primed.store(true, std::memory_order_relaxed);
        }

        // Gentle clock-drift correction: trim 1 frame if drifting high
        if (avail > kHardOverrunMark) {
            r = w - kTargetPrefill;
            avail = w - r;
        } else if (avail > kDriftHighMark && avail > count + 2) {
            ++r;
            --avail;
        }

        const std::size_t take = std::min<std::size_t>(avail, count);
        for (std::size_t i = 0; i < take; ++i) {
            out[i] = buffer[(r + i) & kRingMask];
        }
        readPos.store(r + take, std::memory_order_release);

        if (take < count) {
            std::fill(out + take, out + count, Stereo{0.0f, 0.0f});
            primed.store(false, std::memory_order_relaxed);
            ++underruns;
        }
        return take > 0;
    }

private:
    std::array<Stereo, kRingSize> buffer{};
    std::atomic<std::size_t> readPos{0};
    std::atomic<std::size_t> writePos{0};
    std::atomic<bool> primed{false};
};

std::string base64Encode(const BYTE* data, std::size_t len) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const unsigned v = (static_cast<unsigned>(data[i]) << 16) |
            ((i + 1 < len ? static_cast<unsigned>(data[i + 1]) : 0u) << 8) |
            (i + 2 < len ? static_cast<unsigned>(data[i + 2]) : 0u);
        out.push_back(kTable[(v >> 18) & 63]);
        out.push_back(kTable[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kTable[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kTable[v & 63] : '=');
    }
    return out;
}

bool findPngEncoderClsid(CLSID* outClsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (!size) return false;
    std::vector<BYTE> buf(size);
    auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, encoders) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (encoders[i].MimeType && std::wstring_view(encoders[i].MimeType) == L"image/png") {
            *outClsid = encoders[i].Clsid;
            return true;
        }
    }
    return false;
}

class GdiPlusSession {
public:
    GdiPlusSession() {
        Gdiplus::GdiplusStartupInput input;
        ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
    }
    ~GdiPlusSession() {
        if (ok) Gdiplus::GdiplusShutdown(token);
    }
    bool ok = false;
private:
    ULONG_PTR token = 0;
};

Json routeConfigToJson(const RouteConfig& r) {
    Json j = Json::object();
    j["id"] = r.id;
    j["sourceKind"] = r.sourceKind == SourceKind::App ? "app" : "capture";
    j["sourcePid"] = r.sourcePid;
    j["sourceExe"] = r.sourceExe;
    j["sourceName"] = r.sourceName;
    j["sourceEndpointId"] = r.sourceEndpointId;
    j["destEndpointId"] = r.destEndpointId;
    j["destName"] = r.destName;
    j["gainDb"] = r.gainDb;
    j["muted"] = r.muted;
    j["solo"] = r.solo;
    j["swapLR"] = r.swapLR;
    j["mono"] = r.mono;
    j["enabled"] = r.enabled;
    j["destChL"] = r.destChL;
    j["destChR"] = r.destChR;
    return j;
}

RouteConfig routeConfigFromJson(const Json& j) {
    RouteConfig r;
    if (const auto* v = j.find("id")) r.id = v->asString();
    if (const auto* v = j.find("sourceKind")) r.sourceKind = (v->asString() == "capture") ? SourceKind::CaptureDevice : SourceKind::App;
    if (const auto* v = j.find("sourcePid")) r.sourcePid = static_cast<DWORD>(v->asUint());
    if (const auto* v = j.find("sourceExe")) r.sourceExe = v->asWide();
    if (const auto* v = j.find("sourceName")) r.sourceName = v->asWide();
    if (const auto* v = j.find("sourceEndpointId")) r.sourceEndpointId = v->asWide();
    if (const auto* v = j.find("destEndpointId")) r.destEndpointId = v->asWide();
    if (const auto* v = j.find("destName")) r.destName = v->asWide();
    if (const auto* v = j.find("gainDb")) r.gainDb = std::clamp(static_cast<float>(v->asDouble(0.0)), -60.0f, 12.0f);
    if (const auto* v = j.find("muted")) r.muted = v->asBool();
    if (const auto* v = j.find("solo")) r.solo = v->asBool();
    if (const auto* v = j.find("swapLR")) r.swapLR = v->asBool();
    if (const auto* v = j.find("mono")) r.mono = v->asBool();
    if (const auto* v = j.find("enabled")) r.enabled = v->asBool(true);
    if (const auto* v = j.find("destChL")) r.destChL = v->asUint(0);
    if (const auto* v = j.find("destChR")) r.destChR = v->asUint(1);
    return r;
}

} // namespace

struct RoutingEngine::RouteFeed {
    std::string routeId;
    StereoRing ring;
    AtomicMeter inputMeter;
    AtomicMeter outputMeter;

    std::atomic<float> gainDb{0.0f};
    std::atomic<bool> muted{false};
    std::atomic<bool> solo{false};
    std::atomic<bool> swapLR{false};
    std::atomic<bool> mono{false};
    std::atomic<bool> enabled{true};
    std::atomic<unsigned> destChL{0};
    std::atomic<unsigned> destChR{1};

    std::atomic<bool> clipped{false};
    std::atomic<unsigned> underruns{0};
    std::atomic<unsigned> overruns{0};
    std::atomic<unsigned> discontinuities{0};

    // Audio-thread local gain ramp state (touched only by DestNode render thread)
    float currentLinearGain = 0.0f;

    // Live status from source & dest nodes
    std::atomic<int> sourceState{static_cast<int>(RouteState::Idle)};
    std::atomic<int> destState{static_cast<int>(RouteState::Idle)};
    std::atomic<unsigned> sampleRate{engineSampleRate};
    std::atomic<unsigned> bufferFrames{0};
    std::atomic<float> latencyMs{0.0f};

    std::mutex reasonMutex;
    std::wstring sourceReason;
    std::wstring destReason;

    void setSourceStatus(RouteState s, std::wstring reason = {}) {
        sourceState.store(static_cast<int>(s), std::memory_order_release);
        std::lock_guard lock(reasonMutex);
        sourceReason = std::move(reason);
    }

    void setDestStatus(RouteState s, std::wstring reason = {}) {
        destState.store(static_cast<int>(s), std::memory_order_release);
        std::lock_guard lock(reasonMutex);
        destReason = std::move(reason);
    }
};

struct RoutingEngine::SourceNode {
    std::string key;
    SourceKind kind = SourceKind::App;
    DWORD pid = 0;
    std::wstring captureEndpointId;
    HANDLE wakeControl = nullptr;

    Handle stopEvent = makeEvent(true);
    std::atomic<bool> exited{false};
    std::atomic<bool> invalidated{false};

    std::mutex feedsMutex;
    std::vector<std::shared_ptr<RouteFeed>> feeds;
    std::thread worker;

    SourceNode(std::string key, SourceKind kind, DWORD pid, std::wstring captureEndpointId, HANDLE wakeControl)
        : key(std::move(key)), kind(kind), pid(pid), captureEndpointId(std::move(captureEndpointId)),
          wakeControl(wakeControl) {
        worker = std::thread([this] { run(); });
    }

    ~SourceNode() {
        SetEvent(stopEvent.get());
        if (worker.joinable()) worker.join();
    }

    void setFeeds(std::vector<std::shared_ptr<RouteFeed>> next) {
        std::lock_guard lock(feedsMutex);
        feeds = std::move(next);
    }

private:
    std::vector<std::shared_ptr<RouteFeed>> snapshotFeeds() {
        std::lock_guard lock(feedsMutex);
        return feeds;
    }

    void pushToAll(const Stereo* frames, UINT32 count, bool discontinuity) {
        auto list = snapshotFeeds();
        if (list.empty()) return;
        float pL = 0.0f, pR = 0.0f;
        double sumSqL = 0.0, sumSqR = 0.0;
        if (frames && count > 0) {
            for (UINT32 i = 0; i < count; ++i) {
                const float l = frames[i].left;
                const float r = frames[i].right;
                pL = std::max(pL, std::abs(l));
                pR = std::max(pR, std::abs(r));
                sumSqL += static_cast<double>(l) * l;
                sumSqR += static_cast<double>(r) * r;
            }
        }
        const float rmsL = count > 0 ? static_cast<float>(std::sqrt(sumSqL / count)) : 0.0f;
        const float rmsR = count > 0 ? static_cast<float>(std::sqrt(sumSqR / count)) : 0.0f;

        for (const auto& f : list) {
            if (!f->enabled.load(std::memory_order_relaxed)) continue;
            if (discontinuity) ++f->discontinuities;
            f->ring.push(frames, count, f->overruns);
            f->inputMeter.report(pL, pR, rmsL, rmsR);
        }
    }

    void setAllStatus(RouteState s, const std::wstring& reason) {
        for (const auto& f : snapshotFeeds()) f->setSourceStatus(s, reason);
    }

    void run() {
        try {
            const Apartment apartment;
            const MmcssGuard mmcss(L"Pro Audio");
            if (kind == SourceKind::App) runAppLoopback();
            else runCaptureDevice();
        } catch (const AudioError& e) {
            setAllStatus(RouteState::Error, describe(e));
        } catch (...) {
            setAllStatus(RouteState::Error, L"Unexpected capture worker error");
        }
    }

    void runAppLoopback() {
        if (pid == 0 || includesRouterProcess(pid)) {
            setAllStatus(RouteState::Error, L"Cannot route Patch Ribbon's own process tree");
            return;
        }
        Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!process) {
            exited.store(true, std::memory_order_release);
            setAllStatus(RouteState::WaitingForApp, L"Source app is not running. Waiting for relaunch.");
            if (wakeControl) SetEvent(wakeControl);
            return;
        }

        const auto captureClient = activateProcessCapture(pid, stopEvent.get());
        if (!captureClient) return;
        if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
            exited.store(true, std::memory_order_release);
            setAllStatus(RouteState::WaitingForApp, L"Source app exited. Waiting for relaunch.");
            if (wakeControl) SetEvent(wakeControl);
            return;
        }

        const auto capEvent = makeEvent();
        bool useFloat = true;
        WAVEFORMATEX floatFmt = floatStereoFormat(engineSampleRate);
        HRESULT hr = captureClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &floatFmt, nullptr);
        if (FAILED(hr)) {
            useFloat = false;
            constexpr WORD bytesPerFrame = 2 * sizeof(std::int16_t);
            WAVEFORMATEX pcmFmt{WAVE_FORMAT_PCM, 2, engineSampleRate,
                engineSampleRate * bytesPerFrame, bytesPerFrame, 16, 0};
            check(captureClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &pcmFmt, nullptr),
                L"Initialize selected app capture");
        }
        check(captureClient->SetEventHandle(capEvent.get()), L"Set app capture event");
        ComPtr<IAudioCaptureClient> capture;
        check(captureClient->GetService(IID_PPV_ARGS(&capture)), L"Get app capture buffer service");
        check(captureClient->Start(), L"Start selected app capture");
        setAllStatus(RouteState::Running, L"Capturing app audio");

        std::vector<Stereo> scratch;
        scratch.reserve(2048);
        const HANDLE events[] = {stopEvent.get(), process.get(), capEvent.get()};
        for (;;) {
            const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
            if (wait == WAIT_OBJECT_0) {
                captureClient->Stop();
                return;
            }
            if (wait == WAIT_OBJECT_0 + 1) {
                captureClient->Stop();
                exited.store(true, std::memory_order_release);
                setAllStatus(RouteState::WaitingForApp, L"Source app exited. Waiting for relaunch.");
                if (wakeControl) SetEvent(wakeControl);
                return;
            }
            if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for app capture");

            for (unsigned pkt = 0; pkt < 32; ++pkt) {
                UINT32 frames = 0;
                check(capture->GetNextPacketSize(&frames), L"Read app packet size");
                if (!frames) break;
                BYTE* data = nullptr;
                DWORD flags = 0;
                check(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), L"Read app samples");
                const bool disc = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    pushToAll(nullptr, frames, disc);
                } else if (useFloat) {
                    pushToAll(reinterpret_cast<const Stereo*>(data), frames, disc);
                } else {
                    scratch.resize(frames);
                    const auto* pcm = reinterpret_cast<const std::int16_t*>(data);
                    for (UINT32 i = 0; i < frames; ++i) {
                        scratch[i] = {pcm[i * 2] / 32768.0f, pcm[i * 2 + 1] / 32768.0f};
                    }
                    pushToAll(scratch.data(), frames, disc);
                }
                check(capture->ReleaseBuffer(frames), L"Release app packet");
            }
        }
    }

    void runCaptureDevice() {
        auto enumerator = makeEnumerator();
        std::vector<Stereo> scratch;
        scratch.reserve(2048);
        bool waiting = false;

        while (WaitForSingleObject(stopEvent.get(), waiting ? 300 : 0) == WAIT_TIMEOUT) {
            invalidated.store(false, std::memory_order_relaxed);
            try {
                if (!isEndpointActive(enumerator.Get(), captureEndpointId)) {
                    if (!waiting) setAllStatus(RouteState::WaitingForOutput, L"Input device unavailable. Waiting to reconnect.");
                    waiting = true;
                    continue;
                }
                auto device = openEndpoint(enumerator.Get(), captureEndpointId);
                CaptureDevice cap(device.Get(), engineSampleRate);
                cap.start();
                waiting = false;
                setAllStatus(RouteState::Running, L"Capturing hardware input");

                const HANDLE events[] = {stopEvent.get(), cap.event.get()};
                for (;;) {
                    const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
                    if (wait == WAIT_OBJECT_0) return;
                    if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for capture device");
                    if (invalidated.load(std::memory_order_acquire)) {
                        if (!isEndpointActive(enumerator.Get(), captureEndpointId)) break;
                        invalidated.store(false, std::memory_order_relaxed);
                    }
                    for (unsigned pkt = 0; pkt < 32; ++pkt) {
                        UINT32 frames = 0;
                        check(cap.capture->GetNextPacketSize(&frames), L"Read capture packet size");
                        if (!frames) break;
                        BYTE* data = nullptr;
                        DWORD flags = 0;
                        check(cap.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), L"Read capture samples");
                        const bool disc = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
                        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                            pushToAll(nullptr, frames, disc);
                        } else {
                            scratch.resize(frames);
                            const auto* fdata = reinterpret_cast<const float*>(data);
                            const unsigned ch = std::max(1u, cap.channels);
                            if (ch == 1) {
                                for (UINT32 i = 0; i < frames; ++i) scratch[i] = {fdata[i], fdata[i]};
                            } else {
                                for (UINT32 i = 0; i < frames; ++i) scratch[i] = {fdata[i * ch], fdata[i * ch + 1]};
                            }
                            pushToAll(scratch.data(), frames, disc);
                        }
                        check(cap.capture->ReleaseBuffer(frames), L"Release capture packet");
                    }
                }
                setAllStatus(RouteState::WaitingForOutput, L"Input device disconnected. Waiting to reconnect.");
                waiting = true;
            } catch (const AudioError& e) {
                if (!endpointLost(e.code)) {
                    setAllStatus(RouteState::Error, describe(e));
                    return;
                }
                if (!waiting) setAllStatus(RouteState::WaitingForOutput, L"Input device unavailable. Waiting to reconnect.");
                waiting = true;
            }
        }
    }
};

struct RoutingEngine::DestNode {
    std::wstring endpointId;
    std::wstring endpointName;
    const std::atomic<bool>& panicMute;
    const std::atomic<bool>& anySolo;

    Handle stopEvent = makeEvent(true);
    std::atomic<bool> invalidated{false};
    AtomicMeter masterMeter;

    std::mutex feedsMutex;
    std::vector<std::shared_ptr<RouteFeed>> feeds;
    std::thread worker;

    DestNode(std::wstring id, std::wstring name, const std::atomic<bool>& panicMute, const std::atomic<bool>& anySolo)
        : endpointId(std::move(id)), endpointName(std::move(name)), panicMute(panicMute), anySolo(anySolo) {
        worker = std::thread([this] { run(); });
    }

    ~DestNode() {
        SetEvent(stopEvent.get());
        if (worker.joinable()) worker.join();
    }

    void setFeeds(std::vector<std::shared_ptr<RouteFeed>> next) {
        std::lock_guard lock(feedsMutex);
        feeds = std::move(next);
    }

private:
    std::vector<std::shared_ptr<RouteFeed>> snapshotFeeds() {
        std::lock_guard lock(feedsMutex);
        return feeds;
    }

    void setAllStatus(RouteState s, const std::wstring& reason, unsigned sr = engineSampleRate, unsigned buf = 0) {
        const float lat = sr > 0 ? static_cast<float>(buf + kTargetPrefill) * 1000.0f / static_cast<float>(sr) : 0.0f;
        for (const auto& f : snapshotFeeds()) {
            f->sampleRate.store(sr, std::memory_order_relaxed);
            f->bufferFrames.store(buf, std::memory_order_relaxed);
            f->latencyMs.store(lat, std::memory_order_relaxed);
            f->setDestStatus(s, reason);
        }
    }

    void run() {
        try {
            const Apartment apartment;
            const MmcssGuard mmcss(L"Pro Audio");
            auto enumerator = makeEnumerator();
            std::vector<Stereo> routeScratch;
            std::vector<float> mixScratch;
            routeScratch.reserve(4096);
            mixScratch.reserve(8192);
            bool waiting = false;

            while (WaitForSingleObject(stopEvent.get(), waiting ? 300 : 0) == WAIT_TIMEOUT) {
                invalidated.store(false, std::memory_order_relaxed);
                try {
                    if (!isEndpointActive(enumerator.Get(), endpointId)) {
                        if (!waiting) setAllStatus(RouteState::WaitingForOutput, L"Output unavailable. Waiting for " + endpointName + L".");
                        masterMeter.clear();
                        waiting = true;
                        continue;
                    }
                    auto device = openEndpoint(enumerator.Get(), endpointId);
                    Renderer renderer(device.Get(), engineSampleRate, lowLatencyRenderDuration, true);
                    renderer.start();
                    waiting = false;
                    setAllStatus(RouteState::Running, L"Routing to " + endpointName, renderer.renderRate, renderer.bufferFrames);

                    const float rampStep = 1.0f / std::max(1.0f, static_cast<float>(renderer.renderRate) * 0.015f);
                    const unsigned outCh = std::max(2u, renderer.renderChannels);
                    const HANDLE events[] = {stopEvent.get(), renderer.event.get()};

                    for (;;) {
                        const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
                        if (wait == WAIT_OBJECT_0) return;
                        if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for output render");
                        if (invalidated.load(std::memory_order_acquire)) {
                            if (!isEndpointActive(enumerator.Get(), endpointId)) break;
                            invalidated.store(false, std::memory_order_relaxed);
                        }
                        const UINT32 frames = renderer.available();
                        if (!frames) continue;

                        auto list = snapshotFeeds();
                        mixScratch.assign(static_cast<std::size_t>(frames) * outCh, 0.0f);
                        routeScratch.resize(frames);

                        const bool globalMute = panicMute.load(std::memory_order_relaxed);
                        const bool soloActive = anySolo.load(std::memory_order_relaxed);
                        bool anyNonSilent = false;

                        for (const auto& f : list) {
                            const bool active = f->enabled.load(std::memory_order_relaxed);
                            const bool hasAudio = active && f->ring.pop(routeScratch.data(), frames, f->underruns);

                            const bool routeMuted = f->muted.load(std::memory_order_relaxed);
                            const bool routeSolo = f->solo.load(std::memory_order_relaxed);
                            const float targetGain = (!active || globalMute || routeMuted || (soloActive && !routeSolo))
                                ? 0.0f
                                : dbToLinear(f->gainDb.load(std::memory_order_relaxed));
                            const bool swap = f->swapLR.load(std::memory_order_relaxed);
                            const bool mono = f->mono.load(std::memory_order_relaxed);
                            const unsigned chL = f->destChL.load(std::memory_order_relaxed) % outCh;
                            const unsigned chR = f->destChR.load(std::memory_order_relaxed) % outCh;

                            if (!hasAudio && f->currentLinearGain == 0.0f && targetGain == 0.0f) {
                                continue;
                            }

                            float pL = 0.0f, pR = 0.0f;
                            double sumSqL = 0.0, sumSqR = 0.0;
                            float g = f->currentLinearGain;

                            for (UINT32 i = 0; i < frames; ++i) {
                                if (g < targetGain) g = std::min(targetGain, g + rampStep);
                                else if (g > targetGain) g = std::max(targetGain, g - rampStep);

                                float l = hasAudio ? routeScratch[i].left : 0.0f;
                                float r = hasAudio ? routeScratch[i].right : 0.0f;
                                if (swap) std::swap(l, r);
                                if (mono) {
                                    const float m = 0.5f * (l + r);
                                    l = m;
                                    r = m;
                                }
                                l *= g;
                                r *= g;
                                pL = std::max(pL, std::abs(l));
                                pR = std::max(pR, std::abs(r));
                                sumSqL += static_cast<double>(l) * l;
                                sumSqR += static_cast<double>(r) * r;
                                mixScratch[static_cast<std::size_t>(i) * outCh + chL] += l;
                                mixScratch[static_cast<std::size_t>(i) * outCh + chR] += r;
                            }
                            f->currentLinearGain = g;
                            if (pL > 0.999f || pR > 0.999f) f->clipped.store(true, std::memory_order_relaxed);
                            f->outputMeter.report(pL, pR,
                                static_cast<float>(std::sqrt(sumSqL / frames)),
                                static_cast<float>(std::sqrt(sumSqR / frames)));
                            if (pL > 0.0f || pR > 0.0f) anyNonSilent = true;
                        }

                        BYTE* outBuf = nullptr;
                        check(renderer.render->GetBuffer(frames, &outBuf), L"Get output render buffer");
                        if (!anyNonSilent) {
                            check(renderer.render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT), L"Release silent buffer");
                            masterMeter.report(0.0f, 0.0f, 0.0f, 0.0f);
                        } else {
                            auto* dst = reinterpret_cast<float*>(outBuf);
                            float mPeakL = 0.0f, mPeakR = 0.0f;
                            double mSqL = 0.0, mSqR = 0.0;
                            const std::size_t total = static_cast<std::size_t>(frames) * outCh;
                            for (std::size_t i = 0; i < total; ++i) {
                                dst[i] = softLimit(mixScratch[i]);
                            }
                            for (UINT32 i = 0; i < frames; ++i) {
                                const float l = dst[static_cast<std::size_t>(i) * outCh];
                                const float r = dst[static_cast<std::size_t>(i) * outCh + 1];
                                mPeakL = std::max(mPeakL, std::abs(l));
                                mPeakR = std::max(mPeakR, std::abs(r));
                                mSqL += static_cast<double>(l) * l;
                                mSqR += static_cast<double>(r) * r;
                            }
                            check(renderer.render->ReleaseBuffer(frames, 0), L"Submit mixed output samples");
                            masterMeter.report(mPeakL, mPeakR,
                                static_cast<float>(std::sqrt(mSqL / frames)),
                                static_cast<float>(std::sqrt(mSqR / frames)));
                        }
                    }

                    masterMeter.clear();
                    setAllStatus(RouteState::WaitingForOutput, L"Output unavailable. Waiting for " + endpointName + L".");
                    waiting = true;
                } catch (const AudioError& e) {
                    if (!endpointLost(e.code)) {
                        setAllStatus(RouteState::Error, describe(e));
                        return;
                    }
                    masterMeter.clear();
                    if (!waiting) {
                        setAllStatus(RouteState::WaitingForOutput, L"Output unavailable. Waiting for " + endpointName + L".");
                    }
                    waiting = true;
                }
            }
        } catch (const AudioError& e) {
            setAllStatus(RouteState::Error, describe(e));
        } catch (...) {
            setAllStatus(RouteState::Error, L"Unexpected output worker error");
        }
    }
};

RoutingEngine::RoutingEngine()
    : stopControlEvent(makeEvent(true)), wakeControlEvent(makeEvent(false)) {
    static GdiPlusSession gdiplus;
    snapshots.resize(6);
    for (int i = 0; i < 6; ++i) {
        snapshots[i].slot = i + 1;
        snapshots[i].name = "Scene " + std::to_string(i + 1);
    }
    loadStateFromDisk();
    controlThread = std::thread([this] { controlLoop(); });
}

RoutingEngine::~RoutingEngine() {
    SetEvent(stopControlEvent.get());
    SetEvent(wakeControlEvent.get());
    if (controlThread.joinable()) controlThread.join();
    {
        std::lock_guard lock(mutex);
        sourceNodes.clear();
        destNodes.clear();
        routes.clear();
    }
}

void RoutingEngine::notifyTopologyChanged() {
    SetEvent(wakeControlEvent.get());
}

void RoutingEngine::controlLoop() {
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        DeviceNotifier notifier(enumerator.Get(), [this](const std::wstring& endpointId, const wchar_t*) {
            {
                std::lock_guard lock(mutex);
                if (!endpointId.empty()) {
                    if (auto it = destNodes.find(endpointId); it != destNodes.end()) {
                        it->second->invalidated.store(true, std::memory_order_release);
                    }
                    const std::string capKey = "cap:" + toUtf8(endpointId);
                    if (auto it = sourceNodes.find(capKey); it != sourceNodes.end()) {
                        it->second->invalidated.store(true, std::memory_order_release);
                    }
                }
            }
            notifyTopologyChanged();
        });

        const HANDLE events[] = {stopControlEvent.get(), wakeControlEvent.get()};
        for (;;) {
            try {
                auto nextOutputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eRender);
                auto nextInputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eCapture);
                auto nextSessions = listSessions(enumerator.Get());

                std::sort(nextOutputs.begin(), nextOutputs.end(), [](const Endpoint& a, const Endpoint& b) {
                    if (a.isDefault != b.isDefault) return a.isDefault;
                    return a.name < b.name;
                });
                std::sort(nextInputs.begin(), nextInputs.end(), [](const Endpoint& a, const Endpoint& b) {
                    if (a.isDefault != b.isDefault) return a.isDefault;
                    return a.name < b.name;
                });
                std::sort(nextSessions.begin(), nextSessions.end(), [](const Session& a, const Session& b) {
                    if (a.active != b.active) return a.active;
                    if (a.displayName != b.displayName) return a.displayName < b.displayName;
                    return a.pid < b.pid;
                });

                std::lock_guard lock(mutex);
                cachedOutputs = std::move(nextOutputs);
                cachedInputs = std::move(nextInputs);
                cachedSessions = std::move(nextSessions);

                bool needsRebuild = false;

                // Refresh double-monitoring telemetry & auto-reattach exited apps
                for (auto& entry : routes) {
                    if (entry.config.sourceKind != SourceKind::App) continue;

                    // Check if source node exited
                    const std::string curKey = "app:" + std::to_string(entry.config.sourcePid);
                    auto snIt = sourceNodes.find(curKey);
                    const bool pidDead = (entry.config.sourcePid == 0) || (snIt != sourceNodes.end() && snIt->second->exited.load(std::memory_order_acquire));

                    // Try auto-reattach by exe name if dead or not yet bound
                    if (pidDead && !entry.config.sourceExe.empty()) {
                        for (const auto& s : cachedSessions) {
                            if (equalsIgnoreCase(s.app, entry.config.sourceExe)) {
                                entry.config.sourcePid = s.pid;
                                entry.config.sourceName = s.displayName;
                                needsRebuild = true;
                                break;
                            }
                        }
                    }

                    // Update original playback / double-monitoring status
                    entry.doubleMonitoringSameEndpoint = false;
                    entry.originalActive = false;
                    entry.originalMuted = false;
                    entry.originalEndpointId.clear();
                    entry.originalEndpointName.clear();
                    for (const auto& s : cachedSessions) {
                        if (s.pid == entry.config.sourcePid) {
                            entry.originalActive = s.active;
                            entry.originalMuted = s.muted;
                            entry.originalEndpointId = s.endpointId;
                            entry.originalEndpointName = s.endpoint;
                            if (!s.muted && s.endpointId == entry.config.destEndpointId) {
                                entry.doubleMonitoringSameEndpoint = true;
                            }
                            break;
                        }
                    }
                }

                if (needsRebuild) rebuildGraphLocked();
            } catch (...) {
                // Keep control thread alive across transient WASAPI/COM errors
            }

            const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 250);
            if (wait == WAIT_OBJECT_0) return;
        }
    } catch (...) {
    }
}

void RoutingEngine::rebuildGraphLocked() {
    // Recompute anySolo
    bool solo = false;
    for (const auto& e : routes) {
        if (e.config.enabled && e.config.solo) { solo = true; break; }
    }
    anySolo.store(solo, std::memory_order_release);

    // Group feeds by source key & dest id
    std::unordered_map<std::string, std::vector<std::shared_ptr<RouteFeed>>> wantedSources;
    std::unordered_map<std::string, std::pair<SourceKind, std::pair<DWORD, std::wstring>>> sourceSpecs;
    std::unordered_map<std::wstring, std::vector<std::shared_ptr<RouteFeed>>> wantedDests;
    std::unordered_map<std::wstring, std::wstring> destNames;

    for (auto& e : routes) {
        if (!e.feed) continue;
        e.feed->gainDb.store(e.config.gainDb, std::memory_order_relaxed);
        e.feed->muted.store(e.config.muted, std::memory_order_relaxed);
        e.feed->solo.store(e.config.solo, std::memory_order_relaxed);
        e.feed->swapLR.store(e.config.swapLR, std::memory_order_relaxed);
        e.feed->mono.store(e.config.mono, std::memory_order_relaxed);
        e.feed->enabled.store(e.config.enabled, std::memory_order_relaxed);
        e.feed->destChL.store(e.config.destChL, std::memory_order_relaxed);
        e.feed->destChR.store(e.config.destChR, std::memory_order_relaxed);

        if (!e.config.enabled) {
            e.feed->setSourceStatus(RouteState::Idle, L"Route paused");
            e.feed->setDestStatus(RouteState::Idle, L"Route paused");
            continue;
        }

        if (e.config.sourceKind == SourceKind::App && e.config.sourcePid == 0) {
            e.feed->setSourceStatus(RouteState::WaitingForApp, L"Waiting for " + e.config.sourceName + L" to start.");
        } else {
            const std::string sKey = e.config.sourceKind == SourceKind::App
                ? ("app:" + std::to_string(e.config.sourcePid))
                : ("cap:" + toUtf8(e.config.sourceEndpointId));
            wantedSources[sKey].push_back(e.feed);
            sourceSpecs[sKey] = {e.config.sourceKind, {e.config.sourcePid, e.config.sourceEndpointId}};
        }

        if (!e.config.destEndpointId.empty()) {
            wantedDests[e.config.destEndpointId].push_back(e.feed);
            destNames[e.config.destEndpointId] = e.config.destName;
        }
    }

    // Tear down unused or dead source nodes
    for (auto it = sourceNodes.begin(); it != sourceNodes.end();) {
        const bool needed = wantedSources.find(it->first) != wantedSources.end();
        const bool dead = it->second->exited.load(std::memory_order_acquire);
        if (!needed || dead) it = sourceNodes.erase(it);
        else ++it;
    }
    // Create or update needed source nodes
    for (const auto& [sKey, feedList] : wantedSources) {
        auto it = sourceNodes.find(sKey);
        if (it == sourceNodes.end()) {
            const auto& spec = sourceSpecs[sKey];
            auto node = std::make_shared<SourceNode>(sKey, spec.first, spec.second.first, spec.second.second, wakeControlEvent.get());
            node->setFeeds(feedList);
            sourceNodes.emplace(sKey, std::move(node));
        } else {
            it->second->setFeeds(feedList);
        }
    }

    // Tear down unused dest nodes
    for (auto it = destNodes.begin(); it != destNodes.end();) {
        if (wantedDests.find(it->first) == wantedDests.end()) it = destNodes.erase(it);
        else ++it;
    }
    // Create or update needed dest nodes
    for (const auto& [dId, feedList] : wantedDests) {
        auto it = destNodes.find(dId);
        if (it == destNodes.end()) {
            auto node = std::make_shared<DestNode>(dId, destNames[dId], panicMute, anySolo);
            node->setFeeds(feedList);
            destNodes.emplace(dId, std::move(node));
        } else {
            it->second->setFeeds(feedList);
        }
    }
}

std::string RoutingEngine::addRoute(RouteConfig config) {
    std::lock_guard lock(mutex);
    if (config.id.empty()) {
        config.id = "r-" + std::to_string(nextRouteSeq.fetch_add(1));
    }
    // Avoid exact duplicate source->dest pair
    for (const auto& existing : routes) {
        const bool sameSource = existing.config.sourceKind == config.sourceKind &&
            ((config.sourceKind == SourceKind::App && existing.config.sourcePid == config.sourcePid && config.sourcePid != 0) ||
             (config.sourceKind == SourceKind::CaptureDevice && existing.config.sourceEndpointId == config.sourceEndpointId));
        if (sameSource && existing.config.destEndpointId == config.destEndpointId &&
            existing.config.destChL == config.destChL && existing.config.destChR == config.destChR) {
            return existing.config.id;
        }
    }
    // Resolve friendly names from cache if empty
    if (config.sourceName.empty()) {
        if (config.sourceKind == SourceKind::App) {
            for (const auto& s : cachedSessions) {
                if (s.pid == config.sourcePid) {
                    config.sourceName = s.displayName;
                    config.sourceExe = s.app;
                    break;
                }
            }
        } else {
            for (const auto& ep : cachedInputs) {
                if (ep.id == config.sourceEndpointId) { config.sourceName = ep.name; break; }
            }
        }
    }
    if (config.destName.empty()) {
        for (const auto& ep : cachedOutputs) {
            if (ep.id == config.destEndpointId) { config.destName = ep.name; break; }
        }
    }

    auto feed = std::make_shared<RouteFeed>();
    feed->routeId = config.id;
    RouteEntry entry;
    entry.config = std::move(config);
    entry.feed = std::move(feed);
    const std::string id = entry.config.id;
    routes.push_back(std::move(entry));
    rebuildGraphLocked();
    saveStateToDisk();
    notifyTopologyChanged();
    return id;
}

bool RoutingEngine::removeRoute(const std::string& id) {
    std::lock_guard lock(mutex);
    const auto before = routes.size();
    routes.erase(std::remove_if(routes.begin(), routes.end(), [&](const RouteEntry& e) { return e.config.id == id; }), routes.end());
    if (routes.size() == before) return false;
    rebuildGraphLocked();
    saveStateToDisk();
    return true;
}

bool RoutingEngine::updateRoute(const std::string& id, const Json& patch) {
    std::lock_guard lock(mutex);
    for (auto& e : routes) {
        if (e.config.id != id) continue;
        bool topologyChanged = false;
        if (const auto* v = patch.find("gainDb")) e.config.gainDb = std::clamp(static_cast<float>(v->asDouble(0.0)), -60.0f, 12.0f);
        if (const auto* v = patch.find("muted")) e.config.muted = v->asBool();
        if (const auto* v = patch.find("solo")) { e.config.solo = v->asBool(); topologyChanged = true; }
        if (const auto* v = patch.find("swapLR")) e.config.swapLR = v->asBool();
        if (const auto* v = patch.find("mono")) e.config.mono = v->asBool();
        if (const auto* v = patch.find("enabled")) { e.config.enabled = v->asBool(true); topologyChanged = true; }
        if (const auto* v = patch.find("destChL")) e.config.destChL = v->asUint(0);
        if (const auto* v = patch.find("destChR")) e.config.destChR = v->asUint(1);
        if (const auto* v = patch.find("destEndpointId")) {
            e.config.destEndpointId = v->asWide();
            for (const auto& ep : cachedOutputs) {
                if (ep.id == e.config.destEndpointId) { e.config.destName = ep.name; break; }
            }
            topologyChanged = true;
        }
        if (e.feed) {
            e.feed->gainDb.store(e.config.gainDb, std::memory_order_relaxed);
            e.feed->muted.store(e.config.muted, std::memory_order_relaxed);
            e.feed->solo.store(e.config.solo, std::memory_order_relaxed);
            e.feed->swapLR.store(e.config.swapLR, std::memory_order_relaxed);
            e.feed->mono.store(e.config.mono, std::memory_order_relaxed);
            e.feed->enabled.store(e.config.enabled, std::memory_order_relaxed);
            e.feed->destChL.store(e.config.destChL, std::memory_order_relaxed);
            e.feed->destChR.store(e.config.destChR, std::memory_order_relaxed);
        }
        if (topologyChanged) rebuildGraphLocked();
        saveStateToDisk();
        return true;
    }
    return false;
}

void RoutingEngine::clearAllRoutes() {
    std::lock_guard lock(mutex);
    routes.clear();
    rebuildGraphLocked();
    saveStateToDisk();
}

void RoutingEngine::setPanicMute(bool muted) {
    panicMute.store(muted, std::memory_order_release);
}

void RoutingEngine::clearClips() {
    std::lock_guard lock(mutex);
    for (auto& e : routes) {
        if (e.feed) e.feed->clipped.store(false, std::memory_order_relaxed);
    }
}

bool RoutingEngine::setOriginalAppMute(const std::string& routeId, bool mute) {
    DWORD pid = 0;
    std::wstring epId;
    {
        std::lock_guard lock(mutex);
        for (const auto& e : routes) {
            if (e.config.id == routeId && e.config.sourceKind == SourceKind::App) {
                pid = e.config.sourcePid;
                epId = e.originalEndpointId;
                break;
            }
        }
    }
    if (!pid) return false;
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        const bool ok = setSessionMute(enumerator.Get(), pid, epId, mute);
        notifyTopologyChanged();
        return ok;
    } catch (...) {
        return false;
    }
}

void RoutingEngine::saveSnapshot(int slot, const std::string& name) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return;
    std::lock_guard lock(mutex);
    auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
    s.populated = true;
    if (!name.empty()) s.name = name;
    s.routes.clear();
    for (const auto& e : routes) s.routes.push_back(e.config);
    saveStateToDisk();
}

bool RoutingEngine::recallSnapshot(int slot) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return false;
    std::lock_guard lock(mutex);
    const auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
    if (!s.populated) return false;
    routes.clear();
    for (auto cfg : s.routes) {
        // Re-resolve live PID by exeName if app restarted
        if (cfg.sourceKind == SourceKind::App && !cfg.sourceExe.empty()) {
            DWORD matchedPid = 0;
            for (const auto& sess : cachedSessions) {
                if (equalsIgnoreCase(sess.app, cfg.sourceExe)) {
                    matchedPid = sess.pid;
                    cfg.sourceName = sess.displayName;
                    break;
                }
            }
            cfg.sourcePid = matchedPid;
        }
        auto feed = std::make_shared<RouteFeed>();
        feed->routeId = cfg.id;
        RouteEntry entry;
        entry.config = std::move(cfg);
        entry.feed = std::move(feed);
        routes.push_back(std::move(entry));
    }
    rebuildGraphLocked();
    saveStateToDisk();
    notifyTopologyChanged();
    return true;
}

void RoutingEngine::clearSnapshot(int slot) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return;
    std::lock_guard lock(mutex);
    auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
    s.populated = false;
    s.routes.clear();
    s.name = "Scene " + std::to_string(slot);
    saveStateToDisk();
}

const char* RoutingEngine::stateToString(RouteState s) {
    switch (s) {
    case RouteState::Running: return "running";
    case RouteState::Muted: return "muted";
    case RouteState::WaitingForOutput: return "waiting_output";
    case RouteState::WaitingForApp: return "waiting_app";
    case RouteState::Error: return "error";
    default: return "idle";
    }
}

std::string RoutingEngine::getAppIconDataUrl(const std::wstring& exePath) {
    if (exePath.empty()) return {};
    {
        std::lock_guard lock(iconMutex);
        if (auto it = iconCache.find(exePath); it != iconCache.end()) return it->second;
    }

    std::string result;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(exePath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
        CLSID pngClsid{};
        if (findPngEncoderClsid(&pngClsid)) {
            std::unique_ptr<Gdiplus::Bitmap> bmp(Gdiplus::Bitmap::FromHICON(sfi.hIcon));
            if (bmp && bmp->GetLastStatus() == Gdiplus::Ok) {
                ComPtr<IStream> stream;
                if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
                    if (bmp->Save(stream.Get(), &pngClsid, nullptr) == Gdiplus::Ok) {
                        HGLOBAL hMem = nullptr;
                        if (SUCCEEDED(GetHGlobalFromStream(stream.Get(), &hMem)) && hMem) {
                            const SIZE_T bytes = GlobalSize(hMem);
                            const auto* ptr = static_cast<const BYTE*>(GlobalLock(hMem));
                            if (ptr && bytes > 0) {
                                result = "data:image/png;base64," + base64Encode(ptr, bytes);
                            }
                            if (ptr) GlobalUnlock(hMem);
                        }
                    }
                }
            }
        }
        DestroyIcon(sfi.hIcon);
    }

    std::lock_guard lock(iconMutex);
    iconCache.emplace(exePath, result);
    return result;
}

Json RoutingEngine::getFullStateJson() {
    std::vector<Session> sessionsCopy;
    std::vector<Endpoint> outputsCopy;
    std::vector<Endpoint> inputsCopy;
    Json routesArr = Json::array();
    Json snapsArr = Json::array();

    {
        std::lock_guard lock(mutex);
        sessionsCopy = cachedSessions;
        outputsCopy = cachedOutputs;
        inputsCopy = cachedInputs;

        for (const auto& e : routes) {
            Json r = routeConfigToJson(e.config);
            RouteState effective = RouteState::Idle;
            std::wstring reason;
            unsigned sr = engineSampleRate;
            unsigned buf = 0;
            float lat = 0.0f;
            unsigned underruns = 0, overruns = 0, disc = 0;
            bool clipped = false;

            if (e.feed) {
                const auto ss = static_cast<RouteState>(e.feed->sourceState.load(std::memory_order_acquire));
                const auto ds = static_cast<RouteState>(e.feed->destState.load(std::memory_order_acquire));
                sr = e.feed->sampleRate.load(std::memory_order_relaxed);
                buf = e.feed->bufferFrames.load(std::memory_order_relaxed);
                lat = e.feed->latencyMs.load(std::memory_order_relaxed);
                underruns = e.feed->underruns.load(std::memory_order_relaxed);
                overruns = e.feed->overruns.load(std::memory_order_relaxed);
                disc = e.feed->discontinuities.load(std::memory_order_relaxed);
                clipped = e.feed->clipped.load(std::memory_order_relaxed);

                std::lock_guard rlock(e.feed->reasonMutex);
                if (!e.config.enabled) { effective = RouteState::Idle; reason = L"Paused"; }
                else if (ss == RouteState::Error) { effective = RouteState::Error; reason = e.feed->sourceReason; }
                else if (ds == RouteState::Error) { effective = RouteState::Error; reason = e.feed->destReason; }
                else if (ss == RouteState::WaitingForApp) { effective = RouteState::WaitingForApp; reason = e.feed->sourceReason; }
                else if (ds == RouteState::WaitingForOutput) { effective = RouteState::WaitingForOutput; reason = e.feed->destReason; }
                else if (ss == RouteState::WaitingForOutput) { effective = RouteState::WaitingForOutput; reason = e.feed->sourceReason; }
                else if (panicMute.load(std::memory_order_relaxed) || e.config.muted) { effective = RouteState::Muted; reason = panicMute.load() ? L"Global Safe Mute active" : L"Route muted"; }
                else if (ss == RouteState::Running && ds == RouteState::Running) { effective = RouteState::Running; reason = e.feed->destReason; }
                else { effective = RouteState::Idle; reason = L"Initializing…"; }
            }

            r["state"] = stateToString(effective);
            r["reason"] = reason;
            r["sampleRate"] = sr;
            r["bufferFrames"] = buf;
            r["latencyMs"] = lat;
            r["underruns"] = underruns;
            r["overruns"] = overruns;
            r["discontinuities"] = disc;
            r["clipped"] = clipped;
            r["doubleMonitoring"] = e.doubleMonitoringSameEndpoint;
            r["originalActive"] = e.originalActive;
            r["originalMuted"] = e.originalMuted;
            r["originalEndpointId"] = e.originalEndpointId;
            r["originalEndpointName"] = e.originalEndpointName;
            routesArr.push(std::move(r));
        }

        for (const auto& s : snapshots) {
            Json sj = Json::object();
            sj["slot"] = s.slot;
            sj["name"] = s.name;
            sj["populated"] = s.populated;
            sj["routeCount"] = static_cast<unsigned>(s.routes.size());
            snapsArr.push(std::move(sj));
        }
    }

    // Deduplicate apps by PID for display, keeping best session metadata
    Json appsArr = Json::array();
    std::vector<DWORD> seenPids;
    for (const auto& s : sessionsCopy) {
        if (std::find(seenPids.begin(), seenPids.end(), s.pid) != seenPids.end()) continue;
        seenPids.push_back(s.pid);
        Json a = Json::object();
        a["pid"] = s.pid;
        a["exe"] = s.app;
        a["name"] = s.displayName;
        a["endpoint"] = s.endpoint;
        a["endpointId"] = s.endpointId;
        a["active"] = s.active;
        a["muted"] = s.muted;
        a["volume"] = s.volume;
        a["peak"] = s.peak;
        a["icon"] = getAppIconDataUrl(s.exePath);
        appsArr.push(std::move(a));
    }

    Json outsArr = Json::array();
    for (const auto& ep : outputsCopy) {
        Json o = Json::object();
        o["id"] = ep.id;
        o["name"] = ep.name;
        o["channels"] = ep.channels;
        o["sampleRate"] = ep.sampleRate;
        o["isDefault"] = ep.isDefault;
        outsArr.push(std::move(o));
    }

    Json insArr = Json::array();
    for (const auto& ep : inputsCopy) {
        Json i = Json::object();
        i["id"] = ep.id;
        i["name"] = ep.name;
        i["channels"] = ep.channels;
        i["sampleRate"] = ep.sampleRate;
        i["isDefault"] = ep.isDefault;
        insArr.push(std::move(i));
    }

    Json root = Json::object();
    root["panicMute"] = panicMute.load(std::memory_order_relaxed);
    root["anySolo"] = anySolo.load(std::memory_order_relaxed);
    root["engineSampleRate"] = engineSampleRate;
    root["apps"] = std::move(appsArr);
    root["inputs"] = std::move(insArr);
    root["outputs"] = std::move(outsArr);
    root["routes"] = std::move(routesArr);
    root["snapshots"] = std::move(snapsArr);
    return root;
}

Json RoutingEngine::getMetersJson() {
    std::lock_guard lock(mutex);
    Json routeMeters = Json::object();
    for (const auto& e : routes) {
        if (!e.feed) continue;
        const auto in = e.feed->inputMeter.take();
        const auto out = e.feed->outputMeter.take();
        Json m = Json::array();
        m.push(in.peakL);
        m.push(in.peakR);
        m.push(out.peakL);
        m.push(out.peakR);
        m.push(out.rmsL);
        m.push(out.rmsR);
        m.push(e.feed->clipped.load(std::memory_order_relaxed));
        routeMeters[e.config.id] = std::move(m);
    }

    Json destMeters = Json::object();
    for (const auto& [id, node] : destNodes) {
        const auto d = node->masterMeter.take();
        Json m = Json::array();
        m.push(d.peakL);
        m.push(d.peakR);
        destMeters[toUtf8(id)] = std::move(m);
    }

    Json appPeaks = Json::object();
    for (const auto& s : cachedSessions) {
        appPeaks[std::to_string(s.pid)] = s.peak;
    }

    Json root = Json::object();
    root["routes"] = std::move(routeMeters);
    root["dests"] = std::move(destMeters);
    root["apps"] = std::move(appPeaks);
    return root;
}

std::wstring RoutingEngine::stateFilePath() const {
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\PatchRibbon";
        CoTaskMemFree(appData);
    } else {
        dir = L".";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\state.json";
}

void RoutingEngine::saveStateToDisk() {
    try {
        Json root = Json::object();
        Json rArr = Json::array();
        for (const auto& e : routes) rArr.push(routeConfigToJson(e.config));
        root["routes"] = std::move(rArr);

        Json sArr = Json::array();
        for (const auto& s : snapshots) {
            Json sj = Json::object();
            sj["slot"] = s.slot;
            sj["name"] = s.name;
            sj["populated"] = s.populated;
            Json sr = Json::array();
            for (const auto& rc : s.routes) sr.push(routeConfigToJson(rc));
            sj["routes"] = std::move(sr);
            sArr.push(std::move(sj));
        }
        root["snapshots"] = std::move(sArr);

        const auto path = stateFilePath();
        std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
        if (out) out << root.dump();
    } catch (...) {
    }
}

void RoutingEngine::loadStateFromDisk() {
    try {
        const auto path = stateFilePath();
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        if (!in) return;
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (content.empty()) return;
        Json root = Json::parse(content);
        if (const auto* sArr = root.find("snapshots"); sArr && sArr->isArray()) {
            for (const auto& sj : sArr->arr()) {
                const int slot = sj.find("slot") ? sj.find("slot")->asInt(0) : 0;
                if (slot < 1 || slot > static_cast<int>(snapshots.size())) continue;
                auto& dst = snapshots[static_cast<std::size_t>(slot - 1)];
                if (const auto* n = sj.find("name")) dst.name = n->asString(dst.name);
                if (const auto* p = sj.find("populated")) dst.populated = p->asBool(false);
                dst.routes.clear();
                if (const auto* sr = sj.find("routes"); sr && sr->isArray()) {
                    for (const auto& rj : sr->arr()) dst.routes.push_back(routeConfigFromJson(rj));
                }
            }
        }
        // Start clean on boot (don't unexpectedly start routing audio on launch),
        // while keeping all saved snapshots immediately ready for 1-click recall!
    } catch (...) {
    }
}

} // namespace patch_ribbon
