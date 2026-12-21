#include "engine.hpp"
#include "cable_manager.hpp"

#include <ksmedia.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace patch_ribbon {
namespace {

inline float dbToLinear(float db) {
    if (db <= -60.0f) return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

inline float softLimit(float x) {
    if (!std::isfinite(x)) return 0.0f;
    const float ax = std::abs(x);
    if (ax <= 0.98f) return x;
    return (x > 0.0f ? 1.0f : -1.0f) * (0.98f + 0.02f * std::tanh((ax - 0.98f) / 0.02f));
}

std::wstring toLowerW(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool containsI(std::wstring_view hay, std::wstring_view needle) {
    return toLowerW(hay).find(toLowerW(needle)) != std::wstring::npos;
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

// A removed route stays published this long at most while its 15 ms fade-out plays.
constexpr ULONGLONG kFadeOutBudgetMs = 60;
// Windows publishes a returning endpoint with a burst of notifications; let them settle.
constexpr DWORD kDeviceSettleMs = 120;

// Sleeps before a reconnect attempt. A device notification ends the sleep early, so an
// endpoint that has come back is reopened at once instead of after the remaining backoff.
// Returns false when the stream thread is stopping.
bool waitForRetry(HANDLE stop, HANDLE deviceWake, DWORD ms, bool* deviceChanged = nullptr) {
    const HANDLE handles[] = {stop, deviceWake};
    const DWORD result = WaitForMultipleObjects(ARRAYSIZE(handles), handles, FALSE, ms);
    if (result == WAIT_OBJECT_0) return false;
    const bool changed = result == WAIT_OBJECT_0 + 1;
    if (deviceChanged) *deviceChanged = changed;
    return !changed || WaitForSingleObject(stop, kDeviceSettleMs) != WAIT_OBJECT_0;
}

// ---- Latency bookkeeping ----
// The audio threads note when audio changes hands, using the performance counter: a read
// costs a few nanoseconds and never blocks. Everything else is worked out by whoever asks.

inline int64_t counterNow() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

const double counterHz = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(f.QuadPart);
}();

inline float ticksToMs(int64_t ticks) {
    return static_cast<float>(static_cast<double>(ticks) * 1000.0 / counterHz);
}

// The counter value at which frame `index` of a steady stream passes, given the value at
// which its frame 0 passed (or the other way round with a negative index offset).
inline int64_t framesToTicks(std::size_t frames, unsigned rate) {
    return static_cast<int64_t>(std::llround(static_cast<double>(frames) * counterHz / std::max(1u, rate)));
}

constexpr int64_t noHandOver = INT64_MIN;

// Windows hands an app's audio to a capturing program late, and the stamps on those packets
// count packets rather than tell the time, so the lag cannot be read at run time. Measured
// with tests/latency.cpp (Windows 11, app playing to an HDMI output, about 45 route starts,
// six of them with the released 0.5.2 build): the first frame of a packet arrives 21 to
// 33 ms after that sound counts as played on the app's own output. Each capture stream sits
// somewhere in that span, on a 10 ms timer of its own that slides about 1 ms a minute
// against the output, so this is near the middle of the span and the route's figure is good
// to about 5 ms either way.
constexpr float appCaptureLagMs = 28.0f;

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

inline uint32_t packChannels(unsigned chL, unsigned chR) {
    return ((chL & 0xFFFFu) << 16) | (chR & 0xFFFFu);
}

inline unsigned unpackChL(uint32_t packed) { return (packed >> 16) & 0xFFFFu; }
inline unsigned unpackChR(uint32_t packed) { return packed & 0xFFFFu; }

const char* sourceKindToString(SourceKind k) {
    switch (k) {
    case SourceKind::CaptureDevice: return "capture";
    case SourceKind::SystemAudio: return "system";
    default: return "app";
    }
}

SourceKind sourceKindFromString(const std::string& s) {
    if (s == "capture") return SourceKind::CaptureDevice;
    if (s == "system") return SourceKind::SystemAudio;
    return SourceKind::App;
}

Json routeConfigToJson(const RouteConfig& r) {
    Json j = Json::object();
    j["id"] = r.id;
    j["sourceKind"] = sourceKindToString(r.sourceKind);
    j["sourcePid"] = r.sourcePid;
    j["sourceExe"] = r.sourceExe;
    j["sourceIdentityKey"] = r.sourceIdentityKey;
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
    j["srcChL"] = r.srcChL;
    j["srcChR"] = r.srcChR;
    j["inputMode"] = (r.inputMode == InputChannelMode::MonoLeft) ? "mono_l"
        : (r.inputMode == InputChannelMode::MonoRight) ? "mono_r" : "stereo";
    j["destChL"] = r.destChL;
    j["destChR"] = r.destChR;
    j["autoMutedForSafety"] = r.autoMutedForSafety;
    return j;
}

RouteConfig routeConfigFromJson(const Json& j) {
    RouteConfig r;
    if (const auto* v = j.find("id")) r.id = v->asString();
    if (const auto* v = j.find("sourceKind")) r.sourceKind = sourceKindFromString(v->asString());
    if (const auto* v = j.find("sourcePid")) r.sourcePid = static_cast<DWORD>(v->asUint());
    if (const auto* v = j.find("sourceExe")) r.sourceExe = v->asWide();
    if (const auto* v = j.find("sourceIdentityKey")) r.sourceIdentityKey = v->asWide();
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
    if (const auto* v = j.find("srcChL")) r.srcChL = v->asUint(0);
    if (const auto* v = j.find("srcChR")) r.srcChR = v->asUint(1);
    if (const auto* v = j.find("inputMode")) {
        const auto m = v->asString();
        if (m == "mono_l") r.inputMode = InputChannelMode::MonoLeft;
        else if (m == "mono_r") r.inputMode = InputChannelMode::MonoRight;
        else r.inputMode = InputChannelMode::StereoPair;
    }
    if (const auto* v = j.find("destChL")) r.destChL = v->asUint(0);
    if (const auto* v = j.find("destChR")) r.destChR = v->asUint(1);
    if (const auto* v = j.find("autoMutedForSafety")) r.autoMutedForSafety = v->asBool(false);
    return r;
}

} // namespace

// Per-connection audio feed (strictly owned by 1 SourceNode producer + 1 DestNode consumer)
struct RoutingEngine::RouteFeed {
    std::string routeId;
    StereoRing ring;
    AdaptiveResampler resampler;
    AtomicMeter inputMeter;
    AtomicMeter outputMeter;

    std::atomic<float> gainDb{0.0f};
    std::atomic<bool> muted{false};
    std::atomic<bool> solo{false};
    std::atomic<bool> swapLR{false};
    std::atomic<bool> mono{false};
    std::atomic<bool> enabled{true};
    std::atomic<bool> retiring{false};
    std::atomic<bool> retiredFadeDone{false};

    // Atomic packed channel selections (zero partial-pair torn reads on same-dest remaps)
    std::atomic<uint32_t> packedSrcCh{packChannels(0, 1)};
    std::atomic<int> inputMode{static_cast<int>(InputChannelMode::StereoPair)};
    std::atomic<uint32_t> packedDestCh{packChannels(0, 1)};

    // Telemetry updated by audio threads
    std::atomic<bool> clipped{false};
    std::atomic<bool> channelUnavailable{false};
    std::atomic<bool> sourceStarved{false};
    std::atomic<bool> signalPresent{false};
    std::atomic<unsigned> underruns{0};
    std::atomic<unsigned> overruns{0};
    std::atomic<unsigned> hardResets{0};
    std::atomic<unsigned> discontinuities{0};
    std::atomic<unsigned> srcStreamRate{engineSampleRate};
    std::atomic<unsigned> measuredFillFrames{0};
    std::atomic<float> driftPpm{0.0f};

    // Written by the capture thread with every packet: the counter value at which frame 0 of
    // this ring would have been handed over, had the stream run steadily since. The render
    // thread turns it into how long the frame it is about to play has waited (queueMs).
    std::atomic<int64_t> handOverBase{noHandOver};
    std::atomic<float> queueMs{0.0f};

    // DestNode audio-thread local smoothing state (NEVER touched outside single DestNode thread)
    float smoothedFaderLinear = 1.0f;
    float currentGateGain = 0.0f;
    float smoothedQueueMs = -1.0f;
    unsigned configuredSrcRate = 0;
    unsigned configuredDstRate = 0;
};

// Immutable control-owned snapshot published lock-free via atomic raw pointer
struct RoutingEngine::FeedList {
    uint64_t generation = 0;
    std::vector<std::shared_ptr<RouteFeed>> feeds;
};

struct RoutingEngine::SourceNode {
    std::string key;
    SourceKind kind = SourceKind::App;
    DWORD pid = 0;
    std::wstring captureEndpointId;
    HANDLE wakeControl = nullptr;

    Handle stopEvent = makeEvent(true);
    Handle deviceWake = makeEvent(); // Set by the control thread after a device notification
    std::atomic<bool> exited{false};
    std::atomic<bool> permanentError{false};
    std::atomic<uint64_t> lastDeviceEventGen{0};
    const std::atomic<uint64_t>& globalDeviceEventGen;

    // Node-owned health (eliminates stale "Idle/Paused" when adding feeds to running node)
    std::atomic<int> nodeState{static_cast<int>(RouteState::Idle)};
    std::atomic<unsigned> streamRate{engineSampleRate};
    std::atomic<unsigned> streamChannels{2};
    std::atomic<bool> mmcssActive{false};
    // Input devices only: how old a packet's first frame is when Windows hands it over,
    // by the device's own stamp. Negative until a stamped packet has arrived.
    std::atomic<float> captureMs{-1.0f};
    std::mutex reasonMutex;
    std::wstring nodeReason;

    // Lock-free epoch-reclaimed FeedList publication
    std::atomic<const FeedList*> activeList{nullptr};
    std::atomic<uint64_t> ackedGen{0};
    std::unique_ptr<FeedList> currentOwned;
    struct RetiredList { uint64_t retiredAtGen; std::unique_ptr<FeedList> list; };
    std::deque<RetiredList> retiredLists;
    uint64_t nextGen = 1;

    std::thread worker;

    SourceNode(std::string key, SourceKind kind, DWORD pid, std::wstring captureEndpointId,
        HANDLE wakeControl, const std::atomic<uint64_t>& globalDevGen,
        std::vector<std::shared_ptr<RouteFeed>> initialFeeds)
        : key(std::move(key)), kind(kind), pid(pid), captureEndpointId(std::move(captureEndpointId)),
          wakeControl(wakeControl), globalDeviceEventGen(globalDevGen) {
        publishFeeds(std::move(initialFeeds));
        worker = std::thread([this] { run(); });
    }

    ~SourceNode() {
        SetEvent(stopEvent.get());
        if (worker.joinable()) worker.join();
        activeList.store(nullptr, std::memory_order_release);
        retiredLists.clear();
        currentOwned.reset();
    }

    // Control-thread ONLY
    void publishFeeds(std::vector<std::shared_ptr<RouteFeed>> next) {
        auto fresh = std::make_unique<FeedList>();
        fresh->generation = nextGen++;
        fresh->feeds = std::move(next);
        const uint64_t newGen = fresh->generation;
        const FeedList* raw = fresh.get();
        activeList.store(raw, std::memory_order_release);
        if (currentOwned) {
            retiredLists.push_back({newGen, std::move(currentOwned)});
        }
        currentOwned = std::move(fresh);
        reclaimRetired();
    }

    void reclaimRetired() {
        const uint64_t ack = ackedGen.load(std::memory_order_acquire);
        while (!retiredLists.empty() && ack >= retiredLists.front().retiredAtGen) {
            retiredLists.pop_front();
        }
    }

    void setNodeStatus(RouteState s, std::wstring reason) {
        nodeState.store(static_cast<int>(s), std::memory_order_release);
        std::lock_guard lock(reasonMutex);
        nodeReason = std::move(reason);
    }

    std::wstring getNodeReason() {
        std::lock_guard lock(reasonMutex);
        return nodeReason;
    }

private:
    // Audio-thread: zero locks, zero heap allocations
    void pushStereoToAll(const StereoFrame* frames, std::size_t count, bool discontinuity, unsigned rate,
        int64_t handedOver) {
        const FeedList* list = activeList.load(std::memory_order_acquire);
        if (!list) return;
        const uint64_t gen = list->generation;
        if (list->feeds.empty()) {
            ackedGen.store(gen, std::memory_order_release);
            return;
        }

        float pL = 0.0f, pR = 0.0f;
        double sumSqL = 0.0, sumSqR = 0.0;
        if (frames && count > 0) {
            for (std::size_t i = 0; i < count; ++i) {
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

        for (const auto& f : list->feeds) {
            if (!f->enabled.load(std::memory_order_relaxed) || f->retiring.load(std::memory_order_relaxed)) continue;
            f->srcStreamRate.store(rate, std::memory_order_relaxed);
            if (discontinuity) f->discontinuities.fetch_add(1, std::memory_order_relaxed);
            f->handOverBase.store(handedOver - framesToTicks(f->ring.producerWritePos(), rate), std::memory_order_relaxed);
            f->ring.push(frames, count, f->overruns);
            f->inputMeter.report(pL, pR, rmsL, rmsR);
        }
        ackedGen.store(gen, std::memory_order_release);
    }

    // Audio-thread for multichannel hardware capture: per-feed channel selection without allocations
    void pushInterleavedToAll(const float* data, std::size_t count, unsigned devChannels,
        bool silent, bool discontinuity, unsigned rate, std::vector<StereoFrame>& scratch, int64_t handedOver) {
        const FeedList* list = activeList.load(std::memory_order_acquire);
        if (!list) return;
        const uint64_t gen = list->generation;
        const std::size_t safeCount = std::min(count, scratch.size());
        const unsigned ch = std::max(1u, devChannels);

        for (const auto& f : list->feeds) {
            if (!f->enabled.load(std::memory_order_relaxed) || f->retiring.load(std::memory_order_relaxed)) continue;
            f->srcStreamRate.store(rate, std::memory_order_relaxed);
            if (discontinuity) f->discontinuities.fetch_add(1, std::memory_order_relaxed);
            f->handOverBase.store(handedOver - framesToTicks(f->ring.producerWritePos(), rate), std::memory_order_relaxed);

            if (silent || !data || safeCount == 0) {
                f->ring.push(nullptr, safeCount, f->overruns);
                f->inputMeter.report(0.0f, 0.0f, 0.0f, 0.0f);
                continue;
            }

            const uint32_t packed = f->packedSrcCh.load(std::memory_order_relaxed);
            const unsigned sL = std::min(unpackChL(packed), ch - 1);
            const unsigned sR = std::min(unpackChR(packed), ch - 1);
            const auto mode = static_cast<InputChannelMode>(f->inputMode.load(std::memory_order_relaxed));

            float pL = 0.0f, pR = 0.0f;
            double sqL = 0.0, sqR = 0.0;
            for (std::size_t i = 0; i < safeCount; ++i) {
                const float* frame = data + i * ch;
                float l = 0.0f, r = 0.0f;
                if (ch == 1 || mode == InputChannelMode::MonoLeft) {
                    l = r = frame[sL];
                } else if (mode == InputChannelMode::MonoRight) {
                    l = r = frame[sR];
                } else {
                    l = frame[sL];
                    r = frame[sR];
                }
                scratch[i] = {l, r};
                pL = std::max(pL, std::abs(l));
                pR = std::max(pR, std::abs(r));
                sqL += static_cast<double>(l) * l;
                sqR += static_cast<double>(r) * r;
            }
            f->ring.push(scratch.data(), safeCount, f->overruns);
            f->inputMeter.report(pL, pR,
                static_cast<float>(std::sqrt(sqL / safeCount)),
                static_cast<float>(std::sqrt(sqR / safeCount)));
        }
        ackedGen.store(gen, std::memory_order_release);
    }

    void run() {
        try {
            const Apartment apartment;
            const MmcssGuard mmcss(L"Pro Audio");
            mmcssActive.store(mmcss.active(), std::memory_order_relaxed);
            if (kind == SourceKind::App) runLoopback(false);
            else if (kind == SourceKind::SystemAudio) runLoopback(true);
            else runCaptureDevice();
        } catch (const AudioError& e) {
            permanentError.store(true, std::memory_order_release);
            setNodeStatus(RouteState::Error, friendlyAudioError(e.code, e.action));
        } catch (...) {
            permanentError.store(true, std::memory_order_release);
            setNodeStatus(RouteState::Error, L"Unexpected capture worker error.");
        }
    }

    enum class LoopbackFormat { Float32, Pcm32, Pcm16 };

    void runLoopback(bool wholeSystem) {
        Handle process;
        if (!wholeSystem) {
            if (pid == 0 || includesRouterProcess(pid)) {
                permanentError.store(true, std::memory_order_release);
                setNodeStatus(RouteState::Error, L"Cannot route Patch Ribbon's own process tree.");
                return;
            }
            process = Handle(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            if (!process) {
                exited.store(true, std::memory_order_release);
                setNodeStatus(RouteState::WaitingForApp, L"Source app is not running — waiting for relaunch.");
                if (wakeControl) SetEvent(wakeControl);
                return;
            }
        }

        DWORD backoffMs = 500;
        std::vector<StereoFrame> scratch;

        for (;;) {
            if (WaitForSingleObject(stopEvent.get(), 0) == WAIT_OBJECT_0) return;
            if (process && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
                exited.store(true, std::memory_order_release);
                setNodeStatus(RouteState::WaitingForApp, L"Source app exited — waiting for relaunch.");
                if (wakeControl) SetEvent(wakeControl);
                return;
            }

            try {
                const auto captureClient = wholeSystem
                    ? activateSystemLoopbackCapture(stopEvent.get())
                    : activateProcessCapture(pid, stopEvent.get());
                if (!captureClient) return;

                const auto capEvent = makeEvent();
                WAVEFORMATEX floatFmt = floatStereoFormat(engineSampleRate);
                HRESULT hr = captureClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &floatFmt, nullptr);
                if (SUCCEEDED(hr)) {
                    check(captureClient->SetEventHandle(capEvent.get()), L"Set capture event");
                    ComPtr<IAudioCaptureClient> capture;
                    check(captureClient->GetService(IID_PPV_ARGS(&capture)), L"Get capture service");
                    check(captureClient->Start(), L"Start app capture");
                    streamRate.store(engineSampleRate, std::memory_order_relaxed);
                    backoffMs = 500;
                    setNodeStatus(RouteState::Running, wholeSystem ? L"Capturing system audio" : L"Capturing app audio");
                    if (pumpLoopback(captureClient.Get(), capture.Get(), capEvent.get(), process.get(),
                            LoopbackFormat::Float32, scratch)) return;
                } else {
                    // Fresh activation for 32-bit PCM fallback (preserves 24/32-bit dynamic range before 16-bit fallback)
                    const auto pcm32Client = wholeSystem
                        ? activateSystemLoopbackCapture(stopEvent.get())
                        : activateProcessCapture(pid, stopEvent.get());
                    if (!pcm32Client) return;
                    WAVEFORMATEXTENSIBLE pcm32Fmt{};
                    pcm32Fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
                    pcm32Fmt.Format.nChannels = 2;
                    pcm32Fmt.Format.nSamplesPerSec = engineSampleRate;
                    pcm32Fmt.Format.wBitsPerSample = 32;
                    pcm32Fmt.Format.nBlockAlign = 2 * sizeof(std::int32_t);
                    pcm32Fmt.Format.nAvgBytesPerSec = engineSampleRate * pcm32Fmt.Format.nBlockAlign;
                    pcm32Fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
                    pcm32Fmt.Samples.wValidBitsPerSample = 32;
                    pcm32Fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
                    pcm32Fmt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;

                    hr = pcm32Client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0,
                        reinterpret_cast<const WAVEFORMATEX*>(&pcm32Fmt), nullptr);
                    if (SUCCEEDED(hr)) {
                        check(pcm32Client->SetEventHandle(capEvent.get()), L"Set capture event");
                        ComPtr<IAudioCaptureClient> capture;
                        check(pcm32Client->GetService(IID_PPV_ARGS(&capture)), L"Get capture service");
                        scratch.resize(8192);
                        check(pcm32Client->Start(), L"Start app capture");
                        streamRate.store(engineSampleRate, std::memory_order_relaxed);
                        backoffMs = 500;
                        setNodeStatus(RouteState::Running, wholeSystem ? L"Capturing system audio" : L"Capturing app audio");
                        if (pumpLoopback(pcm32Client.Get(), capture.Get(), capEvent.get(), process.get(),
                                LoopbackFormat::Pcm32, scratch)) return;
                    } else {
                        // Final 16-bit PCM fallback (WASAPI forbids re-Initialize on failed client)
                        const auto pcm16Client = wholeSystem
                            ? activateSystemLoopbackCapture(stopEvent.get())
                            : activateProcessCapture(pid, stopEvent.get());
                        if (!pcm16Client) return;
                        constexpr WORD bytesPerFrame = 2 * sizeof(std::int16_t);
                        WAVEFORMATEX pcmFmt{WAVE_FORMAT_PCM, 2, engineSampleRate,
                            engineSampleRate * bytesPerFrame, bytesPerFrame, 16, 0};
                        check(pcm16Client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &pcmFmt, nullptr),
                            L"Initialize app capture");
                        check(pcm16Client->SetEventHandle(capEvent.get()), L"Set capture event");
                        ComPtr<IAudioCaptureClient> capture;
                        check(pcm16Client->GetService(IID_PPV_ARGS(&capture)), L"Get capture service");
                        scratch.resize(8192);
                        check(pcm16Client->Start(), L"Start app capture");
                        streamRate.store(engineSampleRate, std::memory_order_relaxed);
                        backoffMs = 500;
                        setNodeStatus(RouteState::Running, wholeSystem ? L"Capturing system audio" : L"Capturing app audio");
                        if (pumpLoopback(pcm16Client.Get(), capture.Get(), capEvent.get(), process.get(),
                                LoopbackFormat::Pcm16, scratch)) return;
                    }
                }
            } catch (const AudioError& e) {
                if (!isRetryableAudioError(e.code)) {
                    permanentError.store(true, std::memory_order_release);
                    setNodeStatus(RouteState::Error, friendlyAudioError(e.code, e.action));
                    return;
                }
                setNodeStatus(RouteState::Retrying, friendlyAudioError(e.code, e.action));
                bool deviceChanged = false;
                if (!waitForRetry(stopEvent.get(), deviceWake.get(), backoffMs, &deviceChanged)) return;
                backoffMs = deviceChanged ? 500 : std::min<DWORD>(5000, backoffMs * 2);
            }
        }
    }

    // Returns true if worker should exit cleanly, false if it should retry
    bool pumpLoopback(IAudioClient* client, IAudioCaptureClient* capture, HANDLE capEvent,
        HANDLE process, LoopbackFormat fmt, std::vector<StereoFrame>& scratch) {
        std::vector<HANDLE> waitHandles;
        waitHandles.push_back(stopEvent.get());
        waitHandles.push_back(capEvent);
        if (process) waitHandles.push_back(process);

        for (;;) {
            const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()),
                waitHandles.data(), FALSE, 100);
            if (wait == WAIT_OBJECT_0) {
                client->Stop();
                return true;
            }
            if (process && wait == WAIT_OBJECT_0 + 2) {
                client->Stop();
                exited.store(true, std::memory_order_release);
                setNodeStatus(RouteState::WaitingForApp, L"Source app exited — waiting for relaunch.");
                if (wakeControl) SetEvent(wakeControl);
                return true;
            }
            if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for loopback capture");

            // Acknowledge any updated FeedList even during silence
            if (const FeedList* l = activeList.load(std::memory_order_acquire)) {
                ackedGen.store(l->generation, std::memory_order_release);
            }

            const int64_t handedOver = counterNow();
            for (unsigned pkt = 0; pkt < 32; ++pkt) {
                UINT32 frames = 0;
                check(capture->GetNextPacketSize(&frames), L"Read capture packet size");
                if (!frames) break;
                BYTE* data = nullptr;
                DWORD flags = 0;
                check(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), L"Read capture samples");
                const bool disc = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    pushStereoToAll(nullptr, frames, disc, engineSampleRate, handedOver);
                } else if (fmt == LoopbackFormat::Float32) {
                    pushStereoToAll(reinterpret_cast<const StereoFrame*>(data), frames, disc, engineSampleRate, handedOver);
                } else if (fmt == LoopbackFormat::Pcm32) {
                    const std::size_t n = std::min<std::size_t>(frames, scratch.size());
                    const auto* pcm = reinterpret_cast<const std::int32_t*>(data);
                    for (std::size_t i = 0; i < n; ++i) {
                        scratch[i] = {
                            static_cast<float>(static_cast<double>(pcm[i * 2]) * (1.0 / 2147483648.0)),
                            static_cast<float>(static_cast<double>(pcm[i * 2 + 1]) * (1.0 / 2147483648.0))
                        };
                    }
                    pushStereoToAll(scratch.data(), n, disc, engineSampleRate, handedOver);
                } else {
                    const std::size_t n = std::min<std::size_t>(frames, scratch.size());
                    const auto* pcm = reinterpret_cast<const std::int16_t*>(data);
                    for (std::size_t i = 0; i < n; ++i) {
                        scratch[i] = {pcm[i * 2] / 32768.0f, pcm[i * 2 + 1] / 32768.0f};
                    }
                    pushStereoToAll(scratch.data(), n, disc, engineSampleRate, handedOver);
                }
                check(capture->ReleaseBuffer(frames), L"Release capture packet");
            }
        }
    }

    void runCaptureDevice() {
        auto enumerator = makeEnumerator();
        std::vector<StereoFrame> scratch;
        std::vector<float> decodeScratch;
        DWORD backoffMs = 400;

        while (WaitForSingleObject(stopEvent.get(), 0) == WAIT_TIMEOUT) {
            try {
                if (!isEndpointActive(enumerator.Get(), captureEndpointId)) {
                    setNodeStatus(RouteState::WaitingForOutput, L"Input device offline — waiting to reconnect.");
                    if (!waitForRetry(stopEvent.get(), deviceWake.get(), 400)) return;
                    continue;
                }
                auto device = openEndpoint(enumerator.Get(), captureEndpointId);
                CaptureDevice cap(device.Get(), engineSampleRate);
                scratch.resize(cap.bufferFrames);
                if (cap.sampleKind != PcmSampleKind::Float32) {
                    decodeScratch.resize(static_cast<std::size_t>(cap.bufferFrames) * std::max(1u, cap.channels));
                }
                streamRate.store(cap.rate, std::memory_order_relaxed);
                streamChannels.store(cap.channels, std::memory_order_relaxed);
                cap.start();
                double captureAgeMs = -1000.0; // smoothed; below -500 means no stamped packet yet
                captureMs.store(-1.0f, std::memory_order_relaxed);
                backoffMs = 400;
                lastDeviceEventGen.store(globalDeviceEventGen.load(std::memory_order_acquire), std::memory_order_relaxed);
                setNodeStatus(RouteState::Running, L"Capturing hardware input");

                const HANDLE events[] = {stopEvent.get(), cap.event.get()};
                for (;;) {
                    const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
                    if (wait == WAIT_OBJECT_0) return;
                    if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for capture device");

                    if (const FeedList* l = activeList.load(std::memory_order_acquire)) {
                        ackedGen.store(l->generation, std::memory_order_release);
                    }

                    const uint64_t curDevGen = globalDeviceEventGen.load(std::memory_order_acquire);
                    if (curDevGen != lastDeviceEventGen.load(std::memory_order_relaxed)) {
                        lastDeviceEventGen.store(curDevGen, std::memory_order_relaxed);
                        if (!isEndpointActive(enumerator.Get(), captureEndpointId)) break;
                    }

                    const int64_t handedOver = counterNow();
                    for (unsigned pkt = 0; pkt < 32; ++pkt) {
                        UINT32 frames = 0;
                        check(cap.capture->GetNextPacketSize(&frames), L"Read capture packet size");
                        if (!frames) break;
                        BYTE* data = nullptr;
                        DWORD flags = 0;
                        // stamp: the counter, in 100 ns units, when the device took the packet's first frame
                        UINT64 devicePosition = 0, stamp = 0;
                        check(cap.capture->GetBuffer(&data, &frames, &flags, &devicePosition, &stamp), L"Read capture samples");
                        const bool disc = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
                        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                        if (stamp && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
                            // Age of the packet's first frame as it is handed over: the frame the
                            // ring's own bookkeeping is anchored on.
                            const double ageMs = (static_cast<double>(handedOver) / counterHz * 1e7 -
                                static_cast<double>(stamp)) * 1e-4;
                            if (ageMs > -100.0 && ageMs < 1000.0) {
                                captureAgeMs = captureAgeMs < -500.0 ? ageMs : captureAgeMs + 0.05 * (ageMs - captureAgeMs);
                                captureMs.store(static_cast<float>(std::max(0.0, captureAgeMs)), std::memory_order_relaxed);
                            }
                        }
                        const float* floatData = nullptr;
                        const std::size_t safeFrames = std::min<std::size_t>(frames, scratch.size());
                        if (!silent && data && safeFrames > 0) {
                            if (cap.sampleKind == PcmSampleKind::Float32) {
                                floatData = reinterpret_cast<const float*>(data);
                            } else {
                                cap.decodeToFloat(data, static_cast<UINT32>(safeFrames), decodeScratch.data());
                                floatData = decodeScratch.data();
                            }
                        }
                        pushInterleavedToAll(floatData, safeFrames, cap.channels,
                            silent, disc, cap.rate, scratch, handedOver);
                        check(cap.capture->ReleaseBuffer(frames), L"Release capture packet");
                    }
                }
                setNodeStatus(RouteState::WaitingForOutput, L"Input device disconnected — waiting to reconnect.");
            } catch (const AudioError& e) {
                if (!isRetryableAudioError(e.code)) {
                    permanentError.store(true, std::memory_order_release);
                    setNodeStatus(RouteState::Error, friendlyAudioError(e.code, e.action));
                    return;
                }
                setNodeStatus(endpointLost(e.code) ? RouteState::WaitingForOutput : RouteState::Retrying,
                    friendlyAudioError(e.code, e.action));
                bool deviceChanged = false;
                if (!waitForRetry(stopEvent.get(), deviceWake.get(), backoffMs, &deviceChanged)) return;
                backoffMs = deviceChanged ? 400 : std::min<DWORD>(5000, backoffMs * 2);
            }
        }
    }
};

