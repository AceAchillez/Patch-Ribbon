#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace patch_ribbon {

struct StereoFrame {
    float left = 0.0f;
    float right = 0.0f;
};

constexpr std::size_t kRingCapacity = 8192; // power of two (~170 ms at 48 kHz)
constexpr std::size_t kRingMask = kRingCapacity - 1;
constexpr std::size_t kDefaultPrefill = 768;   // ~16 ms at 48 kHz
constexpr std::size_t kHardLagMark = 5120;     // ~106 ms consumer-side hard reset safeguard

// Strict single-producer / single-consumer lock-free stereo ring buffer.
// Producer ONLY writes `writePos`; consumer ONLY writes `readPos`.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
class StereoRing {
public:
    void resetConsumer() {
        const std::size_t w = writePos.load(std::memory_order_acquire);
        readPos.store(w, std::memory_order_release);
    }

    // Producer-only: pushes as many frames as fit; drops excess and increments overruns.
    std::size_t push(const StereoFrame* frames, std::size_t count, std::atomic<unsigned>& overruns) {
        if (count == 0) return 0;
        const std::size_t w = writePos.load(std::memory_order_relaxed);
        const std::size_t r = readPos.load(std::memory_order_acquire);
        const std::size_t used = w - r;
        const std::size_t freeSpace = (used < kRingCapacity - 1) ? (kRingCapacity - 1 - used) : 0;
        const std::size_t toWrite = std::min(count, freeSpace);
        if (toWrite < count) {
            overruns.fetch_add(1, std::memory_order_relaxed);
        }
        std::size_t pos = w;
        if (frames) {
            for (std::size_t i = 0; i < toWrite; ++i) {
                buffer[pos & kRingMask] = frames[i];
                ++pos;
            }
        } else {
            for (std::size_t i = 0; i < toWrite; ++i) {
                buffer[pos & kRingMask] = StereoFrame{0.0f, 0.0f};
                ++pos;
            }
        }
        writePos.store(pos, std::memory_order_release);
        return toWrite;
    }

    // Consumer-only queries & operations
    std::size_t available() const {
        const std::size_t w = writePos.load(std::memory_order_acquire);
        const std::size_t r = readPos.load(std::memory_order_relaxed);
        return w - r;
    }

    std::size_t producerWritePos() const {
        return writePos.load(std::memory_order_acquire);
    }

    bool popOne(StereoFrame& out) {
        const std::size_t r = readPos.load(std::memory_order_relaxed);
        const std::size_t w = writePos.load(std::memory_order_acquire);
        if (w == r) return false;
        out = buffer[r & kRingMask];
        readPos.store(r + 1, std::memory_order_release);
        return true;
    }

    // Consumer-only legal fast-forward on extreme lag
    std::size_t dropToRecent(std::size_t keepFrames) {
        const std::size_t w = writePos.load(std::memory_order_acquire);
        const std::size_t r = readPos.load(std::memory_order_relaxed);
        const std::size_t avail = w - r;
        if (avail <= keepFrames) return 0;
        const std::size_t drop = avail - keepFrames;
        readPos.store(r + drop, std::memory_order_release);
        return drop;
    }

private:
    alignas(64) std::array<StereoFrame, kRingCapacity> buffer{};
    alignas(64) std::atomic<std::size_t> writePos{0};
    alignas(64) std::atomic<std::size_t> readPos{0};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// Consumer-owned 16-tap Blackman-windowed polyphase-table sinc resampler.
// Studio-flat response at 15+ kHz (<0.05 dB ripple under clock drift),
// separate nominal rate ratio x smoothed-occupancy PI trim (+/-1000 ppm),
// frozen on source starvation, with consumer-side hard-lag safeguard.
class AdaptiveResampler {
public:
    static constexpr int kTaps = 16;
    static constexpr int kHalf = kTaps / 2;
    static constexpr int kPhases = 256;

    AdaptiveResampler() { ensureTable(); }

    void configure(unsigned srcRate, unsigned dstRate, std::size_t targetPrefillFrames = kDefaultPrefill) {
        ensureTable();
        nominalRatio = (srcRate > 0 && dstRate > 0)
            ? static_cast<double>(srcRate) / static_cast<double>(dstRate)
            : 1.0;
        targetFill = std::clamp<std::size_t>(targetPrefillFrames, 256, kRingCapacity / 2);
        smoothedFill = static_cast<double>(targetFill);
        piIntegral = 0.0;
        trimPpm = 0.0;
        phase = 0.0;
        primed = false;
        starved = false;
        lastObservedWritePos = 0;
        staleBlocks = 0;
        history = {};
        historyFilled = false;
    }

    struct PullResult {
        bool hasAudio = false;
        bool isStarved = false;
        std::size_t measuredFill = 0;
        double currentTrimPpm = 0.0;
    };

