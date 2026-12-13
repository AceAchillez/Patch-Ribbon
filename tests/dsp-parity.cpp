// Put the unmodified baseline src/dsp.hpp on the include path as dsp-baseline.hpp.
// Both engines run in one process under the same compiler and FP settings.
#define patch_ribbon original
#include "dsp-baseline.hpp"
#undef patch_ribbon
#include "dsp.hpp"
#include <cstdio>
#include <random>
#include <stdexcept>
#include <vector>

int main() {
    std::mt19937 random(7321);
    double maxError = 0;
    unsigned long long compared = 0, discarded = 0, resets = 0, pauses = 0;
    for (unsigned src : {12000u, 44100u, 48000u, 88200u, 96000u, 192000u}) {
        original::StereoRing before;
        patch_ribbon::StereoRing after;
        original::AdaptiveResampler oldDsp;
        patch_ribbon::AdaptiveResampler newDsp;
        oldDsp.configure(src, 48000, 2048);
        newDsp.configure(src, 48000, 2048);
        std::atomic<unsigned> ov1{0}, un1{0}, hr1{0}, ov2{0}, un2{0}, hr2{0};
        constexpr unsigned maxInput = 4096 * 4 + 1;
        std::vector<original::StereoFrame> a(maxInput), x(4096);
        std::vector<patch_ribbon::StereoFrame> b(maxInput), y(4096);
        for (unsigned i = 0; i < 2500; ++i) {
            const unsigned frames = i % 111 == 0 ? 4096 : 1 + random() % 760;
            unsigned n = (frames * src + 24000) / 48000 + (i % 14 == 0);
            if (i % 127 < 10) n = 0;
            if (i % 181 == 0) n = 9000;
            const bool silence = i % 49 < 12;
            const bool muted = i % 37 < 8;
            auto sample = [&] { return float(int(random() % 20001) - 10000) * 0.0001f; };
            for (unsigned j = 0; j < n; ++j) {
                a[j] = {sample(), sample()};
                b[j] = {a[j].left, a[j].right};
            }
            before.push(silence ? nullptr : a.data(), n, ov1);
            after.push(silence ? nullptr : b.data(), n, ov2);
            auto r = oldDsp.pull(before, x.data(), frames, un1, hr1);
            auto s = newDsp.pull(after, muted ? nullptr : y.data(), frames, un2, hr2);
            if (r.hasAudio != s.hasAudio || r.isStarved != s.isStarved || r.measuredFill != s.measuredFill ||
                r.currentTrimPpm != s.currentTrimPpm || before.available() != after.available() ||
                ov1.load() != ov2.load() || un1.load() != un2.load() || hr1.load() != hr2.load())
                throw std::runtime_error("ring, drift controller or diagnostics diverged");
            if (s.isStarved) ++pauses;
            if (muted) {
                discarded += frames;
                continue;
            }
            for (unsigned j = 0; j < frames; ++j) {
                const auto delta = std::max(std::abs(double(x[j].left) - y[j].left),
                                            std::abs(double(x[j].right) - y[j].right));
                if (!std::isfinite(y[j].left) || !std::isfinite(y[j].right) || delta > 1e-6)
                    throw std::runtime_error("stereo output exceeded absolute error threshold");
                maxError = std::max(maxError, delta);
            }
            compared += frames;
        }
        resets += hr2.load();
    }
    if (!resets || !pauses) throw std::runtime_error("recovery paths were not exercised");
    std::printf("PASS %llu stereo frames, %llu muted, %llu resets, %llu starved pulls, max error %.9g\n",
                compared, discarded, resets, pauses, maxError);
}