struct RoutingEngine::DestNode {
    std::wstring endpointId;
    std::wstring endpointName;
    const std::atomic<bool>& panicMute;
    const std::atomic<uint64_t>& globalDeviceEventGen;

    Handle stopEvent = makeEvent(true);
    Handle deviceWake = makeEvent(); // Set by the control thread after a device notification
    std::atomic<bool> anySolo{false};
    std::atomic<bool> busClipped{false};
    std::atomic<bool> permanentError{false};
    std::atomic<uint64_t> lastDeviceEventGen{0};

    // Node-owned health & negotiated stream metrics
    std::atomic<int> nodeState{static_cast<int>(RouteState::Idle)};
    std::atomic<unsigned> streamRate{engineSampleRate};
    std::atomic<unsigned> streamChannels{2};
    std::atomic<unsigned> bufferFrames{0};
    std::atomic<float> streamLatencyMs{0.0f};
    // How long audio written now waits before Windows counts it as played: the output buffer
    // plus what Windows and the device add. From the stream's own clock when it has one.
    std::atomic<float> outputMs{0.0f};
    std::atomic<bool> mmcssActive{false};
    std::mutex reasonMutex;
    std::wstring nodeReason;

    AtomicMeter masterMeter;

    // Lock-free epoch-reclaimed FeedList publication
    std::atomic<const FeedList*> activeList{nullptr};
    std::atomic<uint64_t> ackedGen{0};
    std::unique_ptr<FeedList> currentOwned;
    struct RetiredList { uint64_t retiredAtGen; std::unique_ptr<FeedList> list; };
    std::deque<RetiredList> retiredLists;
    uint64_t nextGen = 1;

