// Patch Ribbon Windows 11 Virtual Audio Cable — Lock-Free Loopback Ring Buffer
// Dual-compilable under WDK kernel mode (_KERNEL_MODE) and standard C++20 user mode.
// Zero heap allocations, zero locks in audio path, safe at DISPATCH_LEVEL / DPC.
// Supports 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz across Float32, Int16, Int24 packed,
// Int24-in-32 container (high-24-bit aligned), and Int32 PCM.

#pragma once

#ifdef _KERNEL_MODE
#include <ntddk.h>
#include <intrin.h>
#else
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#endif

namespace patch_ribbon {
namespace cable {

#ifdef _KERNEL_MODE
using u8    = UINT8;
using i16   = INT16;
using i32   = INT32;
using u32   = UINT32;
using i64   = INT64;
using u64   = UINT64;
using usize = SIZE_T;
#else
using u8    = std::uint8_t;
using i16   = std::int16_t;
using i32   = std::int32_t;
using u32   = std::uint32_t;
using i64   = std::int64_t;
using u64   = std::uint64_t;
using usize = std::size_t;
#endif

enum class CableId : u32 {
    CableA = 0,
    CableB = 1,
    Count  = 2,
};

enum class SampleFormat : u32 {
    Float32   = 0, // 32-bit IEEE 754 float, interleaved
    Pcm16     = 1, // 16-bit signed little-endian PCM, interleaved
    Pcm24     = 2, // 24-bit signed little-endian packed PCM (3 bytes/sample), interleaved
    Pcm24In32 = 3, // 24-bit signed PCM in 32-bit container (high 24 bits valid, low 8 bits zero)
    Pcm32     = 4, // 32-bit signed little-endian PCM, interleaved
};

inline constexpr u32 bytesPerSample(SampleFormat fmt) noexcept {
    switch (fmt) {
    case SampleFormat::Float32:   return 4;
    case SampleFormat::Pcm16:     return 2;
    case SampleFormat::Pcm24:     return 3;
    case SampleFormat::Pcm24In32: return 4;
    case SampleFormat::Pcm32:     return 4;
    default:                      return 4;
    }
}

inline constexpr bool isSupportedSampleRate(u32 sampleRate) noexcept {
    return sampleRate == 44100 ||
           sampleRate == 48000 ||
           sampleRate == 88200 ||
           sampleRate == 96000 ||
           sampleRate == 176400 ||
           sampleRate == 192000;
}

namespace detail {

inline void copyMemory(void* dst, const void* src, usize bytes) noexcept {
    if (bytes == 0) return;
#ifdef _KERNEL_MODE
    RtlCopyMemory(dst, src, bytes);
#else
    std::memcpy(dst, src, bytes);
#endif
}

inline void zeroMemory(void* dst, usize bytes) noexcept {
    if (bytes == 0) return;
#ifdef _KERNEL_MODE
    RtlZeroMemory(dst, bytes);
#else
    std::memset(dst, 0, bytes);
#endif
}

#ifdef _KERNEL_MODE

class alignas(8) AtomicU64 {
public:
    AtomicU64() noexcept : value_(0) {}
    explicit AtomicU64(u64 initial) noexcept : value_(static_cast<LONG64>(initial)) {}

    u64 loadRelaxed() const noexcept {
        return static_cast<u64>(ReadNoFence64(const_cast<volatile LONG64*>(&value_)));
    }

    u64 loadAcquire() const noexcept {
        return static_cast<u64>(ReadAcquire64(const_cast<volatile LONG64*>(&value_)));
    }

    void storeRelaxed(u64 v) noexcept {
        WriteNoFence64(&value_, static_cast<LONG64>(v));
    }

    void storeRelease(u64 v) noexcept {
        WriteRelease64(&value_, static_cast<LONG64>(v));
    }

