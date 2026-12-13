#include "dsp.hpp"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include "engine.hpp"
#endif

using namespace patch_ribbon;
using Clock = std::chrono::steady_clock;

// Run identically against both revisions. Include producer writes and every
// output sample in the measurement; keep signal generation outside the timer.
static void measure(unsigned src, unsigned dst, unsigned frames, bool silent, bool drift, bool muted) {
    StereoRing ring;
    AdaptiveResampler dsp;
    dsp.configure(src, dst, 1536);
    std::atomic<unsigned> over{0}, under{0}, reset{0};
    std::vector<StereoFrame> input(2048), output(frames);
    if (!silent) {
        for (unsigned i = 0; i < input.size(); ++i)
            input[i] = {float(0.6 * std::sin(i * 0.47)), float(0.36 * std::cos(i * 1.79))};
    }
    const double ratio = double(src) / dst * (drift ? 1.00015 : 1.0);
    ring.push(input.data(), 1536 - size_t(frames * ratio), over);
    double fraction = 0, checksum = 0;
    constexpr unsigned blocks = 6000;
    std::vector<double> times;
    for (unsigned trial = 0; trial < 6; ++trial) {
        auto start = Clock::now();
        for (unsigned i = 0; i < blocks; ++i) {
            fraction += frames * ratio;
            auto n = size_t(fraction);
            fraction -= n;
            ring.push(input.data(), n, over);
#ifdef PATCH_RIBBON_BASELINE
            auto result = dsp.pull(ring, output.data(), frames, under, reset);
#else
            auto result = dsp.pull(ring, muted ? nullptr : output.data(), frames, under, reset);
#endif
            if (!result.hasAudio || over || under || reset) throw std::runtime_error("audio discontinuity");
            if (!muted) for (auto sample : output) checksum += sample.left + sample.right;
            checksum += double(result.measuredFill) * 1e-8;
        }
        auto ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
        if (trial) times.push_back(ns / (blocks * frames));
    }
    std::sort(times.begin(), times.end());
    std::printf("%u->%u frames=%u %s median=%.3f ns/frame check=%.6f\n", src, dst, frames,
        muted ? "muted" : silent ? "silence" : drift ? "drift" : "locked", times[2], checksum);
}

int main(int argc, char**) {
    std::printf("Persistent bytes: resampler=%zu stereo_ring=%zu\n",
                sizeof(AdaptiveResampler), sizeof(StereoRing));
#ifdef _WIN32
    if (argc > 1) {
        EngineOptions opts;
        opts.persistState = false;
        RoutingEngine engine(opts);
        Sleep(1500);
#ifndef PATCH_RIBBON_BASELINE
        if (argc > 2) engine.setWindowVisible(false);
#endif
        auto cpu = [] {
            FILETIME start{}, end{}, kernel{}, user{};
            GetProcessTimes(GetCurrentProcess(), &start, &end, &kernel, &user);
            auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
            return (ticks(user) + ticks(kernel)) * 0.0001;
        };
        for (int i = 0; i < (argc > 2 ? 3 : 6); ++i) {
            const auto start = cpu();
            Sleep(10000);
            const auto elapsed = cpu() - start;
            const auto s = engine.getFullStateJson();
            std::printf("engine idle CPU %.3f ms/10s apps=%zu outputs=%zu inputs=%zu\n", elapsed,
                s.find("apps")->arr().size(), s.find("outputs")->arr().size(), s.find("inputs")->arr().size());
        }
        return 0;
    }
#else
    (void)argc;
#endif
    measure(48000, 48000, 128, false, false, false);
    measure(48000, 48000, 480, false, true, false);
    measure(44100, 48000, 480, false, true, false);
    measure(96000, 48000, 480, false, true, false);
    measure(48000, 48000, 480, true, true, false);
    measure(48000, 48000, 480, false, true, true);
}