    std::thread worker;

    DestNode(std::wstring id, std::wstring name, const std::atomic<bool>& panicMute,
        const std::atomic<uint64_t>& globalDevGen, std::vector<std::shared_ptr<RouteFeed>> initialFeeds)
        : endpointId(std::move(id)), endpointName(std::move(name)), panicMute(panicMute),
          globalDeviceEventGen(globalDevGen) {
        publishFeeds(std::move(initialFeeds));
        worker = std::thread([this] { run(); });
    }

    ~DestNode() {
        SetEvent(stopEvent.get());
        if (worker.joinable()) worker.join();
        activeList.store(nullptr, std::memory_order_release);
        retiredLists.clear();
        currentOwned.reset();
    }

    // Control-thread ONLY
    void publishFeeds(std::vector<std::shared_ptr<RouteFeed>> next) {
        bool solo = false;
        for (const auto& f : next) {
            if (f->enabled.load(std::memory_order_relaxed) && !f->retiring.load(std::memory_order_relaxed) &&
                f->solo.load(std::memory_order_relaxed)) {
                solo = true;
                break;
            }
        }
        anySolo.store(solo, std::memory_order_release);

        auto fresh = std::make_unique<FeedList>();
        fresh->generation = nextGen++;
        fresh->feeds = std::move(next);
        const uint64_t newGen = fresh->generation;
        const FeedList* raw = fresh.get();
        activeList.store(raw, std::memory_order_release);
        if (currentOwned) {
            retiredLists.push_back({newGen, std::move(currentOwned)});
        }
        currentOwned = std::move(fresh);
        reclaimRetired();
    }

    void reclaimRetired() {
        const uint64_t ack = ackedGen.load(std::memory_order_acquire);
        while (!retiredLists.empty() && ack >= retiredLists.front().retiredAtGen) {
            retiredLists.pop_front();
        }
    }

    void setNodeStatus(RouteState s, std::wstring reason) {
        nodeState.store(static_cast<int>(s), std::memory_order_release);
        std::lock_guard lock(reasonMutex);
        nodeReason = std::move(reason);
    }

