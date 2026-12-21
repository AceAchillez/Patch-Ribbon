#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace patchribbon {

// Lock-free, wait-free, allocation-free, real-time-safe multi-channel float loopback ring buffer.
//
// Indexed by host sample time (mod kCapacityFrames) with a monotonic seqlock generation counter
// (mGen) and validity window [mValidStart, mValidEnd) so reading unwritten, stale, discontinuous
// (including backward jumps), or concurrently overwritten regions always yields exact silence
// (0.0f) without ever spinning or locking on a real-time audio thread.
//
// Safe on weakly ordered architectures (ARM64) via explicit acquire/release fences paired with
// relaxed atomic sample slots (zero C++20 data races, zero locks, zero heap allocations).
class LoopbackRingBuffer {
public:
    static constexpr uint32_t kCapacityFrames = 32768;
    static constexpr uint32_t kMask = kCapacityFrames - 1;
    static constexpr uint32_t kMaxChannels = 8;
    static constexpr uint32_t kGainRampFrames = 64;

    static_assert((kCapacityFrames & (kCapacityFrames - 1)) == 0,
                  "kCapacityFrames must be a power of two");
    static_assert(std::atomic<float>::is_always_lock_free,
                  "std::atomic<float> must be lock-free");

    LoopbackRingBuffer() noexcept = default;

    // Reset validity window and smoother states (called on StartIO / StopIO / config change).
    void reset(float initialWriteGain = 1.0f, float initialReadGain = 1.0f) noexcept {
        const uint64_t gen = mGen.load(std::memory_order_relaxed);
        mGen.store(gen + 1, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_acq_rel);

        mValidEnd.store(0, std::memory_order_relaxed);
        mValidStart.store(0, std::memory_order_relaxed);
        mWrittenChannels.store(0, std::memory_order_relaxed);
        mWriteGain.store(std::clamp(initialWriteGain, 0.0f, 1.0f), std::memory_order_relaxed);
        mReadGain.store(std::clamp(initialReadGain, 0.0f, 1.0f), std::memory_order_relaxed);

        std::atomic_thread_fence(std::memory_order_release);
        mGen.store(gen + 2, std::memory_order_release);
    }