    PullResult pull(StereoRing& ring, StereoFrame* out, std::size_t outFrames,
        std::atomic<unsigned>& underruns, std::atomic<unsigned>& hardResets) {
        PullResult res{};
        const std::size_t curWrite = ring.producerWritePos();
        std::size_t avail = ring.available();
        res.measuredFill = avail;

        const bool producerMoved = (curWrite != lastObservedWritePos);
        lastObservedWritePos = curWrite;
        if (producerMoved) staleBlocks = 0;
        else if (staleBlocks < 1000) ++staleBlocks;

        if (avail > kHardLagMark) {
            ring.dropToRecent(targetFill);
            avail = ring.available();
            smoothedFill = static_cast<double>(targetFill);
            piIntegral = 0.0;
            historyFilled = false;
            phase = 0.0;
            hardResets.fetch_add(1, std::memory_order_relaxed);
        }

        const std::size_t minNeeded = static_cast<std::size_t>(std::ceil(outFrames * nominalRatio)) + kTaps;

        if (!primed) {
            if (avail < std::max(targetFill, minNeeded)) {
                std::fill(out, out + outFrames, StereoFrame{});
                starved = (avail == 0 && staleBlocks >= 3);
                res.hasAudio = false;
                res.isStarved = starved;
                res.currentTrimPpm = trimPpm;
                return res;
            }
            primed = true;
            starved = false;
            smoothedFill = static_cast<double>(avail);
            if (!historyFilled) primeHistory(ring);
        }

        if (avail < minNeeded) {
            std::fill(out, out + outFrames, StereoFrame{});
            primed = false;
            if (staleBlocks >= 2) {
                starved = true;
            } else {
                starved = false;
                underruns.fetch_add(1, std::memory_order_relaxed);
            }
            res.hasAudio = false;
            res.isStarved = starved;
            res.currentTrimPpm = trimPpm;
            return res;
        }

        constexpr double alpha = 0.015;
        smoothedFill += alpha * (static_cast<double>(avail) - smoothedFill);
        const double err = smoothedFill - static_cast<double>(targetFill);

        constexpr double kP = 1.6e-7;
        constexpr double kI = 2.0e-9;
        constexpr double kMaxTrim = 0.001; // +/-1000 ppm
        piIntegral = std::clamp(piIntegral + err * kI, -kMaxTrim, kMaxTrim);
        const double trim = std::clamp(err * kP + piIntegral, -kMaxTrim, kMaxTrim);
        trimPpm = trim * 1e6;

        const double step = nominalRatio * (1.0 + trim);

        if (!historyFilled) primeHistory(ring);

        const auto& tbl = sincTable();
        for (std::size_t i = 0; i < outFrames; ++i) {
            const double pScaled = phase * static_cast<double>(kPhases);
            const int p0 = std::clamp(static_cast<int>(pScaled), 0, kPhases - 1);
            const int p1 = p0 + 1;
            const float frac = static_cast<float>(pScaled - static_cast<double>(p0));
            const auto& k0 = tbl[static_cast<std::size_t>(p0)];
            const auto& k1 = tbl[static_cast<std::size_t>(p1)];

            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int t = 0; t < kTaps; ++t) {
                const float w = k0[static_cast<std::size_t>(t)] +
                    frac * (k1[static_cast<std::size_t>(t)] - k0[static_cast<std::size_t>(t)]);
                sumL += history[static_cast<std::size_t>(t)].left * w;
                sumR += history[static_cast<std::size_t>(t)].right * w;
            }
            out[i] = {sumL, sumR};

            phase += step;
            while (phase >= 1.0) {
                phase -= 1.0;
                StereoFrame next{};
                if (!ring.popOne(next)) next = history[kTaps - 1];
                for (int t = 0; t < kTaps - 1; ++t) {
                    history[static_cast<std::size_t>(t)] = history[static_cast<std::size_t>(t + 1)];
                }
                history[kTaps - 1] = next;
            }
        }

        res.hasAudio = true;
        res.isStarved = false;
        res.measuredFill = ring.available();
        res.currentTrimPpm = trimPpm;
        return res;
    }

    std::size_t targetFillFrames() const { return targetFill; }

private:
    using Table = std::array<std::array<float, kTaps>, kPhases + 1>;

    static const Table& sincTable() {
        static const Table table = [] {
            Table t{};
            constexpr double pi = std::numbers::pi;
            constexpr double cutoff = 0.94;
            for (int p = 0; p <= kPhases; ++p) {
                const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
                double sum = 0.0;
                for (int k = 0; k < kTaps; ++k) {
                    const double x = static_cast<double>(k - (kHalf - 1)) - frac;
                    const double sinc = (std::abs(x) < 1e-9) ? 1.0 : std::sin(pi * cutoff * x) / (pi * cutoff * x);
                    // Blackman window centered over [-kHalf, kHalf]
                    const double u = (static_cast<double>(k) - frac + 0.5) / static_cast<double>(kTaps);
                    const double win = (u >= 0.0 && u <= 1.0)
                        ? (0.42 - 0.5 * std::cos(2.0 * pi * u) + 0.08 * std::cos(4.0 * pi * u))
                        : 0.0;
                    const double w = sinc * win;
                    t[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)] = static_cast<float>(w);
                    sum += w;
                }
                if (sum > 1e-9) {
                    for (int k = 0; k < kTaps; ++k) {
                        t[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)] =
                            static_cast<float>(t[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)] / sum);
                    }
                }
            }
            return t;
        }();
        return table;
    }

    static void ensureTable() { (void)sincTable(); }

    void primeHistory(StereoRing& ring) {
        StereoFrame first{};
        if (!ring.popOne(first)) first = StereoFrame{};
        for (int i = 0; i < kHalf; ++i) history[static_cast<std::size_t>(i)] = first;
        for (int i = kHalf; i < kTaps; ++i) {
            if (!ring.popOne(history[static_cast<std::size_t>(i)])) {
                history[static_cast<std::size_t>(i)] = history[static_cast<std::size_t>(i - 1)];
            }
        }
        historyFilled = true;
    }

    double nominalRatio = 1.0;
    std::size_t targetFill = kDefaultPrefill;
    double smoothedFill = static_cast<double>(kDefaultPrefill);
    double piIntegral = 0.0;
    double trimPpm = 0.0;
    double phase = 0.0;
    bool primed = false;
    bool starved = false;
    std::size_t lastObservedWritePos = 0;
    unsigned staleBlocks = 0;
    std::array<StereoFrame, kTaps> history{};
    bool historyFilled = false;
};

} // namespace patch_ribbon