    std::wstring getNodeReason() {
        std::lock_guard lock(reasonMutex);
        return nodeReason;
    }

private:
    void run() {
        try {
            const Apartment apartment;
            const MmcssGuard mmcss(L"Pro Audio");
            mmcssActive.store(mmcss.active(), std::memory_order_relaxed);
            auto enumerator = makeEnumerator();
            std::vector<StereoFrame> routeScratch;
            std::vector<float> mixScratch;
            DWORD backoffMs = 400;

            while (WaitForSingleObject(stopEvent.get(), 0) == WAIT_TIMEOUT) {
                try {
                    if (!isEndpointActive(enumerator.Get(), endpointId)) {
                        setNodeStatus(RouteState::WaitingForOutput, L"Output unavailable — waiting for " + endpointName + L".");
                        masterMeter.clear();
                        if (!waitForRetry(stopEvent.get(), deviceWake.get(), 400)) return;
                        continue;
                    }
                    auto device = openEndpoint(enumerator.Get(), endpointId);
                    Renderer renderer(device.Get(), engineSampleRate, lowLatencyRenderDuration, true);
                    const unsigned outCh = std::max(1u, renderer.renderChannels);
                    const unsigned outRate = std::max(8000u, renderer.renderRate);

                    // Pre-size scratch buffers once at stream open (zero audio-loop allocations)
                    routeScratch.resize(renderer.bufferFrames);
                    mixScratch.resize(routeScratch.size() * outCh);

                    streamRate.store(outRate, std::memory_order_relaxed);
                    streamChannels.store(outCh, std::memory_order_relaxed);
                    bufferFrames.store(renderer.bufferFrames, std::memory_order_relaxed);
                    streamLatencyMs.store(static_cast<float>(renderer.streamLatency) / 10000.0f, std::memory_order_relaxed);
                    // Until the stream's clock has been read: the buffer, kept full, and what Windows declares.
                    outputMs.store(static_cast<float>(renderer.bufferFrames) * 1000.0f / static_cast<float>(outRate) +
                        static_cast<float>(renderer.streamLatency) / 10000.0f, std::memory_order_relaxed);

                    renderer.start();
                    uint64_t written = renderer.bufferFrames; // start() primes the buffer with silence
                    unsigned turns = 0;
                    double outputSmoothedMs = -1.0;
                    backoffMs = 400;
                    lastDeviceEventGen.store(globalDeviceEventGen.load(std::memory_order_acquire), std::memory_order_relaxed);
                    setNodeStatus(RouteState::Running, L"Routing to " + endpointName);

                    // 15 ms fixed-time gate ramp & 6 ms one-pole exponential fader smoother
                    const float gateRampStep = 1.0f / std::max(1.0f, static_cast<float>(outRate) * 0.015f);
                    const float faderAlpha = 1.0f - std::exp(-1.0f / std::max(1.0f, static_cast<float>(outRate) * 0.006f));
                    const HANDLE events[] = {stopEvent.get(), renderer.event.get()};

                    for (;;) {
                        const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
                        if (wait == WAIT_OBJECT_0) return;
                        if (wait == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for output render");

                        const uint64_t curDevGen = globalDeviceEventGen.load(std::memory_order_acquire);
                        if (curDevGen != lastDeviceEventGen.load(std::memory_order_relaxed)) {
                            lastDeviceEventGen.store(curDevGen, std::memory_order_relaxed);
                            if (!isEndpointActive(enumerator.Get(), endpointId)) break;
                        }

                        const UINT32 frames = renderer.available();
                        const FeedList* list = activeList.load(std::memory_order_acquire);
                        if (!frames || !list) {
                            if (list) ackedGen.store(list->generation, std::memory_order_release);
                            continue;
                        }
                        const int64_t now = counterNow();

                        // Bound chunk size when downsampling high-rate streams (88.2/96/176.4/192 kHz)
                        // so source-domain minNeeded never exceeds ring prefill capacity.
                        double maxRatio = 1.0;
                        for (const auto& f : list->feeds) {
                            const unsigned sRate = f->srcStreamRate.load(std::memory_order_relaxed);
                            if (outRate > 0 && sRate > outRate) {
                                maxRatio = std::max(maxRatio, static_cast<double>(sRate) / static_cast<double>(outRate));
                            }
                        }
                        const std::size_t maxSafeFrames = (maxRatio > 1.01)
                            ? std::max<std::size_t>(64, static_cast<std::size_t>((kRingCapacity / 2 - 64) / maxRatio))
                            : routeScratch.size();
                        const std::size_t nFrames = std::min<std::size_t>({
                            static_cast<std::size_t>(frames), routeScratch.size(), maxSafeFrames});
                        const std::size_t totalSamples = nFrames * outCh;
                        std::fill_n(mixScratch.data(), totalSamples, 0.0f);

                        const bool globalMute = panicMute.load(std::memory_order_relaxed);
                        const bool soloActive = anySolo.load(std::memory_order_acquire);
                        bool anyNonSilent = false;

                        for (const auto& f : list->feeds) {
                            const bool retiring = f->retiring.load(std::memory_order_acquire);
                            const bool active = f->enabled.load(std::memory_order_relaxed) && !retiring;

                            // Configure resampler if stream rate changed (prefill scaled to source-rate domain)
                            const unsigned sRate = f->srcStreamRate.load(std::memory_order_relaxed);
                            if (f->configuredSrcRate != sRate || f->configuredDstRate != outRate) {
                                const double ratio = (outRate > 0 && sRate > 0)
                                    ? (static_cast<double>(sRate) / static_cast<double>(outRate))
                                    : 1.0;
                                const std::size_t neededSrc = static_cast<std::size_t>(
                                    std::ceil(static_cast<double>(renderer.bufferFrames) * ratio));
                                const std::size_t marginSrc = std::max<std::size_t>(
                                    256, static_cast<std::size_t>(std::ceil(256.0 * ratio)));
                                const std::size_t prefill = std::clamp<std::size_t>(
                                    std::max<std::size_t>(kDefaultPrefill, neededSrc + marginSrc),
                                    256, kRingCapacity / 4);
                                f->resampler.configure(sRate, outRate, prefill);
                                f->configuredSrcRate = sRate;
                                f->configuredDstRate = outRate;
                            }

                            const uint32_t packed = f->packedDestCh.load(std::memory_order_relaxed);
                            const unsigned chL = unpackChL(packed);
                            const unsigned chR = unpackChR(packed);
                            const bool chBad = (chL >= outCh || chR >= outCh);
                            f->channelUnavailable.store(chBad, std::memory_order_relaxed);

                            const bool routeMuted = f->muted.load(std::memory_order_relaxed);
                            const bool routeSolo = f->solo.load(std::memory_order_relaxed);
                            const float targetGate = (!active || chBad || globalMute || routeMuted || (soloActive && !routeSolo))
                                ? 0.0f : 1.0f;
                            const bool closed = targetGate == 0 && f->currentGateGain == 0;
                            const int64_t handOverBase = f->handOverBase.load(std::memory_order_relaxed);
                            const std::size_t readAt = f->ring.consumerReadPos();
                            const auto pullRes = (active || (retiring && f->currentGateGain > 0.0001f))
                                ? f->resampler.pull(f->ring, closed ? nullptr : routeScratch.data(), nFrames, f->underruns, f->hardResets)
                                : AdaptiveResampler::PullResult{};

                            if (!pullRes.hasAudio) {
                                f->smoothedQueueMs = -1.0f;
                            } else if (handOverBase != noHandOver) {
                                // How long the frame now leaving the ring has waited since Windows handed it over.
                                const float waited = ticksToMs(now - handOverBase - framesToTicks(readAt, sRate));
                                f->smoothedQueueMs = f->smoothedQueueMs < 0.0f ? waited
                                    : f->smoothedQueueMs + 0.1f * (waited - f->smoothedQueueMs);
                                f->queueMs.store(f->smoothedQueueMs, std::memory_order_relaxed);
                            }

                            f->sourceStarved.store(pullRes.isStarved, std::memory_order_relaxed);
                            f->measuredFillFrames.store(static_cast<unsigned>(pullRes.measuredFill), std::memory_order_relaxed);
                            f->driftPpm.store(static_cast<float>(pullRes.currentTrimPpm), std::memory_order_relaxed);

                            const float targetFader = dbToLinear(f->gainDb.load(std::memory_order_relaxed));

                            if (closed) {
                                // Preserve fader smoothing during mute, including a gain edit.
                                if (pullRes.hasAudio) {
                                    float fader = f->smoothedFaderLinear;
                                    for (std::size_t i = 0; i < nFrames; ++i) {
                                        const float next = fader + faderAlpha * (targetFader - fader);
                                        if (next == fader) break;
                                        fader = next;
                                    }
                                    f->smoothedFaderLinear = fader;
                                }
                                if (retiring) f->retiredFadeDone.store(true, std::memory_order_release);
                                f->signalPresent.store(false, std::memory_order_relaxed);
                                f->outputMeter.report(0.0f, 0.0f, 0.0f, 0.0f);
                                continue;
                            }

                            const bool swap = f->swapLR.load(std::memory_order_relaxed);
                            const bool mono = f->mono.load(std::memory_order_relaxed);
                            const bool monoTarget = (chL == chR);

                            float pL = 0.0f, pR = 0.0f;
                            double sumSqL = 0.0, sumSqR = 0.0;
                            float gate = f->currentGateGain;
                            float fader = f->smoothedFaderLinear;

                            for (std::size_t i = 0; i < nFrames; ++i) {
                                // Exact 15 ms time-counted linear gate ramp (mute/solo/fade-out)
                                if (gate < targetGate) gate = std::min(targetGate, gate + gateRampStep);
                                else if (gate > targetGate) gate = std::max(targetGate, gate - gateRampStep);

                                // Zipper-free one-pole exponential fader smoother
                                fader += faderAlpha * (targetFader - fader);

                                const float g = gate * fader;
                                float l = pullRes.hasAudio ? routeScratch[i].left : 0.0f;
                                float r = pullRes.hasAudio ? routeScratch[i].right : 0.0f;
                                if (swap) std::swap(l, r);
                                if (mono || monoTarget) {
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

                                if (!chBad) {
                                    if (monoTarget) {
                                        // Single write on mono destination channel (no +6 dB double sum)
                                        mixScratch[i * outCh + chL] += l;
                                    } else {
                                        mixScratch[i * outCh + chL] += l;
                                        mixScratch[i * outCh + chR] += r;
                                    }
                                }
                            }
                            f->currentGateGain = gate;
                            f->smoothedFaderLinear = fader;
                            if (retiring && gate <= 0.0001f) {
                                f->retiredFadeDone.store(true, std::memory_order_release);
                            }
                            if (pL > 0.999f || pR > 0.999f) f->clipped.store(true, std::memory_order_relaxed);
                            const bool hasSig = (pL > 0.0002f || pR > 0.0002f);
                            f->signalPresent.store(hasSig, std::memory_order_relaxed);
                            f->outputMeter.report(pL, pR,
                                static_cast<float>(std::sqrt(sumSqL / nFrames)),
                                static_cast<float>(std::sqrt(sumSqR / nFrames)));
                            if (pL > 0.0f || pR > 0.0f) anyNonSilent = true;
                        }

                        BYTE* outBuf = nullptr;
                        check(renderer.render->GetBuffer(static_cast<UINT32>(nFrames), &outBuf), L"Get output render buffer");
                        if (!anyNonSilent) {
                            check(renderer.render->ReleaseBuffer(static_cast<UINT32>(nFrames), AUDCLNT_BUFFERFLAGS_SILENT),
                                L"Release silent buffer");
                            masterMeter.report(0.0f, 0.0f, 0.0f, 0.0f);
                        } else {
                            float mPeakL = 0.0f, mPeakR = 0.0f;
                            double mSqL = 0.0, mSqR = 0.0;
                            bool preLimiterOverload = false;

                            // Pre-limiter bus clip across ALL routed channels + soft-limiting in float scratch
                            for (std::size_t i = 0; i < totalSamples; ++i) {
                                const float pre = mixScratch[i];
                                if (std::abs(pre) > 0.999f) preLimiterOverload = true;
                                mixScratch[i] = softLimit(pre);
                            }
                            if (preLimiterOverload) busClipped.store(true, std::memory_order_relaxed);

                            // Master bus L/R peaks represent max across all even/odd output channels
                            for (std::size_t i = 0; i < nFrames; ++i) {
                                float frameL = 0.0f, frameR = 0.0f;
                                for (unsigned c = 0; c < outCh; ++c) {
                                    const float s = mixScratch[i * outCh + c];
                                    if ((c & 1u) == 0) frameL = std::max(frameL, std::abs(s));
                                    else frameR = std::max(frameR, std::abs(s));
                                }
                                if (outCh == 1) frameR = frameL;
                                mPeakL = std::max(mPeakL, frameL);
                                mPeakR = std::max(mPeakR, frameR);
                                mSqL += static_cast<double>(frameL) * frameL;
                                mSqR += static_cast<double>(frameR) * frameR;
                            }
                            renderer.writeFloatFrames(outBuf, mixScratch.data(), static_cast<UINT32>(nFrames));
                            check(renderer.render->ReleaseBuffer(static_cast<UINT32>(nFrames), 0), L"Submit mixed samples");
                            masterMeter.report(mPeakL, mPeakR,
                                static_cast<float>(std::sqrt(mSqL / nFrames)),
                                static_cast<float>(std::sqrt(mSqR / nFrames)));
                        }

                        // A few times a second, ask the stream's clock how long the first frame of
                        // this chunk waits before it counts as played: that is the frame the ring
                        // figures above are for. The clock says when it took its reading, so the
                        // answer is as of this turn's start however long the mixing took.
                        if (renderer.clock && (++turns & 7u) == 0) {
                            UINT64 position = 0, clockAt = 0;
                            if (SUCCEEDED(renderer.clock->GetPosition(&position, &clockAt))) {
                                const double played = static_cast<double>(position) * outRate /
                                    static_cast<double>(renderer.clockFrequency);
                                double sinceWakeMs = (static_cast<double>(clockAt) * 1e-7 - static_cast<double>(now) / counterHz) * 1000.0;
                                if (!(sinceWakeMs > -100.0 && sinceWakeMs < 100.0)) sinceWakeMs = 0.0;
                                const double waitMs = (static_cast<double>(written) - played) * 1000.0 / outRate + sinceWakeMs;
                                if (waitMs >= 0.0 && waitMs < 2000.0) {
                                    outputSmoothedMs = outputSmoothedMs < 0.0 ? waitMs
                                        : outputSmoothedMs + 0.2 * (waitMs - outputSmoothedMs);
                                    outputMs.store(static_cast<float>(outputSmoothedMs), std::memory_order_relaxed);
                                }
                            }
                        }
                        written += nFrames;

                        ackedGen.store(list->generation, std::memory_order_release);
                    }

                    masterMeter.clear();
                    setNodeStatus(RouteState::WaitingForOutput, L"Output unavailable — waiting for " + endpointName + L".");
                } catch (const AudioError& e) {
                    if (!isRetryableAudioError(e.code)) {
                        permanentError.store(true, std::memory_order_release);
                        setNodeStatus(RouteState::Error, friendlyAudioError(e.code, e.action));
                        return;
                    }
                    masterMeter.clear();
                    setNodeStatus(endpointLost(e.code) ? RouteState::WaitingForOutput : RouteState::Retrying,
                        friendlyAudioError(e.code, e.action));
                    bool deviceChanged = false;
                    if (!waitForRetry(stopEvent.get(), deviceWake.get(), backoffMs, &deviceChanged)) return;
                    backoffMs = deviceChanged ? 400 : std::min<DWORD>(5000, backoffMs * 2);
                }
            }
        } catch (const AudioError& e) {
            permanentError.store(true, std::memory_order_release);
            setNodeStatus(RouteState::Error, friendlyAudioError(e.code, e.action));
        } catch (...) {
            permanentError.store(true, std::memory_order_release);
            setNodeStatus(RouteState::Error, L"Unexpected output worker error.");
        }
    }
};

uint64_t RoutingEngine::parseNumericRouteId(const std::string& id) {
    if (id.rfind("r-", 0) != 0 || id.size() <= 2) return 0;
    uint64_t val = 0;
    for (std::size_t i = 2; i < id.size(); ++i) {
        if (id[i] < '0' || id[i] > '9') return 0;
        val = val * 10 + static_cast<uint64_t>(id[i] - '0');
    }
    return val;
}

bool RoutingEngine::isDirectCableLoop(std::wstring_view srcName, std::wstring_view dstName) {
    if (isPatchRibbonCableName(srcName) || isPatchRibbonCableName(dstName)) {
        return CableManager::isSamePatchRibbonCablePair(srcName, dstName);
    }
    auto vbDesignator = [](std::wstring_view name) -> wchar_t {
        const std::wstring low = toLowerW(name);
        const auto pos = low.find(L"cable-");
        if (pos != std::wstring::npos && pos + 6 < low.size() && std::iswalnum(low[pos + 6])) {
            return low[pos + 6];
        }
        return L'\0';
    };
    const wchar_t vbSrc = vbDesignator(srcName);
    const wchar_t vbDst = vbDesignator(dstName);
    if (vbSrc != L'\0' || vbDst != L'\0') {
        return (vbSrc == vbDst) && containsI(srcName, L"out") && containsI(dstName, L"in");
    }
    if (containsI(srcName, L"cable out") && containsI(dstName, L"cable in")) return true;
    return false;
}

bool RoutingEngine::isFeedbackOrLoopRisk(SourceKind kind, std::wstring_view srcName, std::wstring_view dstName) {
    if (kind == SourceKind::CaptureDevice || kind == SourceKind::SystemAudio) return true;
    // Extra safety: virtual cable output back into matching virtual cable input (allows cross-cable A -> B chaining)
    if (isDirectCableLoop(srcName, dstName)) return true;
    if (containsI(srcName, L"voicemeeter") && containsI(dstName, L"voicemeeter")) return true;
    if (containsI(srcName, L"stereo mix")) return true;
    return false;
}

RoutingEngine::RoutingEngine(EngineOptions opts)
    : options(std::move(opts)), stopControlEvent(makeEvent(true)), wakeControlEvent(makeEvent(false)) {
    snapshots.resize(6);
    for (int i = 0; i < 6; ++i) {
        snapshots[i].slot = i + 1;
        snapshots[i].name = "Scene " + std::to_string(i + 1);
    }
    if (options.persistState || !options.statePathOverride.empty()) {
        loadStateFromDisk();
    }
    controlThread = std::thread([this] { controlLoop(); });
}

RoutingEngine::~RoutingEngine() {
    flushStateNow();
    SetEvent(stopControlEvent.get());
    SetEvent(wakeControlEvent.get());
    if (controlThread.joinable()) controlThread.join();

    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        fadingFeeds.clear();
        retireSrc.swap(pendingRetireSrc);
        retireDst.swap(pendingRetireDst);
        for (auto& [k, n] : sourceNodes) retireSrc.push_back(std::move(n));
        for (auto& [k, n] : destNodes) retireDst.push_back(std::move(n));
        sourceNodes.clear();
        destNodes.clear();
        routes.clear();
    }
    retireSrc.clear();
    retireDst.clear();
}

// Keeps a removed feed published until its fade-out has played. The control thread drops
// it afterwards, so the thread that removed the route (the UI thread) never waits.
void RoutingEngine::beginFadeLocked(const RouteConfig& publishedAs, const std::shared_ptr<RouteFeed>& feed) {
    if (!feed) return;
    feed->retiring.store(true, std::memory_order_release);
    // Nothing audible to fade, or no control thread to finish it: the next rebuild cuts it.
    if (!publishedAs.enabled || !controlAlive.load(std::memory_order_acquire)) return;
    fadingFeeds.push_back({publishedAs, feed, GetTickCount64() + kFadeOutBudgetMs});
    SetEvent(wakeControlEvent.get());
}

// Stream threads are joined when a node is destroyed. Do that on the control thread
// rather than on the caller, which is usually the UI thread.
void RoutingEngine::deferRetire(std::vector<std::shared_ptr<SourceNode>>& retireSrc,
    std::vector<std::shared_ptr<DestNode>>& retireDst) {
    if (retireSrc.empty() && retireDst.empty()) return;
    if (controlAlive.load(std::memory_order_acquire)) {
        {
            std::lock_guard lock(mutex);
            for (auto& n : retireSrc) pendingRetireSrc.push_back(std::move(n));
            for (auto& n : retireDst) pendingRetireDst.push_back(std::move(n));
        }
        SetEvent(wakeControlEvent.get());
    }
    retireSrc.clear(); // Without a control thread the nodes are joined here
    retireDst.clear();
}

void RoutingEngine::notifyTopologyChanged() {
    SetEvent(wakeControlEvent.get());
}

void RoutingEngine::setWindowVisible(bool visible) {
    if (windowVisible.exchange(visible) != visible) notifyTopologyChanged();
}

void RoutingEngine::requestDeviceRefresh() {
    deviceEventGen.fetch_add(1, std::memory_order_release);
    SetEvent(wakeControlEvent.get());
}

uint64_t RoutingEngine::getCachedEndpoints(std::vector<Endpoint>& outputs, std::vector<Endpoint>& inputs) const {
    std::lock_guard lock(mutex);
    outputs = cachedOutputs;
    inputs = cachedInputs;
    return deviceEventGen.load(std::memory_order_acquire);
}

void RoutingEngine::advanceIdFloorLocked(const std::vector<RouteConfig>& list) {
    uint64_t hi = nextRouteSeq.load(std::memory_order_relaxed);
    for (const auto& r : list) {
        const uint64_t n = parseNumericRouteId(r.id);
        if (n >= hi) hi = n + 1;
    }
    nextRouteSeq.store(hi, std::memory_order_relaxed);
}

void RoutingEngine::pushUndoLocked(std::string label) {
    UndoFrame frame;
    frame.label = std::move(label);
    frame.activeSceneSlot = activeSceneSlot;
    for (const auto& e : routes) frame.routes.push_back(e.config);
    undoStack.push_back(std::move(frame));
    if (undoStack.size() > 20) undoStack.erase(undoStack.begin());
}

void RoutingEngine::markStateDirtyLocked() {
    if (!windowVisible.load()) notifyTopologyChanged();
    graphRevision.fetch_add(1, std::memory_order_relaxed);
    if (activeSceneSlot > 0) sceneModified = true;
    if (options.persistState || !options.statePathOverride.empty()) {
        stateDirty = true;
        if (stateDirtySince == 0) stateDirtySince = GetTickCount64();
    }
}

void RoutingEngine::controlLoop() {
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        // 100% LOCK-FREE IMMNotificationClient callback (satisfies Microsoft non-blocking contract)
        DeviceNotifier notifier(enumerator.Get(), [this](const std::wstring&, const wchar_t*) {
            deviceEventGen.fetch_add(1, std::memory_order_release);
            SetEvent(wakeControlEvent.get());
        });

        const HANDLE events[] = {stopControlEvent.get(), wakeControlEvent.get()};
        SessionInventory inventory;
        ULONGLONG refreshAt = 0;
        uint64_t lastGeneration = 0;
        uint64_t nodesNotifiedGen = 0;
        struct AliveFlag {
            std::atomic<bool>& flag;
            explicit AliveFlag(std::atomic<bool>& f) : flag(f) { flag.store(true, std::memory_order_release); }
            ~AliveFlag() { flag.store(false, std::memory_order_release); }
        } alive(controlAlive);
        for (;;) {
            // An empty tray session has no stream to maintain. Never suspend
            // pending saves, offline routes, or the app-relaunch monitor.
            bool idle = false;
            if (!windowVisible.load()) {
                std::lock_guard lock(mutex);
                idle = routes.empty() && !stateDirty && fadingFeeds.empty() &&
                    pendingRetireSrc.empty() && pendingRetireDst.empty() &&
                    (deviceEventGen.load(std::memory_order_acquire) == lastGeneration);
            }
            if (idle) {
                refreshAt = 0;
                if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE) == WAIT_OBJECT_0) return;
                continue;
            }