    // Write interleaved float frames at the specified Core Audio sampleTime.
    // Real-time safe: no heap allocation, no mutex locks, no system calls.
    void writeAt(double sampleTime,
                 const float* interleaved,
                 uint32_t frames,
                 uint32_t channels,
                 float targetGain = 1.0f,
                 bool muted = false) noexcept {
        if (frames == 0 || channels == 0 || interleaved == nullptr) {
            return;
        }

        const uint32_t clampedCh = std::min(channels, kMaxChannels);
        int64_t startSigned = static_cast<int64_t>(std::llround(sampleTime));

        if (startSigned < 0) {
            const int64_t endSigned = startSigned + static_cast<int64_t>(frames);
            if (endSigned <= 0) {
                return;
            }
            const uint32_t skip = static_cast<uint32_t>(-startSigned);
            interleaved += static_cast<size_t>(skip) * channels;
            frames -= skip;
            startSigned = 0;
        }

        uint64_t start = static_cast<uint64_t>(startSigned);
        if (frames > kCapacityFrames) {
            const uint32_t skip = frames - kCapacityFrames;
            interleaved += static_cast<size_t>(skip) * channels;
            start += skip;
            frames = kCapacityFrames;
        }

        const uint64_t end = start + frames;

        // Enter seqlock write section (odd generation) with full ARM64 barrier before touching
        // validity metadata or sample slots.
        const uint64_t gen = mGen.load(std::memory_order_relaxed);
        mGen.store(gen + 1, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_acq_rel);

        const uint64_t oldStart = mValidStart.load(std::memory_order_relaxed);
        const uint64_t oldEnd = mValidEnd.load(std::memory_order_relaxed);

        const bool isDiscontinuous =
            (oldEnd == 0) || (start < oldStart) || (start >= oldEnd + kCapacityFrames);

        uint64_t newStart = oldStart;
        uint64_t newEnd = end;
        if (isDiscontinuous) {
            // Shrink mValidEnd first so [mValidStart, mValidEnd) never transiently widens.
            mValidEnd.store(start, std::memory_order_relaxed);
            mValidStart.store(start, std::memory_order_relaxed);
            newStart = start;
            newEnd = end;
        } else {
            newEnd = std::max(oldEnd, end);
            const uint64_t minValidStart =
                (newEnd > kCapacityFrames) ? (newEnd - kCapacityFrames) : 0;
            newStart = std::max(oldStart, minValidStart);

            if (newStart > oldStart) {
                mValidStart.store(newStart, std::memory_order_relaxed);
            }

            // Zero-fill any small gap between oldEnd and start so readers see silence in gaps.
            if (start > oldEnd) {
                const uint64_t gapBegin = std::max(oldEnd, newStart);
                for (uint64_t t = gapBegin; t < start; ++t) {
                    zeroFrameSlot(t & kMask);
                }
            }
        }

        const float clampedTarget = muted ? 0.0f : std::clamp(targetGain, 0.0f, 1.0f);
        float currentGain = mWriteGain.load(std::memory_order_relaxed);

        if (muted) {
            for (uint32_t i = 0; i < frames; ++i) {
                zeroFrameSlot((start + i) & kMask);
            }
            mWriteGain.store(0.0f, std::memory_order_relaxed);
        } else if (currentGain == clampedTarget) {
            if (clampedTarget == 1.0f) {
                // Bit-exact unity copy.
                for (uint32_t i = 0; i < frames; ++i) {
                    std::atomic<float>* dst = &mSamples[((start + i) & kMask) * kMaxChannels];
                    const float* src = interleaved + static_cast<size_t>(i) * channels;
                    for (uint32_t ch = 0; ch < clampedCh; ++ch) {
                        dst[ch].store(src[ch], std::memory_order_relaxed);
                    }
                    for (uint32_t ch = clampedCh; ch < kMaxChannels; ++ch) {
                        dst[ch].store(0.0f, std::memory_order_relaxed);
                    }
                }
            } else if (clampedTarget == 0.0f) {
                for (uint32_t i = 0; i < frames; ++i) {
                    zeroFrameSlot((start + i) & kMask);
                }
            } else {
                for (uint32_t i = 0; i < frames; ++i) {
                    std::atomic<float>* dst = &mSamples[((start + i) & kMask) * kMaxChannels];
                    const float* src = interleaved + static_cast<size_t>(i) * channels;
                    for (uint32_t ch = 0; ch < clampedCh; ++ch) {
                        dst[ch].store(src[ch] * clampedTarget, std::memory_order_relaxed);
                    }
                    for (uint32_t ch = clampedCh; ch < kMaxChannels; ++ch) {
                        dst[ch].store(0.0f, std::memory_order_relaxed);
                    }
                }
            }
        } else {
            // Smooth linear gain ramp to prevent clicks on volume changes or unmute.
            const uint32_t rampLen = std::min(frames, kGainRampFrames);
            const float step = (clampedTarget - currentGain) / static_cast<float>(rampLen);
            for (uint32_t i = 0; i < frames; ++i) {
                float g = clampedTarget;
                if (i < rampLen) {
                    currentGain += step;
                    g = (i + 1 == rampLen) ? clampedTarget : currentGain;
                }
                std::atomic<float>* dst = &mSamples[((start + i) & kMask) * kMaxChannels];
                const float* src = interleaved + static_cast<size_t>(i) * channels;
                if (g == 1.0f) {
                    for (uint32_t ch = 0; ch < clampedCh; ++ch) {
                        dst[ch].store(src[ch], std::memory_order_relaxed);
                    }
                } else {
                    for (uint32_t ch = 0; ch < clampedCh; ++ch) {
                        dst[ch].store(src[ch] * g, std::memory_order_relaxed);
                    }
                }
                for (uint32_t ch = clampedCh; ch < kMaxChannels; ++ch) {
                    dst[ch].store(0.0f, std::memory_order_relaxed);
                }
            }
            mWriteGain.store(clampedTarget, std::memory_order_relaxed);
        }

        mWrittenChannels.store(clampedCh, std::memory_order_relaxed);
        mValidStart.store(newStart, std::memory_order_relaxed);
        mValidEnd.store(newEnd, std::memory_order_relaxed);

        // Publish completed write (even generation) with release fence ordering all prior stores.
        std::atomic_thread_fence(std::memory_order_release);
        mGen.store(gen + 2, std::memory_order_release);
    }