    bool compareExchangeStrong(u64& expected, u64 desired) noexcept {
        const LONG64 exp = static_cast<LONG64>(expected);
        const LONG64 prev = InterlockedCompareExchange64(&value_, static_cast<LONG64>(desired), exp);
        if (prev == exp) {
            return true;
        }
        expected = static_cast<u64>(prev);
        return false;
    }

    u64 fetchAddRelaxed(u64 delta) noexcept {
        const LONG64 post = InterlockedAdd64(&value_, static_cast<LONG64>(delta));
        return static_cast<u64>(post) - delta;
    }

private:
    volatile LONG64 value_;
};

class alignas(4) AtomicU32 {
public:
    AtomicU32() noexcept : value_(0) {}
    explicit AtomicU32(u32 initial) noexcept : value_(static_cast<LONG>(initial)) {}

    u32 loadRelaxed() const noexcept {
        return static_cast<u32>(ReadNoFence(const_cast<volatile LONG*>(&value_)));
    }

    u32 loadAcquire() const noexcept {
        return static_cast<u32>(ReadAcquire(const_cast<volatile LONG*>(&value_)));
    }

    void storeRelaxed(u32 v) noexcept {
        WriteNoFence(&value_, static_cast<LONG>(v));
    }

    void storeRelease(u32 v) noexcept {
        WriteRelease(&value_, static_cast<LONG>(v));
    }

    u32 fetchAddRelaxed(u32 delta) noexcept {
        const LONG post = InterlockedAdd(&value_, static_cast<LONG>(delta));
        return static_cast<u32>(post) - delta;
    }

    u32 fetchAddAcqRel(u32 delta) noexcept {
        const LONG post = InterlockedAdd(&value_, static_cast<LONG>(delta));
        return static_cast<u32>(post) - delta;
    }

private:
    volatile LONG value_;
};

inline void fullMemoryBarrier() noexcept {
    KeMemoryBarrier();
}

#else

class AtomicU64 {
public:
    AtomicU64() noexcept : value_(0) {}
    explicit AtomicU64(u64 initial) noexcept : value_(initial) {}

    u64 loadRelaxed() const noexcept {
        return value_.load(std::memory_order_relaxed);
    }

    u64 loadAcquire() const noexcept {
        return value_.load(std::memory_order_acquire);
    }

    void storeRelaxed(u64 v) noexcept {
        value_.store(v, std::memory_order_relaxed);
    }

    void storeRelease(u64 v) noexcept {
        value_.store(v, std::memory_order_release);
    }