            // Work handed over by other threads: wake reconnecting streams after a device
            // change, drop feeds whose fade-out has finished, and join retired stream threads.
            bool fading = false;
            try {
                std::vector<std::shared_ptr<SourceNode>> handedSrc;
                std::vector<std::shared_ptr<DestNode>> handedDst;
                {
                    std::lock_guard lock(mutex);
                    const auto notified = deviceEventGen.load(std::memory_order_acquire);
                    if (notified != nodesNotifiedGen) {
                        nodesNotifiedGen = notified;
                        for (auto& [k, n] : sourceNodes) SetEvent(n->deviceWake.get());
                        for (auto& [k, n] : destNodes) SetEvent(n->deviceWake.get());
                    }
                    handedSrc.swap(pendingRetireSrc);
                    handedDst.swap(pendingRetireDst);
                    if (!fadingFeeds.empty()) {
                        const auto tick = GetTickCount64();
                        const auto finished = std::erase_if(fadingFeeds, [tick](const FadingFeed& f) {
                            return f.feed->retiredFadeDone.load(std::memory_order_acquire) || tick >= f.deadline;
                        });
                        if (finished) rebuildGraphLocked(handedSrc, handedDst);
                        fading = !fadingFeeds.empty();
                    }
                }
            } catch (...) {
            }
            if (fading) {
                // A fade lasts a few buffers. Finish it before the heavier inventory pass.
                if (WaitForSingleObject(stopControlEvent.get(), 5) == WAIT_OBJECT_0) return;
                continue;
            }

            std::vector<std::shared_ptr<SourceNode>> retireSrc;
            std::vector<std::shared_ptr<DestNode>> retireDst;
            bool shouldSaveNow = false;

            try {
                const auto generation = deviceEventGen.load(std::memory_order_acquire);
                const auto now = GetTickCount64();
                // Hot-plug/default/format notifications wake this thread immediately.
                // Periodic reconciliation also covers lost device notifications.
                const bool refresh = generation != lastGeneration || now >= refreshAt;
                std::vector<Endpoint> nextOutputs, nextInputs;
                if (refresh) {
                    nextOutputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eRender);
                    nextInputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eCapture);
                }
                auto nextSessions = inventory.poll(enumerator.Get(), refresh);

                std::sort(nextOutputs.begin(), nextOutputs.end(), [](const Endpoint& a, const Endpoint& b) {
                    if (a.isDefault != b.isDefault) return a.isDefault;
                    return a.name < b.name;
                });
                std::sort(nextInputs.begin(), nextInputs.end(), [](const Endpoint& a, const Endpoint& b) {
                    if (a.isDefault != b.isDefault) return a.isDefault;
                    return a.name < b.name;
                });

                // Group multi-process sessions by normalized identityKey (eliminates duplicate Discord/Chrome rows)
                std::vector<GroupedApp> grouped;
                std::unordered_map<std::wstring, std::size_t> groupIdx;
                for (const auto& s : nextSessions) {
                    const std::wstring& key = s.identityKey.empty() ? toLowerW(s.app) : s.identityKey;
                    auto it = groupIdx.find(key);
                    if (it == groupIdx.end()) {
                        GroupedApp g;
                        g.rootPid = s.rootPid ? s.rootPid : s.pid;
                        g.pids.push_back(s.pid);
                        g.exe = s.app;
                        g.exePath = s.exePath;
                        g.identityKey = key;
                        g.name = s.displayName;
                        g.endpoint = s.endpoint;
                        g.endpointId = s.endpointId;
                        g.active = s.active;
                        g.muted = s.muted;
                        g.peak = s.peak;
                        g.streamCount = 1;
                        groupIdx.emplace(key, grouped.size());
                        grouped.push_back(std::move(g));
                    } else {
                        auto& g = grouped[it->second];
                        if (std::find(g.pids.begin(), g.pids.end(), s.pid) == g.pids.end()) g.pids.push_back(s.pid);
                        ++g.streamCount;
                        if (s.peak > g.peak) g.peak = s.peak;
                        if (s.active && !g.active) {
                            g.active = true;
                            g.endpoint = s.endpoint;
                            g.endpointId = s.endpointId;
                            g.muted = s.muted;
                            g.rootPid = s.rootPid ? s.rootPid : s.pid;
                        } else if (s.active && s.peak >= g.peak) {
                            g.endpoint = s.endpoint;
                            g.endpointId = s.endpointId;
                            g.muted = s.muted;
                        }
                    }
                }
                std::sort(grouped.begin(), grouped.end(), [](const GroupedApp& a, const GroupedApp& b) {
                    if (a.active != b.active) return a.active;
                    if (a.name != b.name) return a.name < b.name;
                    return a.rootPid < b.rootPid;
                });

                std::lock_guard lock(mutex);
                if (refresh) {
                    cachedOutputs = std::move(nextOutputs);
                    cachedInputs = std::move(nextInputs);
                    lastGeneration = generation;
                    refreshAt = now + 15000;
                }
                cachedSessions = std::move(nextSessions);
                cachedApps = std::move(grouped);

                // Reclaim retired FeedLists on all active nodes
                for (auto& [k, n] : sourceNodes) n->reclaimRetired();
                for (auto& [k, n] : destNodes) n->reclaimRetired();

                bool needsRebuild = false;

                // Refresh original-endpoint telemetry & auto-reattach exited apps by stable identityKey
                for (auto& entry : routes) {
                    if (entry.config.sourceKind != SourceKind::App) continue;

                    const std::string curKey = "app:" + std::to_string(entry.config.sourcePid);
                    auto snIt = sourceNodes.find(curKey);
                    const bool pidDead = (entry.config.sourcePid == 0) ||
                        (snIt != sourceNodes.end() && snIt->second->exited.load(std::memory_order_acquire));

                    if (pidDead) {
                        const std::wstring wantKey = !entry.config.sourceIdentityKey.empty()
                            ? entry.config.sourceIdentityKey : toLowerW(entry.config.sourceExe);
                        for (const auto& g : cachedApps) {
                            if (g.identityKey == wantKey || toLowerW(g.exe) == toLowerW(entry.config.sourceExe)) {
                                entry.config.sourcePid = g.rootPid;
                                entry.config.sourceName = g.name;
                                entry.config.sourceIdentityKey = g.identityKey;
                                needsRebuild = true;
                                break;
                            }
                        }
                    }

                    // Double-monitoring & Windows Mixer mute detection across all sessions in app group
                    entry.doubleMonitoringSameEndpoint = false;
                    entry.originalActive = false;
                    entry.originalMuted = false;
                    entry.originalEndpointId.clear();
                    entry.originalEndpointName.clear();
                    const std::wstring wantKey = !entry.config.sourceIdentityKey.empty()
                        ? entry.config.sourceIdentityKey : toLowerW(entry.config.sourceExe);
                    for (const auto& s : cachedSessions) {
                        const bool match = (s.pid == entry.config.sourcePid || s.rootPid == entry.config.sourcePid ||
                            (!wantKey.empty() && s.identityKey == wantKey));
                        if (!match) continue;
                        if (s.active || entry.originalEndpointId.empty()) {
                            entry.originalActive = entry.originalActive || s.active;
                            entry.originalEndpointId = s.endpointId;
                            entry.originalEndpointName = s.endpoint;
                        }
                        if (s.muted && (s.active || !entry.originalActive)) {
                            entry.originalMuted = true;
                        }
                        if (!s.muted && s.endpointId == entry.config.destEndpointId) {
                            entry.doubleMonitoringSameEndpoint = true;
                        }
                    }
                }

                if (needsRebuild) rebuildGraphLocked(retireSrc, retireDst);

                // Debounced 500 ms persistence. The snapshot is taken and written below,
                // off this lock and in order with any explicit flush.
                shouldSaveNow = stateDirty && stateDirtySince > 0 && (GetTickCount64() - stateDirtySince) >= 500;
            } catch (...) {
            }

            // Destroy retired worker nodes & flush state strictly OUTSIDE engine.mutex!
            retireSrc.clear();
            retireDst.clear();
            if (shouldSaveNow) saveStateIfDirty();

            const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 250);
            if (wait == WAIT_OBJECT_0) return;
        }
    } catch (...) {
    }
}

