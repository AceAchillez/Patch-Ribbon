#include "cable_manager.hpp"
#include "dsp.hpp"
#include "engine.hpp"
#include "json.hpp"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace patch_ribbon;

namespace {
void require(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

// 1. Strict SPSC cross-thread 1M-frame stress test + overrun safety
void testSpscRingStress() {
    StereoRing ring;
    std::atomic<unsigned> overruns{0};
    constexpr std::size_t totalFrames = 1'000'000;
    std::atomic<bool> producerDone{false};

    std::thread producer([&] {
        std::vector<StereoFrame> chunk(128);
        std::size_t seq = 0;
        while (seq < totalFrames) {
            const std::size_t n = std::min<std::size_t>(chunk.size(), totalFrames - seq);
            for (std::size_t i = 0; i < n; ++i) {
                const float v = static_cast<float>(seq + i);
                chunk[i] = {v, -v};
            }
            std::size_t pushed = 0;
            while (pushed < n) {
                const std::size_t w = ring.push(chunk.data() + pushed, n - pushed, overruns);
                pushed += w;
                if (w == 0) std::this_thread::yield();
            }
            seq += n;
        }
        producerDone.store(true, std::memory_order_release);
    });

    std::size_t received = 0;
    while (received < totalFrames) {
        StereoFrame f{};
        if (ring.popOne(f)) {
            const float expected = static_cast<float>(received);
            require(f.left == expected && f.right == -expected, "SPSC frame corruption or reorder");
            ++received;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();
    require(received == totalFrames, "SPSC did not receive all 1M frames");

    // Verify overrun drops excess without corrupting consumer cursor
    std::atomic<unsigned> ov2{0};
    std::vector<StereoFrame> burst(kRingCapacity + 500, StereoFrame{1.0f, 2.0f});
    const std::size_t pushed = ring.push(burst.data(), burst.size(), ov2);
    require(pushed == kRingCapacity - 1, "Overrun must stop at capacity - 1");
    require(ov2.load() == 1, "Overrun counter must increment");
    require(ring.available() == kRingCapacity - 1, "Available count must stay bounded after overrun");
    std::cout << "[PASS] SPSC 1M-frame stress & overrun safety\n";
}

// 2. Sinc resampler HF flatness under +150 ppm drift & paused-app starvation
void testSincDriftAndStarvation() {
    StereoRing ring;
    AdaptiveResampler resampler;
    resampler.configure(48000, 48000, 768);
    std::atomic<unsigned> overruns{0}, underruns{0}, hardResets{0};

    constexpr double freq = 15000.0; // High-frequency 15 kHz tone that exposes linear-interp pumping
    constexpr double tau = 2.0 * std::numbers::pi;
    std::size_t srcIdx = 0;
    std::vector<StereoFrame> inBuf(480), outBuf(480);

    // Feed 5 seconds with +150 ppm clock drift (producer runs slightly faster)
    double prodFrac = 0.0;
    double minPeak = 10.0, maxPeak = 0.0;
    for (int block = 0; block < 500; ++block) {
        prodFrac += 480.0 * 1.00015;
        const std::size_t nIn = static_cast<std::size_t>(prodFrac);
        prodFrac -= static_cast<double>(nIn);
        inBuf.resize(nIn);
        for (std::size_t i = 0; i < nIn; ++i) {
            const float s = static_cast<float>(0.5 * std::sin(tau * freq * static_cast<double>(srcIdx++) / 48000.0));
            inBuf[i] = {s, -s};
        }
        ring.push(inBuf.data(), nIn, overruns);
        const auto res = resampler.pull(ring, outBuf.data(), 480, underruns, hardResets);
        if (block > 120 && res.hasAudio) {
            float blockPeak = 0.0f;
            for (const auto& f : outBuf) blockPeak = std::max(blockPeak, std::abs(f.left));
            minPeak = std::min<double>(minPeak, blockPeak);
            maxPeak = std::max<double>(maxPeak, blockPeak);
        }
    }
    require(overruns.load() == 0 && underruns.load() == 0 && hardResets.load() == 0,
        "Drift run should have zero overruns, underruns, or hard resets");
    const double rippleDb = 20.0 * std::log10(maxPeak / std::max(1e-6, minPeak));
    require(minPeak > 0.45 && maxPeak < 0.55 && rippleDb < 0.35,
        "15 kHz signal missing, out of range, or ripple exceeded 0.35 dB under +150 ppm drift");

    // Verify paused-app starvation freezes PI and does NOT inflate underruns
    const unsigned underrunsBeforePause = underruns.load();
    for (int idle = 0; idle < 30; ++idle) {
        resampler.pull(ring, outBuf.data(), 480, underruns, hardResets);
    }
    require(underruns.load() <= underrunsBeforePause + 1, "Paused app must not continuously inflate underruns");
    std::cout << "[PASS] 16-tap Blackman sinc 15 kHz +150 ppm flatness (ripple " << rippleDb << " dB) & pause starvation\n";
}

// 3. Nominal rate conversion (44.1 -> 48 kHz)
void testNominalRateConversion() {
    StereoRing ring;
    AdaptiveResampler resampler;
    resampler.configure(44100, 48000, 768);
    std::atomic<unsigned> ov{0}, un{0}, hr{0};
    std::vector<StereoFrame> inBuf(441), outBuf(480);
    std::size_t idx = 0;
    for (int block = 0; block < 100; ++block) {
        for (std::size_t i = 0; i < 441; ++i) {
            const float s = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(idx++) / 44100.0));
            inBuf[i] = {s, s};
        }
        ring.push(inBuf.data(), 441, ov);
        resampler.pull(ring, outBuf.data(), 480, un, hr);
    }
    require(ov.load() == 0 && un.load() == 0 && hr.load() == 0, "44.1 -> 48 kHz nominal conversion glitched");
    std::cout << "[PASS] Nominal rate conversion (44.1 -> 48 kHz)\n";
}

// 3b. Multi-resolution & extreme cross-rate conversion reliability across 44.1..192 kHz
void testMultiResolutionCrossRates() {
    struct RatePair { unsigned src; unsigned dst; };
    const RatePair pairs[] = {
        {44100, 44100}, {48000, 48000}, {88200, 88200},
        {96000, 96000}, {176400, 176400}, {192000, 192000},
        {48000, 96000}, {96000, 48000},
        {44100, 88200}, {88200, 44100},
        {88200, 48000}, {176400, 44100},
        {192000, 44100}, {44100, 192000},
        {192000, 48000}, {48000, 192000}
    };
    constexpr double tau = 2.0 * std::numbers::pi;
    constexpr double freq = 1000.0;

    for (const auto& pair : pairs) {
        // Use 5 ms blocks so even 192 kHz (960 frames/block) stays well inside the 8192-frame ring.
        const std::size_t outFrames = std::max<std::size_t>(128, pair.dst / 200);
        const double inPerBlock = static_cast<double>(outFrames) * static_cast<double>(pair.src) / static_cast<double>(pair.dst);
        const std::size_t minNeeded = static_cast<std::size_t>(std::ceil(inPerBlock)) + AdaptiveResampler::kTaps;
        const std::size_t prefill = std::clamp<std::size_t>(minNeeded + 512, kDefaultPrefill, kRingCapacity / 2 - 256);

        StereoRing ring;
        AdaptiveResampler resampler;
        resampler.configure(pair.src, pair.dst, prefill);
        std::atomic<unsigned> ov{0}, un{0}, hr{0};
        std::vector<StereoFrame> inBuf, outBuf(outFrames);

        std::size_t srcIdx = 0;
        double frac = 0.0;
        double peak = 0.0;
        bool sawSteadyAudio = false;
        const std::size_t blocks = 120; // 0.6 s per rate pair

        // Pre-fill just above targetFill so the very first pull starts primed smoothly.
        const std::size_t primeCount = prefill + 64;
        inBuf.resize(primeCount);
        for (std::size_t i = 0; i < primeCount; ++i) {
            const float s = static_cast<float>(0.5 * std::sin(tau * freq * static_cast<double>(srcIdx++) / static_cast<double>(pair.src)));
            inBuf[i] = {s, -s};
        }
        ring.push(inBuf.data(), primeCount, ov);

        for (std::size_t b = 0; b < blocks; ++b) {
            frac += inPerBlock;
            const std::size_t nIn = static_cast<std::size_t>(frac);
            frac -= static_cast<double>(nIn);
            inBuf.resize(nIn);
            for (std::size_t i = 0; i < nIn; ++i) {
                const float s = static_cast<float>(0.5 * std::sin(tau * freq * static_cast<double>(srcIdx++) / static_cast<double>(pair.src)));
                inBuf[i] = {s, -s};
            }
            ring.push(inBuf.data(), nIn, ov);
            const auto res = resampler.pull(ring, outBuf.data(), outFrames, un, hr);
            for (const auto& f : outBuf) {
                require(std::isfinite(f.left) && std::isfinite(f.right), "Resampler emitted NaN or Inf");
                if (b > 30 && res.hasAudio) {
                    peak = std::max<double>(peak, std::abs(f.left));
                    sawSteadyAudio = true;
                }
            }
        }
        require(ov.load() == 0 && un.load() == 0 && hr.load() == 0,
            "Multi-resolution cross-rate conversion had overrun, underrun, or hard reset");
        require(sawSteadyAudio && peak > 0.42 && peak < 0.58,
            "Multi-resolution 1 kHz tone passband outside tolerance");
    }
    std::cout << "[PASS] Multi-resolution & extreme cross-rate conversion (44.1..192 kHz, 16 pairs)\n";

    // High-resolution 192 kHz -> 44.1 kHz real-world 20 ms callback bursts (3840-frame capture -> 882-frame render)
    {
        StereoRing burstRing;
        AdaptiveResampler burstResampler;
        burstResampler.configure(192000, 44100, 4608);
        std::atomic<unsigned> ov{0}, un{0}, hr{0};
        constexpr double burstTau = 2.0 * std::numbers::pi;
        std::size_t srcIdx = 0;
        std::vector<StereoFrame> inBurst(3840), outBlock(882);
        double maxPeak = 0.0;
        for (int iter = 0; iter < 60; ++iter) {
            for (std::size_t i = 0; i < inBurst.size(); ++i) {
                const float s = static_cast<float>(0.5 * std::sin(burstTau * 1000.0 * static_cast<double>(srcIdx++) / 192000.0));
                inBurst[i] = {s, -s};
            }
            burstRing.push(inBurst.data(), inBurst.size(), ov);
            const auto res = burstResampler.pull(burstRing, outBlock.data(), outBlock.size(), un, hr);
            if (iter >= 10 && res.hasAudio) {
                for (const auto& f : outBlock) {
                    require(std::isfinite(f.left) && std::isfinite(f.right), "Non-finite output in 20 ms 192->44.1 burst");
                    maxPeak = std::max<double>(maxPeak, std::abs(f.left));
                }
            }
        }
        require(ov.load() == 0 && un.load() == 0 && hr.load() == 0,
            "192 kHz -> 44.1 kHz 20 ms bursts must have zero overruns, underruns, or hard resets");
        require(maxPeak > 0.42 && maxPeak < 0.58, "192 kHz -> 44.1 kHz 20 ms burst tone amplitude out of range");
        std::cout << "[PASS] 192 kHz -> 44.1 kHz 20 ms burst headroom (3840-frame packets, zero hard resets)\n";
    }
}

// 4. Route ID uniqueness across save -> restart -> recall -> add, plus atomic .bak recovery
void testRouteIdsAndAtomicBackup() {
    const auto tmpDir = std::filesystem::temp_directory_path() / "patch_ribbon_unit_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    const std::wstring stateFile = (tmpDir / "state.json").wstring();

    {
        EngineOptions opts;
        opts.persistState = true;
        opts.statePathOverride = stateFile;
        RoutingEngine e1(opts);
        RouteConfig r1; r1.sourceKind = SourceKind::App; r1.sourceExe = L"a.exe"; r1.destEndpointId = L"dest-1";
        RouteConfig r2; r2.sourceKind = SourceKind::App; r2.sourceExe = L"b.exe"; r2.destEndpointId = L"dest-2";
        const auto id1 = e1.addRoute(r1);
        const auto id2 = e1.addRoute(r2);
        require(id1 == "r-1" && id2 == "r-2", "Initial IDs should be r-1 and r-2");
        e1.saveSnapshot(1, "Studio");
        e1.flushStateNow();
    }

    // Corrupt primary state.json to verify .bak fallback recovery!
    {
        EngineOptions opts;
        opts.persistState = true;
        opts.statePathOverride = stateFile;
        RoutingEngine eSave2(opts);
        eSave2.saveSnapshot(2, "BackupCheck"); // Creates state.json.bak via ReplaceFileW!
    }
    {
        std::ofstream corrupt(std::filesystem::path(stateFile), std::ios::binary | std::ios::trunc);
        corrupt << "{ truncated";
    }

    {
        EngineOptions opts;
        opts.persistState = true;
        opts.statePathOverride = stateFile;
        RoutingEngine e2(opts);
        require(e2.recallSnapshot(1), "Should recover Scene 1 from .bak after primary truncation");
        RouteConfig r3; r3.sourceKind = SourceKind::App; r3.sourceExe = L"c.exe"; r3.destEndpointId = L"dest-3";
        const auto id3 = e2.addRoute(r3);
        require(id3 != "r-1" && id3 != "r-2", "New route after recall must NEVER collide with r-1 or r-2!");
        require(e2.undo(), "Engine Undo must roll back added route");
    }

    std::filesystem::remove_all(tmpDir, ec);
    std::cout << "[PASS] Route ID uniqueness, .bak recovery, and Engine Undo\n";
}

void testHiddenSave() {
    const auto dir = std::filesystem::temp_directory_path() /
        ("patch-ribbon-hidden-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    const auto path = dir / "state.json";
    {
        EngineOptions opts;
        opts.statePathOverride = path.wstring();
        RoutingEngine engine(opts);
        engine.setWindowVisible(false);
        Sleep(350);
        engine.setRestoreOnLaunch(false);
        for (int i = 0; i < 60 && !std::filesystem::exists(path); ++i) Sleep(50);
        std::ifstream file(path);
        std::string contents((std::istreambuf_iterator<char>(file)), {});
        auto doc = Json::parse(contents);
        require(doc.find("restoreOnLaunch") && !doc.find("restoreOnLaunch")->asBool(true),
            "hidden workspace must save a pending edit before teardown");
        engine.setWindowVisible(true);
        engine.setWindowVisible(false);
    }
    std::filesystem::remove_all(dir);
    std::cout << "[PASS] Empty hidden workspace wakes for a debounced save and shutdown\n";
}

// 5. Feedback guard + JSON depth & surrogate pair hardening
void testGuardAndJson() {
    require(RoutingEngine::isFeedbackOrLoopRisk(SourceKind::CaptureDevice, L"USB Mic", L"Speakers"),
        "Mic capture must trigger feedback guard");
    require(RoutingEngine::isFeedbackOrLoopRisk(SourceKind::SystemAudio, L"System Audio", L"Speakers"),
        "System Audio must trigger feedback guard");
    require(RoutingEngine::isFeedbackOrLoopRisk(SourceKind::App, L"CABLE Output", L"CABLE Input"),
        "VB-CABLE loop must trigger feedback guard");
    require(!RoutingEngine::isFeedbackOrLoopRisk(SourceKind::App, L"Spotify", L"Headphones"),
        "Normal app route must not trigger feedback guard");

    // Patch Ribbon Cable naming & pair-aware feedback guard
    require(isPatchRibbonCableName(L"Patch Ribbon Cable A In"), "Patch Ribbon Cable A In should be recognized");
    require(isPatchRibbonCableName(L"Patch Ribbon Cable B Out"), "Patch Ribbon Cable B Out should be recognized");
    require(isVirtualEndpointName(L"Patch Ribbon Cable A In"), "Patch Ribbon Cable must also flag isVirtual");
    require(!isPatchRibbonCableName(L"CABLE Input (VB-Audio Virtual Cable)"), "VB-CABLE must not flag as Patch Ribbon Cable");
    require(CableManager::isSamePatchRibbonCablePair(L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable A In"),
        "Cable A Out -> Cable A In must be detected as same-cable pair");
    require(!CableManager::isSamePatchRibbonCablePair(L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable B In"),
        "Cable A Out -> Cable B In must NOT be flagged as same-cable pair");
    require(RoutingEngine::isDirectCableLoop(L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable A In"),
        "Direct cable loop must trigger for Cable A -> Cable A");
    require(!RoutingEngine::isDirectCableLoop(L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable B In"),
        "Cross-cable chaining Cable A -> Cable B must NOT trigger direct loop");
    require(RoutingEngine::isFeedbackOrLoopRisk(SourceKind::App, L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable A In"),
        "Patch Ribbon Cable A self-loop must trigger feedback guard");
    require(!RoutingEngine::isFeedbackOrLoopRisk(SourceKind::App, L"Patch Ribbon Cable A Out", L"Patch Ribbon Cable B In"),
        "Cross-cable app-level check Cable A -> Cable B must not trigger direct loop");

    // Multi-bit-depth WASAPI PCM encode/decode verification (16, 24-packed, 24-in-32, 32-int, 32-float + NaN/clamp)
    {
        const float src[4] = {0.5f, -0.5f, 1.5f, std::numeric_limits<float>::quiet_NaN()};
        const auto checkKind = [&](PcmSampleKind kind, unsigned bytesPerSample, float tol) {
            std::vector<BYTE> wire(2 * 2 * bytesPerSample, 0);
            float dst[4] = {};
            encodeFloatToPcm(kind, src, 2, 2, 2 * bytesPerSample, wire.data());
            decodePcmToFloat(kind, wire.data(), 2, 2, 2 * bytesPerSample, dst);
            require(std::abs(dst[0] - 0.5f) <= tol && std::abs(dst[1] + 0.5f) <= tol,
                "PCM encode/decode precision check failed");
            if (kind == PcmSampleKind::Float32) {
                require(std::isfinite(dst[2]) && std::abs(dst[2] - 1.5f) <= tol,
                    "Float32 headroom preservation failed");
            } else {
                require(std::isfinite(dst[2]) && dst[2] >= 0.99f && dst[2] <= 1.01f,
                    "PCM encode/decode clamping failed");
            }
            require(std::isfinite(dst[3]) && dst[3] == 0.0f,
                "PCM encode/decode NaN sanitization failed");
        };
        checkKind(PcmSampleKind::Float32, 4, 1e-7f);
        checkKind(PcmSampleKind::Pcm32, 4, 1e-6f);
        checkKind(PcmSampleKind::Pcm24In32, 4, 2e-6f);
        checkKind(PcmSampleKind::Pcm24Packed, 3, 2e-6f);
        checkKind(PcmSampleKind::Pcm16, 2, 1e-4f);
    }

    // UTF-16 surrogate pair decoding (\uD83D\uDD0A = U+1F50A speaker emoji: F0 9F 94 8A)
    const Json j = Json::parse("\"\\uD83D\\uDD0A\"");
    const std::string utf8 = j.asString();
    require(utf8.size() == 4 && static_cast<unsigned char>(utf8[0]) == 0xF0 &&
        static_cast<unsigned char>(utf8[1]) == 0x9F &&
        static_cast<unsigned char>(utf8[2]) == 0x94 &&
        static_cast<unsigned char>(utf8[3]) == 0x8A, "UTF-16 surrogate pair failed");

    // Nesting depth > 64 must throw cleanly
    std::string deep(70, '[');
    deep.append(70, ']');
    bool threw = false;
    try { (void)Json::parse(deep); } catch (...) { threw = true; }
    require(threw, "JSON depth > 64 must throw");
    std::cout << "[PASS] Feedback/loop guard & JSON surrogate/depth hardening\n";
}

// 6. The control thread's debounced save and an explicit flush from another thread
//    must not collide: the newest state reaches disk and neither writer reports an error.
void testConcurrentSaves() {
    const auto dir = std::filesystem::temp_directory_path() /
        ("patch-ribbon-save-race-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    const auto path = dir / "state.json";
    const std::wstring tmp = path.wstring() + L".tmp";
    unsigned overlaps = 0;
    constexpr int rounds = 5;
    {
        EngineOptions opts;
        opts.statePathOverride = path.wstring();
        RoutingEngine engine(opts);
        bool value = true;
        for (int round = 0; round < rounds; ++round) {
            value = !value;
            engine.setRestoreOnLaunch(value); // arms the 500 ms debounced save
            // Wait for the control thread's temporary file, then save from this thread as well.
            const auto deadline = GetTickCount64() + 1500;
            while (GetTickCount64() < deadline) {
                if (GetFileAttributesW(tmp.c_str()) != INVALID_FILE_ATTRIBUTES) { ++overlaps; break; }
                std::this_thread::yield();
            }
            value = !value;
            engine.setRestoreOnLaunch(value); // the newest state
            engine.flushStateNow();
            Sleep(120); // let a losing writer finish before reading the result
            std::ifstream file(path, std::ios::binary);
            const std::string contents((std::istreambuf_iterator<char>(file)), {});
            const auto doc = Json::parse(contents);
            require(doc.find("restoreOnLaunch") && doc.find("restoreOnLaunch")->asBool(!value) == value,
                "an explicit flush must leave the newest state on disk");
            const auto state = engine.getFullStateJson();
            require(state.find("saveError") && state.find("saveError")->asString().empty(),
                "overlapping saves must not report a save error");
        }
    }
    std::filesystem::remove_all(dir);
    std::cout << "[PASS] Overlapping debounced save and explicit flush (" << overlaps << " of " << rounds
        << " rounds overlapped)\n";
}

// 7. Removing a route or changing its destination returns at once: the fade-out and the
//    stream teardown happen on the control thread, not on the caller (the UI thread).
void testRouteEditsDoNotBlock() {
    EngineOptions opts;
    opts.persistState = false;
    RoutingEngine engine(opts);
    Sleep(100); // let the control thread start
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const auto timedMs = [&](const auto& call) {
        LARGE_INTEGER begin{}, end{};
        QueryPerformanceCounter(&begin);
        call();
        QueryPerformanceCounter(&end);
        return 1000.0 * static_cast<double>(end.QuadPart - begin.QuadPart) / static_cast<double>(frequency.QuadPart);
    };
    std::vector<double> removeMs, moveMs;
    for (int i = 0; i < 9; ++i) {
        RouteConfig r;
        r.sourceKind = SourceKind::CaptureDevice;
        r.sourceEndpointId = L"missing-input-" + std::to_wstring(i);
        r.sourceName = L"Line " + std::to_wstring(i);
        r.destEndpointId = L"missing-output-" + std::to_wstring(i);
        r.destName = L"Bus " + std::to_wstring(i);
        const auto id = engine.addRoute(r);
        Sleep(30);
        Json patch = Json::object();
        patch["destEndpointId"] = std::string("moved-output-") + std::to_string(i);
        moveMs.push_back(timedMs([&] { require(engine.updateRoute(id, patch), "route must accept a new destination"); }));
        Sleep(30);
        removeMs.push_back(timedMs([&] { require(engine.removeRoute(id), "route must be removable"); }));
        require(engine.getFullStateJson().find("routes")->arr().empty(), "a removed route must leave the state at once");
    }
    std::sort(removeMs.begin(), removeMs.end());
    std::sort(moveMs.begin(), moveMs.end());
    const double removeMedian = removeMs[removeMs.size() / 2];
    const double moveMedian = moveMs[moveMs.size() / 2];
    require(removeMedian < 10.0, "removeRoute must not wait for the fade-out or a thread join");
    require(moveMedian < 10.0, "a destination change must not wait for the fade-out or a thread join");
    Sleep(150); // the control thread finishes the fades and joins the retired streams
    RouteConfig again;
    again.sourceKind = SourceKind::CaptureDevice;
    again.sourceEndpointId = L"missing-input-0";
    again.destEndpointId = L"missing-output-0";
    require(!engine.addRoute(again).empty(), "routes must be addable after deferred teardown");
    std::cout << "[PASS] Route removal and destination change return without waiting (median "
        << removeMedian << " ms and " << moveMedian << " ms)\n";
}

// Optional integration mode. Start before verify-route.cjs and keep this
// engine alive past fixture exit to exercise the persistent session cache.
void watchFixtureSessions() {
    EngineOptions opts;
    opts.persistState = false;
    RoutingEngine engine(opts);
    bool playing = false;
    auto deadline = GetTickCount64() + 30000;
    for (;;) {
        auto state = engine.getFullStateJson();
        bool found = false;
        for (const auto& app : state.find("apps")->arr()) {
            if (app.find("exe")->asString() == "patch-ribbon-signal.exe" && app.find("active")->asBool()) {
                found = true;
                if (app.find("streamCount")->asUint() >= 2) playing = true;
            }
        }
        if (playing && !found) break;
        require(GetTickCount64() < deadline, "fixture sessions did not appear and disappear");
        Sleep(100);
    }
    std::cout << "[PASS] Live app discovery, grouping and exit in a running engine\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--watch-fixtures") {
            watchFixtureSessions();
            return 0;
        }
        testSpscRingStress();
        testSincDriftAndStarvation();
        testNominalRateConversion();
        testMultiResolutionCrossRates();
        testRouteIdsAndAtomicBackup();
        testGuardAndJson();
        testHiddenSave();
        testConcurrentSaves();
        testRouteEditsDoNotBlock();
        std::cout << "ALL PATCH RIBBON UNIT TESTS PASSED\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UNIT TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