    bool compareExchangeStrong(u64& expected, u64 desired) noexcept {
        return value_.compare_exchange_strong(
            expected, desired, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    u64 fetchAddRelaxed(u64 delta) noexcept {
        return value_.fetch_add(delta, std::memory_order_relaxed);
    }

private:
    std::atomic<u64> value_;
};

class AtomicU32 {
public:
    AtomicU32() noexcept : value_(0) {}
    explicit AtomicU32(u32 initial) noexcept : value_(initial) {}

    u32 loadRelaxed() const noexcept {
        return value_.load(std::memory_order_relaxed);
    }

    u32 loadAcquire() const noexcept {
        return value_.load(std::memory_order_acquire);
    }

    void storeRelaxed(u32 v) noexcept {
        value_.store(v, std::memory_order_relaxed);
    }

    void storeRelease(u32 v) noexcept {
        value_.store(v, std::memory_order_release);
    }

    u32 fetchAddRelaxed(u32 delta) noexcept {
        return value_.fetch_add(delta, std::memory_order_relaxed);
    }

    u32 fetchAddAcqRel(u32 delta) noexcept {
        return value_.fetch_add(delta, std::memory_order_acq_rel);
    }

private:
    std::atomic<u32> value_;
};

inline void fullMemoryBarrier() noexcept {
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

#endif

// Kernel-safe IEEE-754 finiteness test (no <cmath> dependency).
inline bool isFiniteFloat(float v) noexcept {
    u32 bits = 0;
    copyMemory(&bits, &v, sizeof(u32));
    return (bits & 0x7F800000U) != 0x7F800000U;
}

// Sanitizes NaN / +/-Inf to exact +0.0f while preserving all finite values bit-for-bit.
inline float sanitizeFloat(float v) noexcept {
    return isFiniteFloat(v) ? v : 0.0f;
}

// Sanitizes NaN / +/-Inf to 0.0f and clamps finite values to [-1.0f, +1.0f] for integer PCM.
inline float sanitizeAndClampUnit(float v) noexcept {
    if (!isFiniteFloat(v)) return 0.0f;
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

// Note: On Windows x64 (_M_AMD64), the kernel preserves volatile XMM registers across
// DPC/interrupt frames, so SSE/XMM scalar float conversions are safe at DISPATCH_LEVEL.
inline float decodeSample(const u8* ptr, SampleFormat fmt) noexcept {
    switch (fmt) {
    case SampleFormat::Float32: {
        float f = 0.0f;
        copyMemory(&f, ptr, sizeof(float));
        return sanitizeFloat(f);
    }
    case SampleFormat::Pcm16: {
        i16 s = 0;
        copyMemory(&s, ptr, sizeof(i16));
        return static_cast<float>(s) / 32768.0f;
    }
    case SampleFormat::Pcm24: {
        i32 raw = static_cast<i32>(ptr[0]) |
                  (static_cast<i32>(ptr[1]) << 8) |
                  (static_cast<i32>(ptr[2]) << 16);
        if ((raw & 0x00800000) != 0) {
            raw |= static_cast<i32>(0xFF000000U);
        }
        return static_cast<float>(raw) / 8388608.0f;
    }
    case SampleFormat::Pcm24In32: {
        // High 24 bits valid, low 8 bits zero padding (Windows WASAPI/WaveRT convention).
        u32 raw = 0;
        copyMemory(&raw, ptr, sizeof(u32));
        const i32 aligned = static_cast<i32>(raw & 0xFFFFFF00U);
        return static_cast<float>(static_cast<double>(aligned) / 2147483648.0);
    }
    case SampleFormat::Pcm32: {
        i32 s = 0;
        copyMemory(&s, ptr, sizeof(i32));
        return static_cast<float>(static_cast<double>(s) / 2147483648.0);
    }
    default:
        return 0.0f;
    }
}

inline void encodeSample(u8* ptr, float sample, SampleFormat fmt) noexcept {
    switch (fmt) {
    case SampleFormat::Float32: {
        const float safe = sanitizeFloat(sample);
        copyMemory(ptr, &safe, sizeof(float));
        break;
    }
    case SampleFormat::Pcm16: {
        const float c = sanitizeAndClampUnit(sample);
        const double scaled = static_cast<double>(c) * 32768.0;
        const double rounded = (scaled >= 0.0) ? (scaled + 0.5) : (scaled - 0.5);
        i32 v = static_cast<i32>(rounded);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        const i16 s = static_cast<i16>(v);
        copyMemory(ptr, &s, sizeof(i16));
        break;
    }
    case SampleFormat::Pcm24: {
        const float c = sanitizeAndClampUnit(sample);
        const double scaled = static_cast<double>(c) * 8388608.0;
        const double rounded = (scaled >= 0.0) ? (scaled + 0.5) : (scaled - 0.5);
        i32 v = static_cast<i32>(rounded);
        if (v > 8388607) v = 8388607;
        if (v < -8388608) v = -8388608;
        const u32 u = static_cast<u32>(v);
        ptr[0] = static_cast<u8>(u & 0xFFU);
        ptr[1] = static_cast<u8>((u >> 8) & 0xFFU);
        ptr[2] = static_cast<u8>((u >> 16) & 0xFFU);
        break;
    }
    case SampleFormat::Pcm24In32: {
        const float c = sanitizeAndClampUnit(sample);
        const double scaled = static_cast<double>(c) * 8388608.0;
        const double rounded = (scaled >= 0.0) ? (scaled + 0.5) : (scaled - 0.5);
        i32 v = static_cast<i32>(rounded);
        if (v > 8388607) v = 8388607;
        if (v < -8388608) v = -8388608;
        const u32 packed = static_cast<u32>(v) << 8;
        copyMemory(ptr, &packed, sizeof(u32));
        break;
    }
    case SampleFormat::Pcm32: {
        const float c = sanitizeAndClampUnit(sample);
        const double scaled = static_cast<double>(c) * 2147483648.0;
        const double rounded = (scaled >= 0.0) ? (scaled + 0.5) : (scaled - 0.5);
        i64 v = static_cast<i64>(rounded);
        if (v > 2147483647LL) v = 2147483647LL;
        if (v < -2147483648LL) v = -2147483648LL;
        const i32 s = static_cast<i32>(v);
        copyMemory(ptr, &s, sizeof(i32));
        break;
    }
    default:
        zeroMemory(ptr, 4);
        break;
    }
}

} // namespace detail

// Lock-free, allocation-free, frame-aligned canonical Float32 loopback ring buffer.
//
// Default capacity: 32768 frames (with 2048 guard frames -> 30720 usable frames),
// providing ~160 ms headroom at 192 kHz and ~640 ms at 48 kHz across up to 8 channels.
//
// Concurrency contract:
// - Single Render producer (writeFloat / writeBytes) and single Capture consumer
//   (readFloat / readBytes), both safe at DISPATCH_LEVEL / DPC.
// - Frame-indexed monotonic 64-bit cursors prevent channel-alignment corruption across
//   wraparounds and overruns.
// - On overrun, the producer atomically advances readHead_ (drop-oldest) while preserving
//   a GuardFrames slack below physical CapacityFrames so a concurrent reader detects
//   slot overlap via CAS + writeHead_ re-check and cleanly resyncs without locks.
// - On underrun / idle writer, readFloat / readBytes always populate the full destination
//   buffer with exact silence (+0.0f / zero bytes) for any unfulfilled tail frames.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // Intentional cache-line alignment padding (alignas(64))
#endif

template <u32 CapacityFrames = 32768, u32 MaxChannels = 8, u32 GuardFrames = 2048>
class LoopbackRing {
    static_assert((CapacityFrames & (CapacityFrames - 1)) == 0,
                  "CapacityFrames must be a power of two");
    static_assert(CapacityFrames >= 256, "CapacityFrames must be at least 256");
    static_assert(MaxChannels >= 2 && MaxChannels <= 16, "MaxChannels must be in [2, 16]");
    static_assert(GuardFrames > 0 && GuardFrames < CapacityFrames / 2,
                  "GuardFrames must leave positive usable capacity");

public:
    static constexpr u32 kCapacityFrames       = CapacityFrames;
    static constexpr u32 kGuardFrames          = GuardFrames;
    static constexpr u32 kUsableCapacityFrames = CapacityFrames - GuardFrames;
    static constexpr u32 kMaxChannels          = MaxChannels;
    static constexpr u32 kIndexMask            = CapacityFrames - 1;

    LoopbackRing() noexcept
        : writeHead_(0),
          readHead_(0),
          sampleRate_(48000),
          channels_(2),
          resetGeneration_(0),
          overrunCount_(0),
          underrunCount_(0),
          droppedFrames_(0) {
        detail::zeroMemory(samples_, sizeof(samples_));
    }

    LoopbackRing(const LoopbackRing&) = delete;
    LoopbackRing& operator=(const LoopbackRing&) = delete;

    // Resets stream state, zeroes sample memory, and configures sample rate & channel count.
    // Concurrency-safe against concurrent DISPATCH_LEVEL readers via a wait-free seqlock
    // (odd resetGeneration_ during reset) AND monotonic cursor epoch advancement (+kCapacityFrames)
    // so an interrupted reader can never suffer an ABA CAS collision or read torn zeroed samples.
    void reset(u32 newSampleRate = 48000, u32 newChannels = 2) noexcept {
        if (newSampleRate == 0) newSampleRate = 48000;
        if (newChannels == 0) newChannels = 1;
        if (newChannels > kMaxChannels) newChannels = kMaxChannels;

        // Transition resetGeneration_ from even -> odd with full barrier before mutating state.
        resetGeneration_.fetchAddAcqRel(1);
        detail::fullMemoryBarrier();

        sampleRate_.storeRelease(newSampleRate);
        channels_.storeRelease(newChannels);

        // Advance both heads monotonically by at least kCapacityFrames instead of resetting to 0
        // to eliminate ABA hazards on concurrent readHead_ CAS commits.
        const u64 prevW = writeHead_.loadAcquire();
        const u64 prevR = readHead_.loadAcquire();
        const u64 highWater = (prevW > prevR) ? prevW : prevR;
        const u64 newBase = highWater + static_cast<u64>(kCapacityFrames);

        readHead_.storeRelease(newBase);
        writeHead_.storeRelease(newBase);
        detail::zeroMemory(samples_, sizeof(samples_));
        overrunCount_.storeRelaxed(0);
        underrunCount_.storeRelaxed(0);
        droppedFrames_.storeRelaxed(0);

        // Full barrier before publishing even resetGeneration_ so readers see cleared state.
        detail::fullMemoryBarrier();
        resetGeneration_.fetchAddAcqRel(1);
    }

    u32 sampleRate() const noexcept { return sampleRate_.loadAcquire(); }
    u32 channels() const noexcept { return channels_.loadAcquire(); }
    u64 overrunCount() const noexcept { return overrunCount_.loadRelaxed(); }
    u64 underrunCount() const noexcept { return underrunCount_.loadRelaxed(); }
    u64 droppedFrames() const noexcept { return droppedFrames_.loadRelaxed(); }
    u32 resetGeneration() const noexcept { return resetGeneration_.loadAcquire(); }

    u32 availableFrames() const noexcept {
        const u32 genBefore = resetGeneration_.loadAcquire();
        if ((genBefore & 1U) != 0U) {
            return 0;
        }
        const u64 w = writeHead_.loadAcquire();
        const u64 r = readHead_.loadAcquire();
        if (resetGeneration_.loadAcquire() != genBefore) {
            return 0;
        }
        if (w <= r) return 0;
        const u64 diff = w - r;
        return (diff > kUsableCapacityFrames)
            ? kUsableCapacityFrames
            : static_cast<u32>(diff);
    }

    // Write interleaved Float32 frames into the loopback ring (exact bit-for-bit copy for finite floats;
    // NaN/Inf sanitized to +0.0f).
    u32 writeFloat(const float* interleavedSamples, u32 frameCount, u32 inputChannels) noexcept {
        return writeBytes(interleavedSamples, frameCount, SampleFormat::Float32, inputChannels);
    }

    // Read interleaved Float32 frames from the loopback ring.
    // Any unfulfilled frames (idle writer or partial underrun) are filled with exact +0.0f.
    u32 readFloat(float* interleavedSamples, u32 frameCount, u32 outputChannels) noexcept {
        return readBytes(interleavedSamples, frameCount, SampleFormat::Float32, outputChannels);
    }

    // Write format-aware interleaved audio bytes into the canonical Float32 ring.
    // Supports Float32, Pcm16, Pcm24, Pcm24In32, and Pcm32.
    u32 writeBytes(const void* data,
                   u32 frameCount,
                   SampleFormat format,
                   u32 inputChannels) noexcept {
        if (data == nullptr || frameCount == 0 || inputChannels == 0) {
            return 0;
        }

        // Do not race an active reset() (e.g., power-state flush).
        const u32 genBefore = resetGeneration_.loadAcquire();
        if ((genBefore & 1U) != 0U) {
            return 0;
        }

        const u32 ringChannels = clampChannels(channels_.loadAcquire());
        const u32 sampleBytes = bytesPerSample(format);
        const usize inputFrameBytes = static_cast<usize>(sampleBytes) * static_cast<usize>(inputChannels);
        const u8* srcBytes = static_cast<const u8*>(data);

        // If a single write exceeds usable capacity, drop oldest input frames up front.
        if (frameCount > kUsableCapacityFrames) {
            const u32 skip = frameCount - kUsableCapacityFrames;
            srcBytes += static_cast<usize>(skip) * inputFrameBytes;
            frameCount = kUsableCapacityFrames;
            overrunCount_.fetchAddRelaxed(1);
            droppedFrames_.fetchAddRelaxed(skip);
        }

        const u64 w = writeHead_.loadRelaxed();
        const u64 nextW = w + static_cast<u64>(frameCount);

        // Overrun drop-oldest: ensure (nextW - readHead_) <= kUsableCapacityFrames BEFORE writing.
        if (nextW > static_cast<u64>(kUsableCapacityFrames)) {
            const u64 minRead = nextW - static_cast<u64>(kUsableCapacityFrames);
            const u64 r = readHead_.loadAcquire();
            if (r < minRead) {
                const u64 dropped = minRead - r;
                advanceReadHeadAtLeast(minRead);
                overrunCount_.fetchAddRelaxed(1);
                droppedFrames_.fetchAddRelaxed(dropped);
            }
        }

        const u32 copyChannels = (inputChannels < ringChannels) ? inputChannels : ringChannels;

        for (u32 i = 0; i < frameCount; ++i) {
            const u32 slot = static_cast<u32>((w + static_cast<u64>(i)) & kIndexMask);
            float* dstFrame = &samples_[static_cast<usize>(slot) * kMaxChannels];
            const u8* frameSrc = srcBytes + static_cast<usize>(i) * inputFrameBytes;

            for (u32 ch = 0; ch < copyChannels; ++ch) {
                dstFrame[ch] = detail::decodeSample(frameSrc + static_cast<usize>(ch) * sampleBytes, format);
            }
            for (u32 ch = copyChannels; ch < kMaxChannels; ++ch) {
                dstFrame[ch] = 0.0f;
            }
        }

        // Release fence guarantees all sample writes are globally visible before writeHead_ advances.
        writeHead_.storeRelease(nextW);
        return frameCount;
    }

    // Read format-aware interleaved audio bytes from the canonical Float32 ring.
    // Fills any underrun/idle tail with exact zero bytes (exact +0.0f for Float32, 0 for PCM).
    // Returns the number of live audio frames read from the ring.
    u32 readBytes(void* data,
                  u32 frameCount,
                  SampleFormat format,
                  u32 outputChannels) noexcept {
        if (data == nullptr || frameCount == 0 || outputChannels == 0) {
            return 0;
        }

        const u32 sampleBytes = bytesPerSample(format);
        const usize outputFrameBytes = static_cast<usize>(sampleBytes) * static_cast<usize>(outputChannels);
        const usize totalOutputBytes = static_cast<usize>(frameCount) * outputFrameBytes;
        u8* dstBytes = static_cast<u8*>(data);

        // Wait-free seqlock gate: if a reset() is in progress (odd generation), output exact
        // silence immediately without spinning (strictly safe at DISPATCH_LEVEL).
        const u32 genBefore = resetGeneration_.loadAcquire();
        if ((genBefore & 1U) != 0U) {
            detail::zeroMemory(dstBytes, totalOutputBytes);
            underrunCount_.fetchAddRelaxed(1);
            return 0;
        }

        u32 totalRead = 0;
        u32 remaining = frameCount;
        bool resetObserved = false;

        // Read in sub-chunks bounded by kGuardFrames so a concurrent overrun never races our slice.
        while (remaining > 0) {
            const u32 chunkReq = (remaining < kGuardFrames) ? remaining : kGuardFrames;
            u32 chunkRead = 0;
            bool gotChunk = false;

            // Bounded lock-free retry loop (max 4 attempts) — strictly wait-free at DISPATCH_LEVEL.
            for (u32 attempt = 0; attempt < 4; ++attempt) {
                const u64 wBefore = writeHead_.loadAcquire();
                const u64 r = readHead_.loadAcquire();

                if (resetGeneration_.loadAcquire() != genBefore) {
                    resetObserved = true;
                    break;
                }

                if (wBefore <= r) {
                    chunkRead = 0;
                    gotChunk = true;
                    break;
                }

                // Clamp r if a concurrent overrun is in progress.
                if (wBefore - r > static_cast<u64>(kUsableCapacityFrames)) {
                    const u64 minR = wBefore - static_cast<u64>(kUsableCapacityFrames);
                    advanceReadHeadAtLeast(minR);
                    continue;
                }

                const u64 avail = wBefore - r;
                const u32 toRead = (avail < static_cast<u64>(chunkReq))
                    ? static_cast<u32>(avail)
                    : chunkReq;

                copyFramesOut(dstBytes + static_cast<usize>(totalRead) * outputFrameBytes,
                              r,
                              toRead,
                              format,
                              outputChannels);

                // Acquire/full fence + seqlock check BEFORE committing readHead_:
                // if reset() began or completed during copyFramesOut, discard any torn copy.
                detail::fullMemoryBarrier();
                if (resetGeneration_.loadAcquire() != genBefore) {
                    resetObserved = true;
                    break;
                }

                // Commit consumer cursor via CAS (immune to ABA because reset() advances heads
                // monotonically by >= kCapacityFrames) and verify writer did not wrap onto [r, r + toRead).
                u64 expectedR = r;
                const bool committed = readHead_.compareExchangeStrong(expectedR, r + static_cast<u64>(toRead));
                const u64 wAfter = writeHead_.loadAcquire();

                if (resetGeneration_.loadAcquire() != genBefore) {
                    resetObserved = true;
                    break;
                }

                if (committed && (wAfter - r) <= static_cast<u64>(kCapacityFrames)) {
                    chunkRead = toRead;
                    gotChunk = true;
                    break;
                }
            }

            if (resetObserved) {
                // Wipe entire output buffer to exact silence so no torn sample ever leaks out.
                detail::zeroMemory(dstBytes, totalOutputBytes);
                underrunCount_.fetchAddRelaxed(1);
                return 0;
            }

            if (!gotChunk) {
                break;
            }

            totalRead += chunkRead;
            remaining -= chunkRead;

            if (chunkRead < chunkReq) {
                break;
            }
        }

        if (totalRead < frameCount) {
            const u32 silenceFrames = frameCount - totalRead;
            detail::zeroMemory(
                dstBytes + static_cast<usize>(totalRead) * outputFrameBytes,
                static_cast<usize>(silenceFrames) * outputFrameBytes);
            underrunCount_.fetchAddRelaxed(1);
        }

        return totalRead;
    }

private:
    static u32 clampChannels(u32 ch) noexcept {
        if (ch == 0) return 1;
        if (ch > kMaxChannels) return kMaxChannels;
        return ch;
    }

    void advanceReadHeadAtLeast(u64 minRead) noexcept {
        u64 current = readHead_.loadAcquire();
        while (current < minRead) {
            if (readHead_.compareExchangeStrong(current, minRead)) {
                break;
            }
        }
    }

    void copyFramesOut(u8* dstBytes,
                       u64 startFrame,
                       u32 count,
                       SampleFormat format,
                       u32 outputChannels) const noexcept {
        const u32 ringChannels = clampChannels(channels_.loadAcquire());
        const u32 copyChannels = (outputChannels < ringChannels) ? outputChannels : ringChannels;
        const u32 sampleBytes = bytesPerSample(format);
        const usize outputFrameBytes = static_cast<usize>(sampleBytes) * static_cast<usize>(outputChannels);

        const bool fastFloatAllChannels =
            (format == SampleFormat::Float32) &&
            (outputChannels == kMaxChannels) &&
            (ringChannels == kMaxChannels);

        if (fastFloatAllChannels) {
            const u32 startSlot = static_cast<u32>(startFrame & kIndexMask);
            const u32 firstPart = kCapacityFrames - startSlot;
            const u32 count1 = (count < firstPart) ? count : firstPart;
            const u32 count2 = count - count1;

            detail::copyMemory(
                dstBytes,
                &samples_[static_cast<usize>(startSlot) * kMaxChannels],
                static_cast<usize>(count1) * kMaxChannels * sizeof(float));

            if (count2 > 0) {
                detail::copyMemory(
                    dstBytes + static_cast<usize>(count1) * kMaxChannels * sizeof(float),
                    &samples_[0],
                    static_cast<usize>(count2) * kMaxChannels * sizeof(float));
            }
            return;
        }

        for (u32 i = 0; i < count; ++i) {
            const u32 slot = static_cast<u32>((startFrame + static_cast<u64>(i)) & kIndexMask);
            const float* srcFrame = &samples_[static_cast<usize>(slot) * kMaxChannels];
            u8* frameDst = dstBytes + static_cast<usize>(i) * outputFrameBytes;

            if (format == SampleFormat::Float32) {
                detail::copyMemory(frameDst, srcFrame, static_cast<usize>(copyChannels) * sizeof(float));
                if (outputChannels > copyChannels) {
                    detail::zeroMemory(
                        frameDst + static_cast<usize>(copyChannels) * sizeof(float),
                        static_cast<usize>(outputChannels - copyChannels) * sizeof(float));
                }
            } else {
                for (u32 ch = 0; ch < copyChannels; ++ch) {
                    detail::encodeSample(frameDst + static_cast<usize>(ch) * sampleBytes, srcFrame[ch], format);
                }
                if (outputChannels > copyChannels) {
                    detail::zeroMemory(
                        frameDst + static_cast<usize>(copyChannels) * sampleBytes,
                        static_cast<usize>(outputChannels - copyChannels) * sampleBytes);
                }
            }
        }
    }

    // Separate cache lines prevent false sharing between Render producer and Capture consumer.
    alignas(64) detail::AtomicU64 writeHead_;
    alignas(64) detail::AtomicU64 readHead_;
    alignas(64) detail::AtomicU32 sampleRate_;
    detail::AtomicU32 channels_;
    detail::AtomicU32 resetGeneration_;
    detail::AtomicU64 overrunCount_;
    detail::AtomicU64 underrunCount_;
    detail::AtomicU64 droppedFrames_;

    alignas(64) float samples_[static_cast<usize>(CapacityFrames) * static_cast<usize>(MaxChannels)];
};

// Default virtual cable ring: 32768 frames (~160 ms usable @ 192 kHz, ~640 ms @ 48 kHz), up to 8 ch.
using DefaultLoopbackRing = LoopbackRing<32768, 8, 2048>;

// Pair of fully isolated virtual audio cables (Cable A & Cable B) with cache-line separation.
struct VirtualCableBank {
    alignas(64) DefaultLoopbackRing cables[static_cast<u32>(CableId::Count)];

    DefaultLoopbackRing& cable(CableId id) noexcept {
        const u32 idx = static_cast<u32>(id);
        return cables[(idx < static_cast<u32>(CableId::Count)) ? idx : 0];
    }

    const DefaultLoopbackRing& cable(CableId id) const noexcept {
        const u32 idx = static_cast<u32>(id);
        return cables[(idx < static_cast<u32>(CableId::Count)) ? idx : 0];
    }
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

} // namespace cable
} // namespace patch_ribbon