void RoutingEngine::rebuildGraphLocked(std::vector<std::shared_ptr<SourceNode>>& retireSrc,
    std::vector<std::shared_ptr<DestNode>>& retireDst) {

    std::unordered_map<std::string, std::vector<std::shared_ptr<RouteFeed>>> wantedSources;
    struct SrcSpec { SourceKind kind; DWORD pid; std::wstring capId; };
    std::unordered_map<std::string, SrcSpec> sourceSpecs;
    std::unordered_map<std::wstring, std::vector<std::shared_ptr<RouteFeed>>> wantedDests;
    std::unordered_map<std::wstring, std::wstring> destNames;

    const auto registerFeed = [&](const RouteConfig& config, const std::shared_ptr<RouteFeed>& feed,
                                  bool existingNodesOnly) {
        if (config.sourceKind == SourceKind::App && config.sourcePid == 0) {
            // Waiting for app relaunch — keep destination registered if other routes share it
        } else {
            const std::string sKey = config.sourceKind == SourceKind::App
                ? ("app:" + std::to_string(config.sourcePid))
                : config.sourceKind == SourceKind::SystemAudio
                    ? "sys:all"
                    : ("cap:" + toUtf8(config.sourceEndpointId));
            const auto live = sourceNodes.find(sKey);
            const bool liveNode = live != sourceNodes.end() &&
                !live->second->exited.load(std::memory_order_acquire) &&
                !live->second->permanentError.load(std::memory_order_acquire);
            if (!existingNodesOnly || liveNode) {
                wantedSources[sKey].push_back(feed);
                sourceSpecs[sKey] = {config.sourceKind, config.sourcePid, config.sourceEndpointId};
            }
        }

        if (!config.destEndpointId.empty() &&
            (!existingNodesOnly || destNodes.find(config.destEndpointId) != destNodes.end())) {
            wantedDests[config.destEndpointId].push_back(feed);
            destNames[config.destEndpointId] = config.destName;
        }
    };

    for (auto& e : routes) {
        if (!e.feed) continue;
        e.feed->gainDb.store(e.config.gainDb, std::memory_order_relaxed);
        e.feed->muted.store(e.config.muted, std::memory_order_relaxed);
        e.feed->solo.store(e.config.solo, std::memory_order_relaxed);
        e.feed->swapLR.store(e.config.swapLR, std::memory_order_relaxed);
        e.feed->mono.store(e.config.mono, std::memory_order_relaxed);
        e.feed->enabled.store(e.config.enabled, std::memory_order_relaxed);
        e.feed->packedSrcCh.store(packChannels(e.config.srcChL, e.config.srcChR), std::memory_order_relaxed);
        e.feed->inputMode.store(static_cast<int>(e.config.inputMode), std::memory_order_relaxed);
        e.feed->packedDestCh.store(packChannels(e.config.destChL, e.config.destChR), std::memory_order_relaxed);

        if (!e.config.enabled) continue;
        registerFeed(e.config, e.feed, false);
    }
    // A removed route keeps feeding the streams it already had until its fade-out ends.
    // It never opens a stream of its own.
    for (const auto& f : fadingFeeds) registerFeed(f.config, f.feed, true);

    // Move unused or exited source nodes to retireSrc (joined OUTSIDE mutex)
    for (auto it = sourceNodes.begin(); it != sourceNodes.end();) {
        const bool needed = wantedSources.find(it->first) != wantedSources.end();
        const bool dead = it->second->exited.load(std::memory_order_acquire) ||
            it->second->permanentError.load(std::memory_order_acquire);
        if (!needed || dead) {
            retireSrc.push_back(std::move(it->second));
            it = sourceNodes.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [sKey, feedList] : wantedSources) {
        auto it = sourceNodes.find(sKey);
        if (it == sourceNodes.end()) {
            const auto& spec = sourceSpecs[sKey];
            auto node = std::make_shared<SourceNode>(sKey, spec.kind, spec.pid, spec.capId,
                wakeControlEvent.get(), deviceEventGen, feedList);
            sourceNodes.emplace(sKey, std::move(node));
        } else {
            it->second->publishFeeds(feedList);
        }
    }

    // Move unused dest nodes to retireDst (joined OUTSIDE mutex)
    for (auto it = destNodes.begin(); it != destNodes.end();) {
        if (wantedDests.find(it->first) == wantedDests.end()) {
            retireDst.push_back(std::move(it->second));
            it = destNodes.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [dId, feedList] : wantedDests) {
        auto it = destNodes.find(dId);
        if (it == destNodes.end()) {
            auto node = std::make_shared<DestNode>(dId, destNames[dId], panicMute, deviceEventGen, feedList);
            destNodes.emplace(dId, std::move(node));
        } else {
            it->second->publishFeeds(feedList);
        }
    }
}

std::string RoutingEngine::addRoute(RouteConfig config) {
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    std::string id;
    {
        std::lock_guard lock(mutex);
        if (config.id.empty()) {
            config.id = "r-" + std::to_string(nextRouteSeq.fetch_add(1));
        } else {
            // Prevent ID collision if caller supplied an existing ID
            for (const auto& ex : routes) {
                if (ex.config.id == config.id) {
                    config.id = "r-" + std::to_string(nextRouteSeq.fetch_add(1));
                    break;
                }
            }
            const uint64_t n = parseNumericRouteId(config.id);
            if (n >= nextRouteSeq.load()) nextRouteSeq.store(n + 1);
        }

        // Resolve names & identity from live cache
        if (config.sourceKind == SourceKind::SystemAudio) {
            config.sourceName = L"System Audio (All Apps)";
            config.sourceExe = L"system";
            config.sourceIdentityKey = L"system:all";
        } else if (config.sourceKind == SourceKind::App) {
            for (const auto& g : cachedApps) {
                const bool matchPid = (config.sourcePid != 0 &&
                    (g.rootPid == config.sourcePid ||
                     std::find(g.pids.begin(), g.pids.end(), config.sourcePid) != g.pids.end()));
                const bool matchKey = (!config.sourceIdentityKey.empty() && g.identityKey == config.sourceIdentityKey);
                if (matchPid || matchKey) {
                    config.sourcePid = g.rootPid;
                    if (config.sourceName.empty()) config.sourceName = g.name;
                    if (config.sourceExe.empty()) config.sourceExe = g.exe;
                    if (config.sourceIdentityKey.empty()) config.sourceIdentityKey = g.identityKey;
                    break;
                }
            }
        } else {
            for (const auto& ep : cachedInputs) {
                if (ep.id == config.sourceEndpointId) {
                    if (config.sourceName.empty()) config.sourceName = ep.name;
                    break;
                }
            }
        }

        if (config.destName.empty()) {
            for (const auto& ep : cachedOutputs) {
                if (ep.id == config.destEndpointId) { config.destName = ep.name; break; }
            }
        }

        // Deduplicate exact same (source, srcCh, inputMode, dest, destCh)
        for (const auto& ex : routes) {
            const bool sameSrc = ex.config.sourceKind == config.sourceKind &&
                ((config.sourceKind == SourceKind::SystemAudio) ||
                 (config.sourceKind == SourceKind::App &&
                  ((!config.sourceIdentityKey.empty() && ex.config.sourceIdentityKey == config.sourceIdentityKey) ||
                   (config.sourcePid != 0 && ex.config.sourcePid == config.sourcePid))) ||
                 (config.sourceKind == SourceKind::CaptureDevice &&
                  ex.config.sourceEndpointId == config.sourceEndpointId &&
                  ex.config.srcChL == config.srcChL && ex.config.srcChR == config.srcChR &&
                  ex.config.inputMode == config.inputMode));
            if (sameSrc && ex.config.destEndpointId == config.destEndpointId &&
                ex.config.destChL == config.destChL && ex.config.destChR == config.destChR) {
                return ex.config.id;
            }
        }

        // Engine-enforced acoustic & digital feedback guard across ALL creation paths
        if (isFeedbackOrLoopRisk(config.sourceKind, config.sourceName, config.destName)) {
            config.muted = true;
            config.autoMutedForSafety = true;
        }

        pushUndoLocked("Add route");
        auto feed = std::make_shared<RouteFeed>();
        feed->routeId = config.id;
        feed->smoothedFaderLinear = dbToLinear(config.gainDb);
        RouteEntry entry;
        entry.config = std::move(config);
        entry.feed = std::move(feed);
        id = entry.config.id;
        routes.push_back(std::move(entry));
        rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }
    deferRetire(retireSrc, retireDst);
    notifyTopologyChanged();
    return id;
}

bool RoutingEngine::removeRoute(const std::string& id) {
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        auto it = std::find_if(routes.begin(), routes.end(), [&](const RouteEntry& e) { return e.config.id == id; });
        if (it == routes.end()) return false;
        pushUndoLocked("Remove route");
        // The route leaves the list now. Its feed fades out on the streams it already
        // has and the control thread detaches it, so this call returns without waiting.
        beginFadeLocked(it->config, it->feed);
        routes.erase(it);
        rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }
    deferRetire(retireSrc, retireDst);
    return true;
}

bool RoutingEngine::updateRoute(const std::string& id, const Json& patch) {
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    bool destChanged = false;
    {
        std::lock_guard lock(mutex);
        auto it = std::find_if(routes.begin(), routes.end(), [&](const RouteEntry& e) { return e.config.id == id; });
        if (it == routes.end()) return false;
        auto& e = *it;

        bool topologyChanged = false;
        if (const auto* v = patch.find("gainDb")) {
            e.config.gainDb = std::clamp(static_cast<float>(v->asDouble(0.0)), -60.0f, 12.0f);
        }
        if (const auto* v = patch.find("muted")) {
            e.config.muted = v->asBool();
            if (!e.config.muted) e.config.autoMutedForSafety = false;
        }
        if (const auto* v = patch.find("solo")) {
            e.config.solo = v->asBool();
            topologyChanged = true;
        }
        if (const auto* v = patch.find("swapLR")) e.config.swapLR = v->asBool();
        if (const auto* v = patch.find("mono")) e.config.mono = v->asBool();
        if (const auto* v = patch.find("enabled")) {
            e.config.enabled = v->asBool(true);
            topologyChanged = true;
        }
        if (const auto* v = patch.find("srcChL")) e.config.srcChL = v->asUint(0);
        if (const auto* v = patch.find("srcChR")) e.config.srcChR = v->asUint(1);
        if (const auto* v = patch.find("inputMode")) e.config.inputMode = inputModeFromString(v->asString());
        if (const auto* v = patch.find("destChL")) e.config.destChL = v->asUint(0);
        if (const auto* v = patch.find("destChR")) e.config.destChR = v->asUint(1);

        if (const auto* v = patch.find("destEndpointId")) {
            const std::wstring nextDest = v->asWide();
            if (nextDest != e.config.destEndpointId) {
                pushUndoLocked("Change destination");
                // Connection-scoped feed replacement: the old feed fades out on the old
                // destination while a fresh feed starts on the new one.
                beginFadeLocked(e.config, e.feed);
                e.config.destEndpointId = nextDest;
                for (const auto& ep : cachedOutputs) {
                    if (ep.id == e.config.destEndpointId) { e.config.destName = ep.name; break; }
                }
                auto freshFeed = std::make_shared<RouteFeed>();
                freshFeed->routeId = e.config.id;
                freshFeed->smoothedFaderLinear = dbToLinear(e.config.gainDb);
                e.feed = std::move(freshFeed);
                destChanged = true;
                topologyChanged = true;
            }
        }

        if (e.feed && !destChanged) {
            e.feed->gainDb.store(e.config.gainDb, std::memory_order_relaxed);
            e.feed->muted.store(e.config.muted, std::memory_order_relaxed);
            e.feed->solo.store(e.config.solo, std::memory_order_relaxed);
            e.feed->swapLR.store(e.config.swapLR, std::memory_order_relaxed);
            e.feed->mono.store(e.config.mono, std::memory_order_relaxed);
            e.feed->enabled.store(e.config.enabled, std::memory_order_relaxed);
            e.feed->packedSrcCh.store(packChannels(e.config.srcChL, e.config.srcChR), std::memory_order_relaxed);
            e.feed->inputMode.store(static_cast<int>(e.config.inputMode), std::memory_order_relaxed);
            e.feed->packedDestCh.store(packChannels(e.config.destChL, e.config.destChR), std::memory_order_relaxed);
        }

        if (topologyChanged) rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }

    deferRetire(retireSrc, retireDst);
    return true;
}

void RoutingEngine::clearAllRoutes() {
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        if (routes.empty()) return;
        pushUndoLocked("Clear all routes");
        routes.clear();
        activeSceneSlot = 0;
        sceneModified = false;
        rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }
    deferRetire(retireSrc, retireDst);
}

bool RoutingEngine::undo() {
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        if (undoStack.empty()) return false;
        UndoFrame prev = std::move(undoStack.back());
        undoStack.pop_back();
        routes.clear();
        activeSceneSlot = prev.activeSceneSlot;
        sceneModified = (activeSceneSlot > 0);
        advanceIdFloorLocked(prev.routes);
        for (auto& cfg : prev.routes) {
            auto feed = std::make_shared<RouteFeed>();
            feed->routeId = cfg.id;
            feed->smoothedFaderLinear = dbToLinear(cfg.gainDb);
            RouteEntry entry;
            entry.config = std::move(cfg);
            entry.feed = std::move(feed);
            routes.push_back(std::move(entry));
        }
        rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }
    deferRetire(retireSrc, retireDst);
    notifyTopologyChanged();
    return true;
}