    // Read interleaved float frames at the specified Core Audio sampleTime.
    // Unwritten, stale, or concurrently modified regions output exact silence (0.0f).
    // Strictly wait-free and real-time safe: never spins, never locks, never allocates.
    void readAt(double sampleTime,
                float* interleaved,
                uint32_t frames,
                uint32_t channels,
                float targetGain = 1.0f,
                bool muted = false) noexcept {
        if (frames == 0 || channels == 0 || interleaved == nullptr) {
            return;
        }

        const size_t totalSamples = static_cast<size_t>(frames) * channels;
        if (muted) {
            std::memset(interleaved, 0, totalSamples * sizeof(float));
            mReadGain.store(0.0f, std::memory_order_relaxed);
            return;
        }

        const uint64_t g1 = mGen.load(std::memory_order_acquire);
        if ((g1 & 1ULL) != 0ULL) {
            // Writer is actively updating the ring; return clean silence without spinning.
            std::memset(interleaved, 0, totalSamples * sizeof(float));
            return;
        }
        std::atomic_thread_fence(std::memory_order_acquire);

        const uint64_t validStart = mValidStart.load(std::memory_order_relaxed);
        const uint64_t validEnd = mValidEnd.load(std::memory_order_relaxed);
        const uint32_t writtenCh = mWrittenChannels.load(std::memory_order_relaxed);

        const float clampedTarget = std::clamp(targetGain, 0.0f, 1.0f);
        float currentGain = mReadGain.load(std::memory_order_relaxed);

        if (validStart >= validEnd || writtenCh == 0) {
            std::memset(interleaved, 0, totalSamples * sizeof(float));
            mReadGain.store(clampedTarget, std::memory_order_relaxed);
            return;
        }

        const uint32_t copyCh = std::min(channels, std::min(writtenCh, kMaxChannels));
        const int64_t readStartSigned = static_cast<int64_t>(std::llround(sampleTime));

        const bool ramping = (currentGain != clampedTarget);
        const uint32_t rampLen = ramping ? std::min(frames, kGainRampFrames) : 0;
        const float step = ramping ? ((clampedTarget - currentGain) / static_cast<float>(rampLen)) : 0.0f;

        for (uint32_t i = 0; i < frames; ++i) {
            float g = clampedTarget;
            if (ramping && i < rampLen) {
                currentGain += step;
                g = (i + 1 == rampLen) ? clampedTarget : currentGain;
            }

            float* dst = interleaved + static_cast<size_t>(i) * channels;
            const int64_t tSigned = readStartSigned + static_cast<int64_t>(i);
            if (tSigned < 0) {
                std::memset(dst, 0, sizeof(float) * channels);
                continue;
            }

            const uint64_t t = static_cast<uint64_t>(tSigned);
            if (t < validStart || t >= validEnd) {
                std::memset(dst, 0, sizeof(float) * channels);
                continue;
            }

            const std::atomic<float>* src = &mSamples[(t & kMask) * kMaxChannels];
            if (g == 1.0f) {
                for (uint32_t ch = 0; ch < copyCh; ++ch) {
                    dst[ch] = src[ch].load(std::memory_order_relaxed);
                }
            } else if (g == 0.0f) {
                for (uint32_t ch = 0; ch < copyCh; ++ch) {
                    dst[ch] = 0.0f;
                }
            } else {
                for (uint32_t ch = 0; ch < copyCh; ++ch) {
                    dst[ch] = src[ch].load(std::memory_order_relaxed) * g;
                }
            }
            for (uint32_t ch = copyCh; ch < channels; ++ch) {
                dst[ch] = 0.0f;
            }
        }

        // Order all sample reads strictly before re-checking mGen on ARM64.
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t g2 = mGen.load(std::memory_order_acquire);
        if (g2 != g1) {
            // Concurrent writer update (wrap-around, backward jump, or reset) occurred during read;
            // output clean silence rather than torn or stale audio.
            std::memset(interleaved, 0, totalSamples * sizeof(float));
            return;
        }

        if (ramping) {
            mReadGain.store(clampedTarget, std::memory_order_relaxed);
        }
    }

    uint64_t validStart() const noexcept { return mValidStart.load(std::memory_order_acquire); }
    uint64_t validEnd() const noexcept { return mValidEnd.load(std::memory_order_acquire); }
    uint64_t generation() const noexcept { return mGen.load(std::memory_order_acquire); }

private:
    void zeroFrameSlot(uint64_t slot) noexcept {
        std::atomic<float>* dst = &mSamples[slot * kMaxChannels];
        for (uint32_t ch = 0; ch < kMaxChannels; ++ch) {
            dst[ch].store(0.0f, std::memory_order_relaxed);
        }
    }

    alignas(64) std::array<std::atomic<float>, static_cast<size_t>(kCapacityFrames) * kMaxChannels> mSamples{};
    alignas(64) std::atomic<uint64_t> mGen{0};
    alignas(64) std::atomic<uint64_t> mValidStart{0};
    alignas(64) std::atomic<uint64_t> mValidEnd{0};
    std::atomic<uint32_t> mWrittenChannels{0};
    std::atomic<float> mWriteGain{1.0f};
    std::atomic<float> mReadGain{1.0f};
};

} // namespace patchribbon
