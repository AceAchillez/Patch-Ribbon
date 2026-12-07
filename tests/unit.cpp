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

// 2. 4-point Cubic Hermite resampler HF flatness under +150 ppm drift & paused-app starvation
void testCubicHermiteDriftAndStarvation() {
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
    require(rippleDb < 0.35, "15 kHz HF amplitude ripple exceeded 0.35 dB under +150 ppm drift");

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
} // namespace

int main() {
    try {
        testSpscRingStress();
        testCubicHermiteDriftAndStarvation();
        testNominalRateConversion();
        testRouteIdsAndAtomicBackup();
        testGuardAndJson();
        std::cout << "ALL PATCH RIBBON UNIT TESTS PASSED\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UNIT TEST FAILED: " << e.what() << "\n";
        return 1;
    }
}