void RoutingEngine::setPanicMute(bool muted) {
    panicMute.store(muted, std::memory_order_release);
}

void RoutingEngine::clearClips() {
    std::lock_guard lock(mutex);
    for (auto& e : routes) {
        if (e.feed) e.feed->clipped.store(false, std::memory_order_relaxed);
    }
    for (auto& [k, dn] : destNodes) {
        dn->busClipped.store(false, std::memory_order_relaxed);
    }
}

void RoutingEngine::setRestoreOnLaunch(bool enabled) {
    std::lock_guard lock(mutex);
    restoreOnLaunch.store(enabled, std::memory_order_relaxed);
    markStateDirtyLocked();
}

// Honest rescue helper: ONLY unmutes an app in Windows Mixer when the user explicitly clicks
// "Unmute App in Windows" after seeing our Process-Loopback-muted warning.
bool RoutingEngine::unmuteAppInWindows(const std::string& routeId) {
    std::vector<DWORD> pids;
    std::wstring epId;
    {
        std::lock_guard lock(mutex);
        for (const auto& e : routes) {
            if (e.config.id == routeId && e.config.sourceKind == SourceKind::App) {
                epId = e.originalEndpointId;
                const std::wstring wantKey = !e.config.sourceIdentityKey.empty()
                    ? e.config.sourceIdentityKey : toLowerW(e.config.sourceExe);
                for (const auto& s : cachedSessions) {
                    if (s.pid == e.config.sourcePid || s.rootPid == e.config.sourcePid ||
                        (!wantKey.empty() && s.identityKey == wantKey)) {
                        pids.push_back(s.pid);
                    }
                }
                break;
            }
        }
    }
    if (pids.empty()) return false;
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        bool any = false;
        for (DWORD p : pids) {
            if (setSessionMute(enumerator.Get(), p, epId, false)) any = true;
        }
        notifyTopologyChanged();
        return any;
    } catch (...) {
        return false;
    }
}

void RoutingEngine::saveSnapshot(int slot, const std::string& name) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return;
    {
        std::lock_guard lock(mutex);
        auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
        s.populated = true;
        if (!name.empty()) s.name = name;
        s.routes.clear();
        for (const auto& e : routes) s.routes.push_back(e.config);
        activeSceneSlot = slot;
        sceneModified = false;
        markStateDirtyLocked();
    }
    flushStateNow(); // Explicit scene save commits immediately!
}

bool RoutingEngine::recallSnapshot(int slot) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return false;
    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        const auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
        if (!s.populated) return false;
        pushUndoLocked("Recall " + s.name);
        routes.clear();

        std::unordered_set<std::string> usedIds;
        advanceIdFloorLocked(s.routes);
        for (auto cfg : s.routes) {
            if (cfg.id.empty() || !usedIds.insert(cfg.id).second) {
                cfg.id = "r-" + std::to_string(nextRouteSeq.fetch_add(1));
                usedIds.insert(cfg.id);
            }
            if (cfg.sourceKind == SourceKind::App) {
                DWORD matchedPid = 0;
                const std::wstring wantKey = !cfg.sourceIdentityKey.empty()
                    ? cfg.sourceIdentityKey : toLowerW(cfg.sourceExe);
                for (const auto& g : cachedApps) {
                    if (g.identityKey == wantKey || toLowerW(g.exe) == toLowerW(cfg.sourceExe)) {
                        matchedPid = g.rootPid;
                        cfg.sourceName = g.name;
                        cfg.sourceIdentityKey = g.identityKey;
                        break;
                    }
                }
                cfg.sourcePid = matchedPid;
            }
            auto feed = std::make_shared<RouteFeed>();
            feed->routeId = cfg.id;
            feed->smoothedFaderLinear = dbToLinear(cfg.gainDb);
            RouteEntry entry;
            entry.config = std::move(cfg);
            entry.feed = std::move(feed);
            routes.push_back(std::move(entry));
        }
        activeSceneSlot = slot;
        sceneModified = false;
        rebuildGraphLocked(retireSrc, retireDst);
        markStateDirtyLocked();
    }
    deferRetire(retireSrc, retireDst);
    notifyTopologyChanged();
    return true;
}

void RoutingEngine::clearSnapshot(int slot) {
    if (slot < 1 || slot > static_cast<int>(snapshots.size())) return;
    {
        std::lock_guard lock(mutex);
        auto& s = snapshots[static_cast<std::size_t>(slot - 1)];
        s.populated = false;
        s.routes.clear();
        s.name = "Scene " + std::to_string(slot);
        if (activeSceneSlot == slot) { activeSceneSlot = 0; sceneModified = false; }
        markStateDirtyLocked();
    }
    flushStateNow();
}

const char* RoutingEngine::stateToString(RouteState s) {
    switch (s) {
    case RouteState::Running: return "running";
    case RouteState::NoSignal: return "no_signal";
    case RouteState::Muted: return "muted";
    case RouteState::SoloSuppressed: return "solo_suppressed";
    case RouteState::WaitingForOutput: return "waiting_output";
    case RouteState::WaitingForApp: return "waiting_app";
    case RouteState::ChannelUnavailable: return "channel_unavailable";
    case RouteState::Retrying: return "retrying";
    case RouteState::Error: return "error";
    default: return "idle";
    }
}

const char* RoutingEngine::inputModeToString(InputChannelMode m) {
    switch (m) {
    case InputChannelMode::MonoLeft: return "mono_l";
    case InputChannelMode::MonoRight: return "mono_r";
    default: return "stereo";
    }
}

InputChannelMode RoutingEngine::inputModeFromString(const std::string& s) {
    if (s == "mono_l") return InputChannelMode::MonoLeft;
    if (s == "mono_r") return InputChannelMode::MonoRight;
    return InputChannelMode::StereoPair;
}

bool RoutingEngine::isRouteRunning(const std::string& id) const {
    std::lock_guard lock(mutex);
    for (const auto& e : routes) {
        if (e.config.id != id) continue;
        const std::string sKey = e.config.sourceKind == SourceKind::App
            ? ("app:" + std::to_string(e.config.sourcePid))
            : e.config.sourceKind == SourceKind::SystemAudio
                ? "sys:all"
                : ("cap:" + toUtf8(e.config.sourceEndpointId));
        auto sn = sourceNodes.find(sKey);
        auto dn = destNodes.find(e.config.destEndpointId);
        if (sn == sourceNodes.end() || dn == destNodes.end()) return false;
        return static_cast<RouteState>(sn->second->nodeState.load(std::memory_order_acquire)) == RouteState::Running &&
            static_cast<RouteState>(dn->second->nodeState.load(std::memory_order_acquire)) == RouteState::Running;
    }
    return false;
}

bool RoutingEngine::hasRouteError(const std::string& id, std::wstring& outReason) const {
    std::lock_guard lock(mutex);
    for (const auto& e : routes) {
        if (e.config.id != id) continue;
        const std::string sKey = e.config.sourceKind == SourceKind::App
            ? ("app:" + std::to_string(e.config.sourcePid))
            : e.config.sourceKind == SourceKind::SystemAudio
                ? "sys:all"
                : ("cap:" + toUtf8(e.config.sourceEndpointId));
        if (auto sn = sourceNodes.find(sKey); sn != sourceNodes.end() &&
            static_cast<RouteState>(sn->second->nodeState.load(std::memory_order_acquire)) == RouteState::Error) {
            outReason = sn->second->getNodeReason();
            return true;
        }
        if (auto dn = destNodes.find(e.config.destEndpointId); dn != destNodes.end() &&
            static_cast<RouteState>(dn->second->nodeState.load(std::memory_order_acquire)) == RouteState::Error) {
            outReason = dn->second->getNodeReason();
            return true;
        }
    }
    return false;
}

Json RoutingEngine::getFullStateJson() {
    std::lock_guard lock(mutex);
    Json routesArr = Json::array();
    bool globalMmcss = false;

    for (const auto& e : routes) {
        Json r = routeConfigToJson(e.config);

        const std::string sKey = e.config.sourceKind == SourceKind::App
            ? ("app:" + std::to_string(e.config.sourcePid))
            : e.config.sourceKind == SourceKind::SystemAudio
                ? "sys:all"
                : ("cap:" + toUtf8(e.config.sourceEndpointId));

        auto snIt = sourceNodes.find(sKey);
        auto dnIt = destNodes.find(e.config.destEndpointId);

        RouteState srcState = RouteState::Idle;
        std::wstring srcReason;
        if (e.config.sourceKind == SourceKind::App && e.config.sourcePid == 0) {
            srcState = RouteState::WaitingForApp;
            srcReason = L"Waiting for " + e.config.sourceName + L" to launch.";
        } else if (snIt != sourceNodes.end()) {
            srcState = static_cast<RouteState>(snIt->second->nodeState.load(std::memory_order_acquire));
            srcReason = snIt->second->getNodeReason();
            if (snIt->second->mmcssActive.load(std::memory_order_relaxed)) globalMmcss = true;
        }

        RouteState dstState = RouteState::Idle;
        std::wstring dstReason;
        unsigned sr = engineSampleRate;
        unsigned buf = 0;
        float streamLatMs = 0.0f;
        bool destAnySolo = false;
        if (dnIt != destNodes.end()) {
            dstState = static_cast<RouteState>(dnIt->second->nodeState.load(std::memory_order_acquire));
            dstReason = dnIt->second->getNodeReason();
            sr = dnIt->second->streamRate.load(std::memory_order_relaxed);
            buf = dnIt->second->bufferFrames.load(std::memory_order_relaxed);
            streamLatMs = dnIt->second->streamLatencyMs.load(std::memory_order_relaxed);
            destAnySolo = dnIt->second->anySolo.load(std::memory_order_acquire);
            if (dnIt->second->mmcssActive.load(std::memory_order_relaxed)) globalMmcss = true;
        }

        const bool chBad = e.feed && e.feed->channelUnavailable.load(std::memory_order_relaxed);
        const bool starved = e.feed && e.feed->sourceStarved.load(std::memory_order_relaxed);
        const unsigned fillFrames = e.feed ? e.feed->measuredFillFrames.load(std::memory_order_relaxed) : 0;

        // The route's delay in three parts. Each counts a frame as handed over that much after
        // the first frame of its packet, as if the stream arrived steadily, so the three add up
        // for any frame:
        //   capture  from the sound at its source until Windows hands it to the capture thread
        //   queue    waiting in the route's ring until the render thread takes it
        //   output   from there until Windows counts it as played on the destination
        // For an app or system source the first part is a measured constant; see appCaptureLagMs.
        float captureLagMs = 0.0f, queueLagMs = 0.0f, outputLagMs = 0.0f;
        if (snIt != sourceNodes.end()) {
            captureLagMs = e.config.sourceKind == SourceKind::CaptureDevice
                ? std::max(0.0f, snIt->second->captureMs.load(std::memory_order_relaxed))
                : appCaptureLagMs;
        }
        if (dnIt != destNodes.end()) outputLagMs = dnIt->second->outputMs.load(std::memory_order_relaxed);
        if (e.feed) {
            const unsigned srcRate = std::max(1u, e.feed->srcStreamRate.load(std::memory_order_relaxed));
            queueLagMs = e.feed->queueMs.load(std::memory_order_relaxed);
            // The resampler's filter is centred half its length behind the read cursor.
            if (queueLagMs > 0.0f) queueLagMs += (AdaptiveResampler::kHalf + 0.5f) * 1000.0f / static_cast<float>(srcRate);
        }
        // Before any audio has passed, fall back to the sizes of the two buffers.
        if (queueLagMs <= 0.0f && sr > 0) {
            queueLagMs = static_cast<float>(fillFrames) * 1000.0f / static_cast<float>(sr);
            outputLagMs = static_cast<float>(buf) * 1000.0f / static_cast<float>(sr) + streamLatMs;
        }
        const float estLatMs = captureLagMs + queueLagMs + outputLagMs;

        RouteState effective = RouteState::Idle;
        std::wstring reason;
        if (!e.config.enabled) { effective = RouteState::Idle; reason = L"Paused by operator"; }
        else if (srcState == RouteState::Error) { effective = RouteState::Error; reason = srcReason; }
        else if (dstState == RouteState::Error) { effective = RouteState::Error; reason = dstReason; }
        else if (srcState == RouteState::WaitingForApp) { effective = RouteState::WaitingForApp; reason = srcReason; }
        else if (srcState == RouteState::WaitingForOutput) { effective = RouteState::WaitingForOutput; reason = srcReason; }
        else if (dstState == RouteState::WaitingForOutput) { effective = RouteState::WaitingForOutput; reason = dstReason; }
        else if (chBad) {
            effective = RouteState::ChannelUnavailable;
            reason = L"Channel pair " + std::to_wstring(e.config.destChL + 1) + L"/" +
                std::to_wstring(e.config.destChR + 1) + L" is unavailable on this output.";
        }
        else if (srcState == RouteState::Retrying) { effective = RouteState::Retrying; reason = srcReason; }
        else if (dstState == RouteState::Retrying) { effective = RouteState::Retrying; reason = dstReason; }
        else if (panicMute.load(std::memory_order_relaxed)) { effective = RouteState::Muted; reason = L"Global Safe Mute active"; }
        else if (e.config.muted) {
            effective = RouteState::Muted;
            reason = e.config.autoMutedForSafety
                ? L"Started muted to prevent feedback — unmute when ready"
                : L"Route muted";
        }
        else if (destAnySolo && !e.config.solo) {
            effective = RouteState::SoloSuppressed;
            reason = L"Suppressed by another soloed route on " + e.config.destName;
        }
        else if (srcState == RouteState::Running && dstState == RouteState::Running) {
            effective = starved ? RouteState::NoSignal : RouteState::Running;
            reason = starved ? L"Connected — waiting for audio from source" : dstReason;
        }
        else { effective = RouteState::Idle; reason = L"Connecting streams…"; }

        r["state"] = stateToString(effective);
        r["sourceState"] = stateToString(srcState);
        r["destState"] = stateToString(dstState);
        r["reason"] = reason;
        r["sampleRate"] = sr;
        r["bufferFrames"] = buf;
        r["measuredFillFrames"] = fillFrames;
        r["latencyMs"] = estLatMs;
        r["latencyCaptureMs"] = captureLagMs;
        r["latencyQueueMs"] = queueLagMs;
        r["latencyOutputMs"] = outputLagMs;
        r["underruns"] = e.feed ? e.feed->underruns.load(std::memory_order_relaxed) : 0u;
        r["overruns"] = e.feed ? e.feed->overruns.load(std::memory_order_relaxed) : 0u;
        r["hardResets"] = e.feed ? e.feed->hardResets.load(std::memory_order_relaxed) : 0u;
        r["discontinuities"] = e.feed ? e.feed->discontinuities.load(std::memory_order_relaxed) : 0u;
        r["driftPpm"] = e.feed ? e.feed->driftPpm.load(std::memory_order_relaxed) : 0.0f;
        r["clipped"] = e.feed ? e.feed->clipped.load(std::memory_order_relaxed) : false;
        r["doubleMonitoring"] = e.doubleMonitoringSameEndpoint;
        r["originalActive"] = e.originalActive;
        r["originalMuted"] = e.originalMuted;
        r["originalEndpointId"] = e.originalEndpointId;
        r["originalEndpointName"] = e.originalEndpointName;
        routesArr.push(std::move(r));
    }

    Json snapsArr = Json::array();
    for (const auto& s : snapshots) {
        Json sj = Json::object();
        sj["slot"] = s.slot;
        sj["name"] = s.name;
        sj["populated"] = s.populated;
        sj["routeCount"] = static_cast<unsigned>(s.routes.size());
        snapsArr.push(std::move(sj));
    }

    // Grouped apps — NO `peak` or base64 `icon` here (zero 400 ms state churn!)
    Json appsArr = Json::array();
    for (const auto& g : cachedApps) {
        Json a = Json::object();
        a["pid"] = g.rootPid;
        a["exe"] = g.exe;
        a["exePath"] = g.exePath;
        a["identityKey"] = g.identityKey;
        a["name"] = g.name;
        a["endpoint"] = g.endpoint;
        a["endpointId"] = g.endpointId;
        a["active"] = g.active;
        a["muted"] = g.muted;
        a["streamCount"] = g.streamCount;
        appsArr.push(std::move(a));
    }

    Json outsArr = Json::array();
    for (const auto& ep : cachedOutputs) {
        Json o = Json::object();
        o["id"] = ep.id;
        o["name"] = ep.name;
        o["channels"] = ep.channels;
        o["sampleRate"] = ep.sampleRate;
        o["bitDepth"] = ep.bitDepth;
        o["isFloat"] = ep.isFloat;
        o["isDefault"] = ep.isDefault;
        o["isVirtual"] = ep.isVirtual;
        o["isPatchRibbonCable"] = ep.isPatchRibbonCable;
        auto dn = destNodes.find(ep.id);
        o["busClipped"] = (dn != destNodes.end()) ? dn->second->busClipped.load(std::memory_order_relaxed) : false;
        o["anySolo"] = (dn != destNodes.end()) ? dn->second->anySolo.load(std::memory_order_acquire) : false;
        outsArr.push(std::move(o));
    }

    Json insArr = Json::array();
    for (const auto& ep : cachedInputs) {
        Json i = Json::object();
        i["id"] = ep.id;
        i["name"] = ep.name;
        i["channels"] = ep.channels;
        i["sampleRate"] = ep.sampleRate;
        i["bitDepth"] = ep.bitDepth;
        i["isFloat"] = ep.isFloat;
        i["isDefault"] = ep.isDefault;
        i["isVirtual"] = ep.isVirtual;
        i["isPatchRibbonCable"] = ep.isPatchRibbonCable;
        insArr.push(std::move(i));
    }

    Json root = Json::object();
    root["revision"] = static_cast<double>(graphRevision.load(std::memory_order_relaxed));
    root["panicMute"] = panicMute.load(std::memory_order_relaxed);
    root["restoreOnLaunch"] = restoreOnLaunch.load(std::memory_order_relaxed);
    root["canUndo"] = !undoStack.empty();
    root["undoLabel"] = undoStack.empty() ? "" : undoStack.back().label;
    root["activeSceneSlot"] = activeSceneSlot;
    root["sceneModified"] = sceneModified;
    root["mmcssActive"] = globalMmcss;
    root["engineSampleRate"] = engineSampleRate;
    root["saveError"] = lastSaveError;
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
        m.push(in.rmsL);
        m.push(in.rmsR);
        routeMeters[e.config.id] = std::move(m);
    }

    Json destMeters = Json::object();
    for (const auto& [id, node] : destNodes) {
        const auto d = node->masterMeter.take();
        Json m = Json::array();
        m.push(d.peakL);
        m.push(d.peakR);
        m.push(d.rmsL);
        m.push(d.rmsR);
        m.push(node->busClipped.load(std::memory_order_relaxed));
        destMeters[toUtf8(id)] = std::move(m);
    }

    Json appPeaks = Json::object();
    for (const auto& g : cachedApps) {
        appPeaks[std::to_string(g.rootPid)] = g.peak;
    }

    Json root = Json::object();
    root["ts"] = static_cast<double>(GetTickCount64());
    root["routes"] = std::move(routeMeters);
    root["dests"] = std::move(destMeters);
    root["apps"] = std::move(appPeaks);
    return root;
}

std::wstring RoutingEngine::stateFilePath() const {
    if (!options.statePathOverride.empty()) {
        std::filesystem::path p(options.statePathOverride);
        std::error_code ec;
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        return options.statePathOverride;
    }
    PWSTR localAppData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        dir = std::wstring(localAppData) + L"\\PatchRibbon";
        CoTaskMemFree(localAppData);
    } else {
        dir = L".";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\state.json";
}

void RoutingEngine::writeStateSnapshot(const Json& doc) {
    if (!options.persistState && options.statePathOverride.empty()) return;
    const std::wstring targetPath = stateFilePath();
    const std::wstring tmpPath = targetPath + L".tmp";
    const std::wstring bakPath = targetPath + L".bak";
    const std::string payload = doc.dump();

    Handle file(CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
    if (!file || file.get() == INVALID_HANDLE_VALUE) {
        std::lock_guard lock(mutex);
        lastSaveError = L"Could not create temporary state file.";
        return;
    }
    DWORD written = 0;
    const BOOL okWrite = WriteFile(file.get(), payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
    const BOOL okFlush = okWrite && FlushFileBuffers(file.get());
    file.reset();

    if (!okWrite || !okFlush || written != payload.size()) {
        DeleteFileW(tmpPath.c_str());
        std::lock_guard lock(mutex);
        lastSaveError = L"Failed writing Patch Ribbon state file.";
        return;
    }

    // Atomic swap via ReplaceFileW (retains .bak), falling back to MoveFileExW on first run
    bool swapped = false;
    for (int attempt = 0; attempt < 3 && !swapped; ++attempt) {
        if (GetFileAttributesW(targetPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (ReplaceFileW(targetPath.c_str(), tmpPath.c_str(), bakPath.c_str(),
                REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) {
                swapped = true;
                break;
            }
        }
        if (MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            swapped = true;
            break;
        }
        Sleep(25);
    }

    std::lock_guard lock(mutex);
    if (!swapped) {
        DeleteFileW(tmpPath.c_str());
        lastSaveError = L"Failed committing Patch Ribbon state file.";
    } else {
        lastSaveError.clear();
    }
}

Json RoutingEngine::buildStateDocLocked() const {
    Json doc = Json::object();
    doc["version"] = 2;
    doc["restoreOnLaunch"] = restoreOnLaunch.load(std::memory_order_relaxed);
    Json rArr = Json::array();
    for (const auto& e : routes) rArr.push(routeConfigToJson(e.config));
    doc["routes"] = std::move(rArr);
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
    doc["snapshots"] = std::move(sArr);
    return doc;
}

// Both writers below hold saveMutex from the moment they snapshot the state until the
// file is committed. Snapshots therefore reach disk in the order they were taken, and
// the two threads never open the same temporary file at once.
void RoutingEngine::flushStateNow() {
    if (!options.persistState && options.statePathOverride.empty()) return;
    std::lock_guard saveLock(saveMutex);
    Json doc;
    {
        std::lock_guard lock(mutex);
        stateDirty = false;
        stateDirtySince = 0;
        doc = buildStateDocLocked();
    }
    writeStateSnapshot(doc);
}

// The control thread's debounced save. Skips the write when an explicit flush has
// already stored the change it was woken for.
void RoutingEngine::saveStateIfDirty() {
    std::lock_guard saveLock(saveMutex);
    Json doc;
    {
        std::lock_guard lock(mutex);
        if (!stateDirty) return;
        stateDirty = false;
        stateDirtySince = 0;
        doc = buildStateDocLocked();
    }
    writeStateSnapshot(doc);
}

void RoutingEngine::loadStateFromDisk() {
    auto tryLoadFile = [](const std::wstring& path, Json& out) -> bool {
        try {
            std::ifstream in(std::filesystem::path(path), std::ios::binary);
            if (!in) return false;
            std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (content.empty()) return false;
            out = Json::parse(content);
            return out.isObject();
        } catch (...) {
            return false;
        }
    };

    const std::wstring primary = stateFilePath();
    const std::wstring backup = primary + L".bak";
    Json root;
    bool loaded = tryLoadFile(primary, root);
    if (!loaded) {
        loaded = tryLoadFile(backup, root);
    }
    if (!loaded && options.statePathOverride.empty()) {
        // One-time migration from older Roaming AppData location if present
        PWSTR roaming = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) && roaming) {
            const std::wstring legacy = std::wstring(roaming) + L"\\PatchRibbon\\state.json";
            CoTaskMemFree(roaming);
            loaded = tryLoadFile(legacy, root);
        }
    }
    if (!loaded) return;

    std::vector<std::shared_ptr<SourceNode>> retireSrc;
    std::vector<std::shared_ptr<DestNode>> retireDst;
    {
        std::lock_guard lock(mutex);
        if (const auto* rl = root.find("restoreOnLaunch")) {
            restoreOnLaunch.store(rl->asBool(true), std::memory_order_relaxed);
        }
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
                    advanceIdFloorLocked(dst.routes);
                }
            }
        }
        if (restoreOnLaunch.load(std::memory_order_relaxed)) {
            if (const auto* rArr = root.find("routes"); rArr && rArr->isArray() && !rArr->arr().empty()) {
                std::vector<RouteConfig> loadedRoutes;
                for (const auto& rj : rArr->arr()) loadedRoutes.push_back(routeConfigFromJson(rj));
                advanceIdFloorLocked(loadedRoutes);
                std::unordered_set<std::string> seenIds;
                for (auto& cfg : loadedRoutes) {
                    if (cfg.sourceKind == SourceKind::App &&
                        cfg.sourceName.empty() && cfg.sourceExe.empty() && cfg.sourceIdentityKey.empty()) {
                        continue; // Skip unidentifiable orphan routes from legacy CLI sessions
                    }
                    if (cfg.sourceKind == SourceKind::App && cfg.sourceName.empty()) {
                        cfg.sourceName = !cfg.sourceExe.empty() ? cfg.sourceExe : L"Unknown App";
                    }
                    if (cfg.id.empty() || !seenIds.insert(cfg.id).second) {
                        cfg.id = "r-" + std::to_string(nextRouteSeq.fetch_add(1));
                        seenIds.insert(cfg.id);
                    }
                    if (cfg.sourceKind == SourceKind::App) cfg.sourcePid = 0; // Re-resolved live on first control tick
                    auto feed = std::make_shared<RouteFeed>();
                    feed->routeId = cfg.id;
                    feed->smoothedFaderLinear = dbToLinear(cfg.gainDb);
                    RouteEntry entry;
                    entry.config = std::move(cfg);
                    entry.feed = std::move(feed);
                    routes.push_back(std::move(entry));
                }
                if (!routes.empty()) {
                    // Engage Safe Mute on restored launch so speakers never blast unexpectedly!
                    panicMute.store(true, std::memory_order_release);
                    rebuildGraphLocked(retireSrc, retireDst);
                }
            }
        }
    }
    retireSrc.clear();
    retireDst.clear();
}

} // namespace patch_ribbon
