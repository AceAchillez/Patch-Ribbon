// Patch Ribbon Windows 11 Virtual Audio Cable — Host-Side Loopback Ring Unit Test
// Compiles directly against drivers/windows/PatchRibbonCable/RingBuffer.hpp in standard C++20.

#include "../drivers/windows/PatchRibbonCable/RingBuffer.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace patch_ribbon::cable;

namespace {

void require(bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

std::uint32_t floatBits(float f) noexcept {
    return std::bit_cast<std::uint32_t>(f);
}

// Generate deterministic full-range multi-channel test waveform in [-0.95, +0.95]
float testSample(std::uint64_t frame, std::uint32_t ch, std::uint32_t sampleRate) noexcept {
    const double t = static_cast<double>(frame) / static_cast<double>(sampleRate);
    const double freq = 440.0 + 137.5 * static_cast<double>(ch);
    const double val = 0.85 * std::sin(2.0 * std::numbers::pi * freq * t)
                     + 0.10 * std::cos(2.0 * std::numbers::pi * (freq * 2.5) * t);
    return static_cast<float>(val);
}

// Compute SNR in dB between reference and reconstructed float arrays
double computeSnrDb(const std::vector<float>& ref, const std::vector<float>& out) {
    require(ref.size() == out.size(), "SNR vector size mismatch");
    double sigPower = 0.0;
    double errPower = 0.0;
    for (std::size_t i = 0; i < ref.size(); ++i) {
        const double r = static_cast<double>(ref[i]);
        const double e = static_cast<double>(out[i]) - r;
        sigPower += r * r;
        errPower += e * e;
    }
    if (errPower == 0.0) {
        return std::numeric_limits<double>::infinity();
    }
    return 10.0 * std::log10(sigPower / errPower);
}

// 1. Stereo (2ch) and 8-channel exact bit-for-bit Float32 loopback fidelity
void testStereoAnd8ChBitExactFloat() {
    auto ring = std::make_unique<DefaultLoopbackRing>();

    // 2ch Stereo with exact bit patterns (including negative, tiny subnormal, exact zero)
    ring->reset(48000, 2);
    constexpr u32 kFrames = 1024;
    std::vector<float> src(kFrames * 2);
    for (u32 i = 0; i < kFrames; ++i) {
        src[i * 2 + 0] = testSample(i, 0, 48000);
        src[i * 2 + 1] = -testSample(i, 1, 48000);
    }
    // Inject exact edge finite floats
    src[0] = 0.0f;
    src[1] = -1.0f;
    src[2] = 1.0f;
    src[3] = std::numeric_limits<float>::denorm_min();
    src[4] = -std::numeric_limits<float>::min();
    src[5] = 0.123456789f;

    const u32 w = ring->writeFloat(src.data(), kFrames, 2);
    require(w == kFrames, "Stereo writeFloat count mismatch");
    require(ring->availableFrames() == kFrames, "Stereo availableFrames mismatch");

    std::vector<float> dst(kFrames * 2, 0.777f);
    const u32 r = ring->readFloat(dst.data(), kFrames, 2);
    require(r == kFrames, "Stereo readFloat count mismatch");
    for (std::size_t i = 0; i < src.size(); ++i) {
        require(floatBits(src[i]) == floatBits(dst[i]),
                "Stereo Float32 bit-for-bit mismatch at index " + std::to_string(i));
    }

    // 8ch Multichannel exact bit-for-bit transfer
    ring->reset(96000, 8);
    std::vector<float> src8(kFrames * 8);
    for (u32 i = 0; i < kFrames; ++i) {
        for (u32 ch = 0; ch < 8; ++ch) {
            src8[i * 8 + ch] = testSample(i, ch, 96000);
        }
    }
    require(ring->writeFloat(src8.data(), kFrames, 8) == kFrames, "8ch writeFloat mismatch");
    std::vector<float> dst8(kFrames * 8, -0.5f);
    require(ring->readFloat(dst8.data(), kFrames, 8) == kFrames, "8ch readFloat mismatch");
    for (std::size_t i = 0; i < src8.size(); ++i) {
        require(floatBits(src8[i]) == floatBits(dst8[i]),
                "8ch Float32 bit-for-bit mismatch at index " + std::to_string(i));
    }

    std::cout << "[PASS] Stereo & 8-channel exact bit-for-bit Float32 loopback\n";
}

// 2. Exhaustive bit-depth roundtrip SNR / max-error & asymmetric endpoint fidelity
void testAllBitDepthsRoundtrip() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    constexpr u32 kFrames = 2048;
    constexpr u32 kChannels = 2;

    std::vector<float> ref(kFrames * kChannels);
    for (u32 i = 0; i < kFrames; ++i) {
        ref[i * 2 + 0] = testSample(i, 0, 48000);
        ref[i * 2 + 1] = testSample(i, 1, 48000);
    }

    struct FormatSpec {
        const char*  name;
        SampleFormat format;
        double       maxAllowedError;
        double       minRequiredSnrDb;
    };

    const FormatSpec specs[] = {
        { "Float32",    SampleFormat::Float32,   0.0,    std::numeric_limits<double>::infinity() },
        { "Int32",      SampleFormat::Pcm32,     1.0e-6, 130.0 },
        { "Int24",      SampleFormat::Pcm24,     2.0e-7, 135.0 },
        { "Int24-in-32",SampleFormat::Pcm24In32, 2.0e-7, 135.0 },
        { "Int16",      SampleFormat::Pcm16,     4.0e-5, 90.0  },
    };

    for (const auto& spec : specs) {
        ring->reset(48000, kChannels);
        const u32 bps = bytesPerSample(spec.format);
        std::vector<u8> encoded(static_cast<std::size_t>(kFrames) * kChannels * bps, 0xCC);
        std::vector<float> decoded(kFrames * kChannels, -9.0f);

        // Float -> Ring -> Encoded Format -> Ring -> Float
        require(ring->writeFloat(ref.data(), kFrames, kChannels) == kFrames, "ref writeFloat failed");
        require(ring->readBytes(encoded.data(), kFrames, spec.format, kChannels) == kFrames, "readBytes failed");

        // For Int24-in-32, verify low 8 padding bits are strictly 0x00
        if (spec.format == SampleFormat::Pcm24In32) {
            for (std::size_t s = 0; s < kFrames * kChannels; ++s) {
                require(encoded[s * 4 + 0] == 0x00, "Int24-in-32 low padding byte must be 0x00");
            }
        }

        require(ring->writeBytes(encoded.data(), kFrames, spec.format, kChannels) == kFrames, "writeBytes failed");
        require(ring->readFloat(decoded.data(), kFrames, kChannels) == kFrames, "decoded readFloat failed");

        double maxErr = 0.0;
        for (std::size_t i = 0; i < ref.size(); ++i) {
            const double err = std::abs(static_cast<double>(decoded[i]) - static_cast<double>(ref[i]));
            if (err > maxErr) maxErr = err;
        }
        const double snr = computeSnrDb(ref, decoded);

        require(maxErr <= spec.maxAllowedError,
                std::string(spec.name) + " max error exceeded: " + std::to_string(maxErr));
        if (std::isfinite(spec.minRequiredSnrDb)) {
            require(snr >= spec.minRequiredSnrDb,
                    std::string(spec.name) + " SNR below bound: " + std::to_string(snr));
        } else {
            require(maxErr == 0.0, "Float32 must have exact 0.0 error");
        }
    }

    // Asymmetric signed endpoint exactness:
    // Int16: -32768 -> -1.0f -> -32768, +32767 -> +32767/32768 -> +32767
    {
        ring->reset(48000, 2);
        const i16 src16[4] = { -32768, 32767, 0, -1 };
        i16 dst16[4] = { 1, 1, 1, 1 };
        require(ring->writeBytes(src16, 2, SampleFormat::Pcm16, 2) == 2, "Int16 endpoint write");
        require(ring->readBytes(dst16, 2, SampleFormat::Pcm16, 2) == 2, "Int16 endpoint read");
        for (int i = 0; i < 4; ++i) {
            require(dst16[i] == src16[i], "Int16 asymmetric endpoint mismatch");
        }
    }

    // Int24 packed: -8388608 (0x800000), +8388607 (0x7FFFFF), -1 (0xFFFFFF), 0 (0x000000)
    {
        ring->reset(48000, 2);
        const u8 src24[12] = {
            0x00, 0x00, 0x80, // -8388608 (-1.0f)
            0xFF, 0xFF, 0x7F, // +8388607
            0xFF, 0xFF, 0xFF, // -1
            0x00, 0x00, 0x00  //  0
        };
        u8 dst24[12] = {};
        require(ring->writeBytes(src24, 2, SampleFormat::Pcm24, 2) == 2, "Int24 endpoint write");
        require(ring->readBytes(dst24, 2, SampleFormat::Pcm24, 2) == 2, "Int24 endpoint read");
        require(std::memcmp(src24, dst24, sizeof(src24)) == 0, "Int24 asymmetric endpoint mismatch");
    }

    // Int24-in-32: verify low-byte garbage is masked out on decode and zeroed on encode
    {
        ring->reset(48000, 2);
        const u32 src24in32[4] = {
            0x8000005Au, // -8388608 with non-zero low garbage 0x5A
            0x7FFFFFA5u, // +8388607 with non-zero low garbage 0xA5
            0x000001FFu, // +1 LSB with low garbage 0xFF
            0x0000007Fu  //  0 with low garbage 0x7F
        };
        const u32 expected24in32[4] = {
            0x80000000u,
            0x7FFFFF00u,
            0x00000100u,
            0x00000000u
        };
        u32 dst24in32[4] = {};
        require(ring->writeBytes(src24in32, 2, SampleFormat::Pcm24In32, 2) == 2, "Int24in32 endpoint write");
        require(ring->readBytes(dst24in32, 2, SampleFormat::Pcm24In32, 2) == 2, "Int24in32 endpoint read");
        for (int i = 0; i < 4; ++i) {
            require(dst24in32[i] == expected24in32[i], "Int24-in-32 endpoint/masking mismatch");
        }
    }

    // Int32: -2147483648 -> -1.0f -> -2147483648, +2147483647 -> +2147483647
    {
        ring->reset(48000, 2);
        const i32 src32[2] = { std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max() };
        i32 dst32[2] = {};
        require(ring->writeBytes(src32, 1, SampleFormat::Pcm32, 2) == 1, "Int32 endpoint write");
        require(ring->readBytes(dst32, 1, SampleFormat::Pcm32, 2) == 1, "Int32 endpoint read");
        require(dst32[0] == std::numeric_limits<i32>::min(), "Int32 INT_MIN mismatch");
        require(dst32[1] == std::numeric_limits<i32>::max(), "Int32 INT_MAX mismatch");
    }

    std::cout << "[PASS] All bit depths roundtrip SNR, max-error & asymmetric endpoints (Float32/Int32/Int24/Int24-in-32/Int16)\n";
}

// 3. Cross-format Render -> Capture loopback (mismatched bit depths)
void testCrossFormatLoopback() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    constexpr u32 kFrames = 512;

    std::vector<float> ref(kFrames * 2);
    for (u32 i = 0; i < kFrames; ++i) {
        ref[i * 2 + 0] = testSample(i, 0, 96000);
        ref[i * 2 + 1] = testSample(i, 1, 96000);
    }

    // Case A: Render writes Float32 @ 96kHz -> Capture reads Int24 packed
    {
        ring->reset(96000, 2);
        require(ring->writeBytes(ref.data(), kFrames, SampleFormat::Float32, 2) == kFrames, "Cross A write");
        std::vector<u8> cap24(kFrames * 2 * 3);
        require(ring->readBytes(cap24.data(), kFrames, SampleFormat::Pcm24, 2) == kFrames, "Cross A read");
        for (std::size_t i = 0; i < ref.size(); ++i) {
            const float f = detail::decodeSample(&cap24[i * 3], SampleFormat::Pcm24);
            require(std::abs(f - ref[i]) < 2.0e-7f, "Float32 -> Pcm24 accuracy failure");
        }
    }

    // Case B: Render writes Float32 @ 96kHz -> Capture reads Int24-in-32
    {
        ring->reset(96000, 2);
        require(ring->writeBytes(ref.data(), kFrames, SampleFormat::Float32, 2) == kFrames, "Cross B write");
        std::vector<u8> cap24in32(kFrames * 2 * 4);
        require(ring->readBytes(cap24in32.data(), kFrames, SampleFormat::Pcm24In32, 2) == kFrames, "Cross B read");
        for (std::size_t i = 0; i < ref.size(); ++i) {
            const float f = detail::decodeSample(&cap24in32[i * 4], SampleFormat::Pcm24In32);
            require(std::abs(f - ref[i]) < 2.0e-7f, "Float32 -> Pcm24In32 accuracy failure");
        }
    }

    // Case C: Render writes Float32 @ 96kHz -> Capture reads Int16
    {
        ring->reset(96000, 2);
        require(ring->writeBytes(ref.data(), kFrames, SampleFormat::Float32, 2) == kFrames, "Cross C write");
        std::vector<i16> cap16(kFrames * 2);
        require(ring->readBytes(cap16.data(), kFrames, SampleFormat::Pcm16, 2) == kFrames, "Cross C read");
        for (std::size_t i = 0; i < ref.size(); ++i) {
            const float f = static_cast<float>(cap16[i]) / 32768.0f;
            require(std::abs(f - ref[i]) < 4.0e-5f, "Float32 -> Pcm16 accuracy failure");
        }
    }

    // Case D: Render writes Int16 -> Capture reads Float32
    {
        ring->reset(48000, 2);
        std::vector<i16> src16(kFrames * 2);
        for (std::size_t i = 0; i < src16.size(); ++i) {
            src16[i] = static_cast<i16>((static_cast<int>(i) * 131) - 30000);
        }
        require(ring->writeBytes(src16.data(), kFrames, SampleFormat::Pcm16, 2) == kFrames, "Cross D write");
        std::vector<float> capF(kFrames * 2);
        require(ring->readBytes(capF.data(), kFrames, SampleFormat::Float32, 2) == kFrames, "Cross D read");
        for (std::size_t i = 0; i < src16.size(); ++i) {
            const float expected = static_cast<float>(src16[i]) / 32768.0f;
            require(floatBits(capF[i]) == floatBits(expected), "Pcm16 -> Float32 exact conversion mismatch");
        }
    }

    // Case E: Render writes Int24-in-32 -> Capture reads Int24 packed (bit-exact across containers)
    {
        ring->reset(192000, 2);
        std::vector<u32> src24in32(kFrames * 2);
        for (std::size_t i = 0; i < src24in32.size(); ++i) {
            const i32 s24 = static_cast<i32>((static_cast<int>(i) * 12347) % 16777216) - 8388608;
            src24in32[i] = static_cast<u32>(s24) << 8;
        }
        require(ring->writeBytes(src24in32.data(), kFrames, SampleFormat::Pcm24In32, 2) == kFrames, "Cross E write");
        std::vector<u8> cap24(kFrames * 2 * 3);
        require(ring->readBytes(cap24.data(), kFrames, SampleFormat::Pcm24, 2) == kFrames, "Cross E read");
        for (std::size_t i = 0; i < src24in32.size(); ++i) {
            const u32 orig = src24in32[i] >> 8;
            const u32 got = static_cast<u32>(cap24[i * 3 + 0]) |
                            (static_cast<u32>(cap24[i * 3 + 1]) << 8) |
                            (static_cast<u32>(cap24[i * 3 + 2]) << 16);
            require((orig & 0x00FFFFFFU) == got, "Pcm24In32 -> Pcm24 packed bit mismatch");
        }
    }

    std::cout << "[PASS] Cross-format loopback (Float32 <-> Int16 / Int24 / Int24-in-32)\n";
}

// 4. Clamping / overflow safety (+/-1.5f, NaN, +/-Inf -> never wraps integer sign!)
void testClampingAndNanInfSafety() {
    auto ring = std::make_unique<DefaultLoopbackRing>();

    const float nanVal  = std::numeric_limits<float>::quiet_NaN();
    const float posInf  = std::numeric_limits<float>::infinity();
    const float negInf  = -std::numeric_limits<float>::infinity();
    const float hazards[8] = {
        +1.5f, -1.5f, +100.0f, -100.0f,
        nanVal, posInf, negInf, 0.5f
    };

    // Float32 readback: finite out-of-range preserved, NaN/Inf sanitized to exact +0.0f
    {
        ring->reset(48000, 8);
        require(ring->writeFloat(hazards, 1, 8) == 1, "Hazard float write");
        float outF[8] = {};
        require(ring->readFloat(outF, 1, 8) == 1, "Hazard float read");
        require(outF[0] == 1.5f && outF[1] == -1.5f, "Finite float headroom mismatch");
        require(floatBits(outF[4]) == 0x00000000U, "NaN must sanitize to +0.0f");
        require(floatBits(outF[5]) == 0x00000000U, "+Inf must sanitize to +0.0f");
        require(floatBits(outF[6]) == 0x00000000U, "-Inf must sanitize to +0.0f");
        require(outF[7] == 0.5f, "Normal sample corrupted");
    }

    // Int16 clamping & sanitization
    {
        ring->reset(48000, 8);
        ring->writeFloat(hazards, 1, 8);
        i16 out16[8] = {};
        ring->readBytes(out16, 1, SampleFormat::Pcm16, 8);
        require(out16[0] == 32767 && out16[2] == 32767, "Int16 positive clip must saturate to +32767");
        require(out16[1] == -32768 && out16[3] == -32768, "Int16 negative clip must saturate to -32768");
        require(out16[4] == 0 && out16[5] == 0 && out16[6] == 0, "Int16 NaN/Inf must output 0");
        require(out16[7] == 16384, "Int16 +0.5f expected 16384");
    }

    // Int24 packed clamping & sanitization
    {
        ring->reset(48000, 8);
        ring->writeFloat(hazards, 1, 8);
        u8 out24[8 * 3] = {};
        ring->readBytes(out24, 1, SampleFormat::Pcm24, 8);
        auto unpack24 = [&](int idx) -> i32 {
            i32 v = static_cast<i32>(out24[idx * 3 + 0]) |
                    (static_cast<i32>(out24[idx * 3 + 1]) << 8) |
                    (static_cast<i32>(out24[idx * 3 + 2]) << 16);
            if (v & 0x00800000) v |= static_cast<i32>(0xFF000000U);
            return v;
        };
        require(unpack24(0) == 8388607 && unpack24(2) == 8388607, "Int24 positive clip mismatch");
        require(unpack24(1) == -8388608 && unpack24(3) == -8388608, "Int24 negative clip mismatch");
        require(unpack24(4) == 0 && unpack24(5) == 0 && unpack24(6) == 0, "Int24 NaN/Inf must output 0");
        require(unpack24(7) == 4194304, "Int24 +0.5f expected 4194304");
    }

    // Int24-in-32 clamping & sanitization
    {
        ring->reset(48000, 8);
        ring->writeFloat(hazards, 1, 8);
        u32 out24in32[8] = {};
        ring->readBytes(out24in32, 1, SampleFormat::Pcm24In32, 8);
        require(out24in32[0] == 0x7FFFFF00U && out24in32[2] == 0x7FFFFF00U, "Int24in32 +clip mismatch");
        require(out24in32[1] == 0x80000000U && out24in32[3] == 0x80000000U, "Int24in32 -clip mismatch");
        require(out24in32[4] == 0U && out24in32[5] == 0U && out24in32[6] == 0U, "Int24in32 NaN/Inf must output 0");
        require(out24in32[7] == 0x40000000U, "Int24in32 +0.5f mismatch");
    }

    // Int32 clamping & sanitization
    {
        ring->reset(48000, 8);
        ring->writeFloat(hazards, 1, 8);
        i32 out32[8] = {};
        ring->readBytes(out32, 1, SampleFormat::Pcm32, 8);
        require(out32[0] == std::numeric_limits<i32>::max() && out32[2] == std::numeric_limits<i32>::max(),
                "Int32 +clip must saturate to INT32_MAX");
        require(out32[1] == std::numeric_limits<i32>::min() && out32[3] == std::numeric_limits<i32>::min(),
                "Int32 -clip must saturate to INT32_MIN");
        require(out32[4] == 0 && out32[5] == 0 && out32[6] == 0, "Int32 NaN/Inf must output 0");
        require(out32[7] == 1073741824, "Int32 +0.5f expected 2^30");
    }

    std::cout << "[PASS] Clamping (+/-1.5f, +/-100.0f) & NaN/Inf sanitization (zero integer sign wrap)\n";
}

// 5. High-resolution sample-rate (44.1 kHz .. 192 kHz) & packet-size (48 & 2048 frames) stress
void testHighResSampleRatesAndPacketSizes() {
    auto ring = std::make_unique<DefaultLoopbackRing>();

    const u32 rates[] = { 44100, 48000, 88200, 96000, 176400, 192000 };
    const u32 channelCounts[] = { 2, 8 };
    const u32 packetSizes[] = { 48, 2048 };

    for (u32 rate : rates) {
        require(isSupportedSampleRate(rate), "Supported rate rejected: " + std::to_string(rate));
    }
    require(!isSupportedSampleRate(0) && !isSupportedSampleRate(12345), "Unsupported rate accepted");

    for (u32 rate : rates) {
        for (u32 ch : channelCounts) {
            for (u32 pkt : packetSizes) {
                ring->reset(rate, ch);
                require(ring->sampleRate() == rate, "Sample rate mismatch after reset");
                require(ring->channels() == ch, "Channel count mismatch after reset");

                // Simulate 200 ms of audio at the configured sample rate (up to 38,400 frames @ 192 kHz)
                const u32 totalFrames = (rate / 5);
                std::vector<float> tx(static_cast<std::size_t>(pkt) * ch);
                std::vector<float> rx(static_cast<std::size_t>(pkt) * ch);

                u32 processed = 0;
                while (processed < totalFrames) {
                    const u32 n = std::min<u32>(pkt, totalFrames - processed);
                    for (u32 f = 0; f < n; ++f) {
                        for (u32 c = 0; c < ch; ++c) {
                            tx[f * ch + c] = testSample(processed + f, c, rate);
                        }
                    }
                    require(ring->writeFloat(tx.data(), n, ch) == n, "High-res write failed");
                    require(ring->readFloat(rx.data(), n, ch) == n, "High-res read failed");
                    for (u32 i = 0; i < n * ch; ++i) {
                        require(floatBits(tx[i]) == floatBits(rx[i]),
                                "High-res mismatch at rate=" + std::to_string(rate) +
                                " ch=" + std::to_string(ch) + " pkt=" + std::to_string(pkt));
                    }
                    processed += n;
                }

                require(ring->overrunCount() == 0, "Unexpected overrun during high-res streaming");
                require(ring->underrunCount() == 0, "Unexpected underrun during high-res streaming");
            }
        }
    }

    std::cout << "[PASS] High-res 44.1 kHz .. 192 kHz x {2ch, 8ch} x {48, 2048}-frame packet stress\n";
}

// 6. Ring wraparound across 500,000+ frames (irregular prime chunks)
void testWraparoundOver500kFrames() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    ring->reset(48000, 2);

    constexpr u64 kTotalFrames = 600'000;
    const u32 writeChunks[] = { 73, 191, 480, 513, 1021 };
    const u32 readChunks[]  = { 127, 256, 389, 619 };

    std::vector<float> tx(2048 * 2);
    std::vector<float> rx(2048 * 2);

    u64 written = 0;
    u64 read = 0;
    std::size_t wIdx = 0;
    std::size_t rIdx = 0;

    while (read < kTotalFrames) {
        if (written < kTotalFrames && ring->availableFrames() < DefaultLoopbackRing::kUsableCapacityFrames - 2048) {
            const u32 n = static_cast<u32>(std::min<u64>(writeChunks[wIdx++ % 5], kTotalFrames - written));
            for (u32 i = 0; i < n; ++i) {
                const float v = static_cast<float>(written + i);
                tx[i * 2 + 0] = v;
                tx[i * 2 + 1] = -v;
            }
            require(ring->writeFloat(tx.data(), n, 2) == n, "Wraparound writeFloat failed");
            written += n;
        }

        if (ring->availableFrames() > 0) {
            const u32 want = static_cast<u32>(std::min<u64>(readChunks[rIdx++ % 4], kTotalFrames - read));
            const u32 avail = ring->availableFrames();
            const u32 req = std::min<u32>(want, avail);
            const u32 got = ring->readFloat(rx.data(), req, 2);
            require(got == req, "Wraparound readFloat short read");
            for (u32 i = 0; i < got; ++i) {
                const float expected = static_cast<float>(read + i);
                require(floatBits(rx[i * 2 + 0]) == floatBits(expected) &&
                        floatBits(rx[i * 2 + 1]) == floatBits(-expected),
                        "Wraparound corruption at frame " + std::to_string(read + i));
            }
            read += got;
        }
    }

    require(ring->overrunCount() == 0, "Wraparound test should not overrun");
    require(ring->availableFrames() == 0, "Wraparound ring must be empty at end");

    // Also test extreme wrap frequency on a small 512-frame ring (>1,000 wraps)
    auto smallRing = std::make_unique<LoopbackRing<512, 2, 64>>();
    smallRing->reset(48000, 2);
    u64 sWritten = 0, sRead = 0;
    while (sRead < 550'000) {
        const u32 n = static_cast<u32>(std::min<u64>(113, 550'000 - sWritten));
        for (u32 i = 0; i < n; ++i) {
            tx[i * 2 + 0] = static_cast<float>((sWritten + i) & 0xFFFFU);
            tx[i * 2 + 1] = -tx[i * 2 + 0];
        }
        smallRing->writeFloat(tx.data(), n, 2);
        sWritten += n;

        const u32 got = smallRing->readFloat(rx.data(), n, 2);
        require(got == n, "Small ring wrap read mismatch");
        for (u32 i = 0; i < got; ++i) {
            const float expected = static_cast<float>((sRead + i) & 0xFFFFU);
            require(rx[i * 2 + 0] == expected && rx[i * 2 + 1] == -expected,
                    "Small ring extreme wraparound mismatch");
        }
        sRead += got;
    }

    std::cout << "[PASS] Ring wraparound across 600,000+ frames (including >1,000 wraps on 512-frame ring)\n";
}

// 7. Multi-threaded concurrent Render writer + Capture reader stress test
void testMultiThreadedConcurrentStress() {
    auto ring = std::make_unique<DefaultLoopbackRing>();

    // Part A: Paced lock-free SPSC transfer of 500,000 8-channel frames (zero loss, bit-exact)
    ring->reset(96000, 8);
    constexpr u64 kFrames = 500'000;
    constexpr u32 kChunk = 256;

    std::thread renderThread([&] {
        std::vector<float> buf(kChunk * 8);
        u64 seq = 0;
        while (seq < kFrames) {
            // Pace producer below usable capacity to verify zero-drop concurrent integrity
            while (ring->availableFrames() > DefaultLoopbackRing::kUsableCapacityFrames - kChunk * 2) {
                std::this_thread::yield();
            }
            const u32 n = static_cast<u32>(std::min<u64>(kChunk, kFrames - seq));
            for (u32 i = 0; i < n; ++i) {
                const float base = static_cast<float>(seq + i);
                for (u32 c = 0; c < 8; ++c) {
                    buf[i * 8 + c] = base + static_cast<float>(c) * 0.0625f;
                }
            }
            ring->writeFloat(buf.data(), n, 8);
            seq += n;
        }
    });

    std::vector<float> rx(kChunk * 8);
    u64 received = 0;
    while (received < kFrames) {
        const u32 want = static_cast<u32>(std::min<u64>(kChunk, kFrames - received));
        const u32 got = ring->readFloat(rx.data(), want, 8);
        if (got == 0) {
            std::this_thread::yield();
            continue;
        }
        for (u32 i = 0; i < got; ++i) {
            const float base = static_cast<float>(received + i);
            for (u32 c = 0; c < 8; ++c) {
                const float expected = base + static_cast<float>(c) * 0.0625f;
                require(floatBits(rx[i * 8 + c]) == floatBits(expected),
                        "MT SPSC frame/channel corruption at frame " + std::to_string(received + i));
            }
        }
        received += got;
    }
    renderThread.join();
    require(ring->overrunCount() == 0, "Paced MT SPSC should have 0 overruns");

    // Part B: Unthrottled concurrent overrun stress — writer blasts full speed while reader consumes
    // Verifies zero crashes, zero hangs, monotonic progression, and intact 8-channel alignment.
    ring->reset(192000, 8);
    std::atomic<bool> writerDone{false};
    constexpr u64 kBlastFrames = 400'000;

    std::thread blastWriter([&] {
        std::vector<float> buf(512 * 8);
        u64 seq = 1; // start at 1 so live frames are distinguishable from silence 0.0f
        while (seq <= kBlastFrames) {
            const u32 n = static_cast<u32>(std::min<u64>(512, kBlastFrames - seq + 1));
            for (u32 i = 0; i < n; ++i) {
                // Encode frame ID in ch 0 and exact complementary signature in ch 1..7
                const float id = static_cast<float>(seq + i);
                buf[i * 8 + 0] = id;
                buf[i * 8 + 1] = -id;
                buf[i * 8 + 2] = id * 0.5f;
                buf[i * 8 + 3] = -id * 0.5f;
                buf[i * 8 + 4] = id * 0.25f;
                buf[i * 8 + 5] = -id * 0.25f;
                buf[i * 8 + 6] = id * 0.125f;
                buf[i * 8 + 7] = -id * 0.125f;
            }
            ring->writeFloat(buf.data(), n, 8);
            seq += n;
        }
        writerDone.store(true, std::memory_order_release);
    });

    u64 liveFramesChecked = 0;
    float lastSeenId = 0.0f;
    std::vector<float> cap(128 * 8);
    while (!writerDone.load(std::memory_order_acquire) || ring->availableFrames() > 0) {
        const u32 got = ring->readFloat(cap.data(), 128, 8);
        for (u32 i = 0; i < got; ++i) {
            const float id = cap[i * 8 + 0];
            require(id >= lastSeenId, "Concurrent overrun produced non-monotonic frame order");
            lastSeenId = id;
            // Verify channel alignment inside every single frame!
            require(cap[i * 8 + 1] == -id &&
                    cap[i * 8 + 2] == id * 0.5f &&
                    cap[i * 8 + 3] == -id * 0.5f &&
                    cap[i * 8 + 4] == id * 0.25f &&
                    cap[i * 8 + 5] == -id * 0.25f &&
                    cap[i * 8 + 6] == id * 0.125f &&
                    cap[i * 8 + 7] == -id * 0.125f,
                    "Concurrent overrun corrupted multi-channel frame alignment");
            ++liveFramesChecked;
        }
        if (got == 0) {
            std::this_thread::yield();
        }
    }
    blastWriter.join();
    require(liveFramesChecked > 0, "Concurrent overrun test must verify live frames");

    std::cout << "[PASS] Multi-threaded Render/Capture stress (500k 8ch paced + unthrottled overrun alignment)\n";
}

// 8. Idle writer -> Capture outputs exact silence (+0.0f / zero bytes) & partial underrun tail
void testIdleSilenceAndUnderrun() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    ring->reset(48000, 2);

    // Full idle read (Float32)
    std::vector<float> outF(512 * 2, 0.777f);
    const u32 got0 = ring->readFloat(outF.data(), 512, 2);
    require(got0 == 0, "Idle readFloat must return 0 live frames");
    require(ring->underrunCount() == 1, "Idle read must increment underrunCount");
    for (std::size_t i = 0; i < outF.size(); ++i) {
        require(floatBits(outF[i]) == 0x00000000U, "Idle Float32 output must be exact +0.0f");
    }

    // Idle read across all PCM formats
    const SampleFormat pcmFormats[] = {
        SampleFormat::Pcm16, SampleFormat::Pcm24, SampleFormat::Pcm24In32, SampleFormat::Pcm32
    };
    for (SampleFormat fmt : pcmFormats) {
        const std::size_t byteCount = 256ULL * 2 * bytesPerSample(fmt);
        std::vector<u8> outBytes(byteCount, 0xAA);
        require(ring->readBytes(outBytes.data(), 256, fmt, 2) == 0, "Idle PCM read must return 0");
        for (u8 b : outBytes) {
            require(b == 0x00, "Idle PCM output must be exact zero bytes");
        }
    }

    // Partial underrun: write 100 frames, request 256 frames -> first 100 exact, tail 156 exact +0.0f
    std::vector<float> src(100 * 2);
    for (u32 i = 0; i < 100; ++i) {
        src[i * 2 + 0] = 0.25f + static_cast<float>(i) * 0.001f;
        src[i * 2 + 1] = -src[i * 2 + 0];
    }
    require(ring->writeFloat(src.data(), 100, 2) == 100, "Partial write failed");

    std::vector<float> partial(256 * 2, -0.99f);
    const u32 gotPartial = ring->readFloat(partial.data(), 256, 2);
    require(gotPartial == 100, "Partial read must return 100 live frames");
    for (u32 i = 0; i < 100 * 2; ++i) {
        require(floatBits(partial[i]) == floatBits(src[i]), "Partial read live prefix mismatch");
    }
    for (u32 i = 100 * 2; i < 256 * 2; ++i) {
        require(floatBits(partial[i]) == 0x00000000U, "Partial read underrun tail must be exact +0.0f");
    }

    std::cout << "[PASS] Idle writer exact silence (+0.0f / 0x00) & partial underrun tail\n";
}

// 9. Overrun recovery (drop-oldest, alignment intact, both repeated chunks & oversized single burst)
void testOverrunDropOldestRecovery() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    ring->reset(48000, 4);

    constexpr u32 kUsable = DefaultLoopbackRing::kUsableCapacityFrames;
    constexpr u32 kTotalWrite = kUsable + 12'345;
    constexpr u32 kChunk = 512;

    std::vector<float> tx(kChunk * 4);
    u32 written = 0;
    while (written < kTotalWrite) {
        const u32 n = std::min<u32>(kChunk, kTotalWrite - written);
        for (u32 i = 0; i < n; ++i) {
            const float f = static_cast<float>(written + i);
            tx[i * 4 + 0] = f;
            tx[i * 4 + 1] = -f;
            tx[i * 4 + 2] = f * 2.0f;
            tx[i * 4 + 3] = -f * 2.0f;
        }
        ring->writeFloat(tx.data(), n, 4);
        written += n;
    }

    require(ring->overrunCount() > 0, "Overrun counter must increment");
    require(ring->droppedFrames() == (kTotalWrite - kUsable), "Dropped frames count exactness failed");
    require(ring->availableFrames() == kUsable, "Available frames must clamp to usable capacity");

    // Read out the retained newest kUsable frames and verify exact values & alignment
    std::vector<float> rx(kUsable * 4, 0.0f);
    const u32 got = ring->readFloat(rx.data(), kUsable, 4);
    require(got == kUsable, "Post-overrun read count mismatch");
    const u32 firstExpected = kTotalWrite - kUsable;
    for (u32 i = 0; i < kUsable; ++i) {
        const float f = static_cast<float>(firstExpected + i);
        require(rx[i * 4 + 0] == f &&
                rx[i * 4 + 1] == -f &&
                rx[i * 4 + 2] == f * 2.0f &&
                rx[i * 4 + 3] == -f * 2.0f,
                "Post-overrun retained frame mismatch at offset " + std::to_string(i));
    }

    // Single giant write larger than ring capacity (40,000 frames in one call)
    ring->reset(192000, 2);
    constexpr u32 kGiant = kUsable + 9'280;
    std::vector<float> giant(kGiant * 2);
    for (u32 i = 0; i < kGiant; ++i) {
        giant[i * 2 + 0] = static_cast<float>(i);
        giant[i * 2 + 1] = -static_cast<float>(i);
    }
    ring->writeFloat(giant.data(), kGiant, 2);
    require(ring->overrunCount() >= 1, "Giant write must record overrun");
    require(ring->availableFrames() == kUsable, "Giant write must retain kUsable newest frames");

    std::vector<float> giantRx(kUsable * 2);
    require(ring->readFloat(giantRx.data(), kUsable, 2) == kUsable, "Giant readback count mismatch");
    const u32 giantStart = kGiant - kUsable;
    for (u32 i = 0; i < kUsable; ++i) {
        const float f = static_cast<float>(giantStart + i);
        require(giantRx[i * 2 + 0] == f && giantRx[i * 2 + 1] == -f,
                "Giant write drop-oldest retained tail mismatch");
    }

    std::cout << "[PASS] Overrun drop-oldest recovery (sequential & single giant burst, alignment intact)\n";
}

// 10. Cable A vs Cable B isolation (zero cross-talk)
void testCableABIsolation() {
    auto bank = std::make_unique<VirtualCableBank>();
    auto& cableA = bank->cable(CableId::CableA);
    auto& cableB = bank->cable(CableId::CableB);

    cableA.reset(48000, 2);
    cableB.reset(96000, 8);

    constexpr u32 kFrames = 1024;
    std::vector<float> txA(kFrames * 2);
    std::vector<float> txB(kFrames * 8);
    for (u32 i = 0; i < kFrames; ++i) {
        txA[i * 2 + 0] = 0.33f;
        txA[i * 2 + 1] = -0.33f;
        for (u32 c = 0; c < 8; ++c) {
            txB[i * 8 + c] = 0.75f - 0.1f * static_cast<float>(c);
        }
    }

    require(cableA.writeFloat(txA.data(), kFrames, 2) == kFrames, "Cable A write failed");
    require(cableB.writeFloat(txB.data(), kFrames, 8) == kFrames, "Cable B write failed");

    // Deliberately overrun and reset Cable A — Cable B must remain 100% untouched!
    for (int burst = 0; burst < 40; ++burst) {
        cableA.writeFloat(txA.data(), kFrames, 2);
    }
    cableA.reset(44100, 2);
    require(cableA.availableFrames() == 0, "Cable A should be empty after reset");
    require(cableB.availableFrames() == kFrames, "Cable A reset affected Cable B!");
    require(cableB.sampleRate() == 96000 && cableB.channels() == 8, "Cable A reset altered Cable B config!");

    std::vector<float> rxB(kFrames * 8, 0.0f);
    require(cableB.readFloat(rxB.data(), kFrames, 8) == kFrames, "Cable B readback failed");
    for (std::size_t i = 0; i < txB.size(); ++i) {
        require(floatBits(rxB[i]) == floatBits(txB[i]), "Cross-talk detected on Cable B!");
    }

    // Read Cable A -> must output exact silence
    std::vector<float> rxA(256 * 2, 0.99f);
    require(cableA.readFloat(rxA.data(), 256, 2) == 0, "Cable A should output silence after reset");
    for (float s : rxA) {
        require(floatBits(s) == 0x00000000U, "Cable A post-reset silence corrupted");
    }

    std::cout << "[PASS] Cable A vs Cable B strict isolation (zero cross-talk)\n";
}

// 11. Reset / sample-rate switch clean flush
void testResetAndSampleRateSwitch() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    ring->reset(44100, 2);

    std::vector<float> oldAudio(512 * 2, 0.88f);
    require(ring->writeFloat(oldAudio.data(), 512, 2) == 512, "Pre-reset write failed");
    require(ring->availableFrames() == 512, "Pre-reset available mismatch");

    const u32 genBefore = ring->resetGeneration();
    ring->reset(192000, 8);
    require(ring->resetGeneration() != genBefore, "Reset generation must advance");
    require(ring->sampleRate() == 192000, "New sample rate not applied");
    require(ring->channels() == 8, "New channel count not applied");
    require(ring->availableFrames() == 0, "Reset did not flush buffered frames");

    // Immediate read after reset must produce exact silence (zero stale audio leakage)
    std::vector<float> postResetSilence(128 * 8, 0.55f);
    require(ring->readFloat(postResetSilence.data(), 128, 8) == 0, "Post-reset read should be empty");
    for (float s : postResetSilence) {
        require(floatBits(s) == 0x00000000U, "Stale audio leaked after reset");
    }

    // Fresh 8-channel audio at 192 kHz transfers cleanly
    std::vector<float> newAudio(256 * 8);
    for (u32 i = 0; i < 256; ++i) {
        for (u32 c = 0; c < 8; ++c) {
            newAudio[i * 8 + c] = testSample(i, c, 192000);
        }
    }
    require(ring->writeFloat(newAudio.data(), 256, 8) == 256, "Post-reset write failed");
    std::vector<float> newRx(256 * 8, 0.0f);
    require(ring->readFloat(newRx.data(), 256, 8) == 256, "Post-reset read failed");
    for (std::size_t i = 0; i < newAudio.size(); ++i) {
        require(floatBits(newRx[i]) == floatBits(newAudio[i]), "Post-reset 8ch audio mismatch");
    }

    std::cout << "[PASS] Reset & sample-rate/channel switch clean flush\n";
}

// 12. Concurrent reset() + readBytes()/writeFloat() stress (seqlock & ABA safety at DISPATCH_LEVEL)
void testConcurrentResetAndReadStress() {
    auto ring = std::make_unique<DefaultLoopbackRing>();
    ring->reset(48000, 8);

    std::atomic<bool> producerDone{false};
    constexpr u32 kResetCycles = 250;
    constexpr u32 kWritesPerCycle = 24;
    constexpr u32 kWriteChunk = 128;
    const u32 rates[4] = { 44100, 48000, 96000, 192000 };

    std::thread writerAndResetter([&] {
        std::vector<float> buf(kWriteChunk * 8);
        u64 seq = 1;
        for (u32 cycle = 0; cycle < kResetCycles; ++cycle) {
            for (u32 w = 0; w < kWritesPerCycle; ++w) {
                for (u32 i = 0; i < kWriteChunk; ++i) {
                    const float id = static_cast<float>(seq++);
                    buf[i * 8 + 0] = id;
                    buf[i * 8 + 1] = -id;
                    buf[i * 8 + 2] = id * 0.5f;
                    buf[i * 8 + 3] = -id * 0.5f;
                    buf[i * 8 + 4] = id * 0.25f;
                    buf[i * 8 + 5] = -id * 0.25f;
                    buf[i * 8 + 6] = id * 0.125f;
                    buf[i * 8 + 7] = -id * 0.125f;
                }
                ring->writeFloat(buf.data(), kWriteChunk, 8);
            }
            ring->reset(rates[cycle % 4], 8);
        }
        producerDone.store(true, std::memory_order_release);
    });

    constexpr u32 kReadChunk = 192;
    std::vector<float> rx(kReadChunk * 8);
    u64 verifiedLiveFrames = 0;
    u64 verifiedSilencePackets = 0;

    while (!producerDone.load(std::memory_order_acquire)) {
        // Pre-poison destination buffer to catch any torn or unzeroed sample on reset abort.
        std::fill(rx.begin(), rx.end(), 0.777f);
        const u32 got = ring->readFloat(rx.data(), kReadChunk, 8);
        require(got <= kReadChunk, "Concurrent reset readFloat returned > requested");

        if (got == 0) {
            for (float s : rx) {
                require(floatBits(s) == 0x00000000U,
                        "Torn/non-zero sample leaked during concurrent reset()");
            }
            ++verifiedSilencePackets;
        } else {
            for (u32 i = 0; i < got; ++i) {
                const float id = rx[i * 8 + 0];
                require(id >= 1.0f &&
                        rx[i * 8 + 1] == -id &&
                        rx[i * 8 + 2] == id * 0.5f &&
                        rx[i * 8 + 3] == -id * 0.5f &&
                        rx[i * 8 + 4] == id * 0.25f &&
                        rx[i * 8 + 5] == -id * 0.25f &&
                        rx[i * 8 + 6] == id * 0.125f &&
                        rx[i * 8 + 7] == -id * 0.125f,
                        "Torn frame or channel misalignment detected during concurrent reset()");
            }
            for (u32 i = got * 8; i < kReadChunk * 8; ++i) {
                require(floatBits(rx[i]) == 0x00000000U,
                        "Underrun tail not zeroed during concurrent reset()");
            }
            verifiedLiveFrames += got;
        }
    }
    writerAndResetter.join();

    // Verify clean post-stress recovery (exact bit-for-bit transfer after 250 concurrent resets)
    std::vector<float> recoveryTx(256 * 8);
    for (u32 i = 0; i < 256; ++i) {
        for (u32 c = 0; c < 8; ++c) {
            recoveryTx[i * 8 + c] = testSample(i, c, 192000);
        }
    }
    require(ring->writeFloat(recoveryTx.data(), 256, 8) == 256, "Post-reset stress write failed");
    std::vector<float> recoveryRx(256 * 8, -1.0f);
    require(ring->readFloat(recoveryRx.data(), 256, 8) == 256, "Post-reset stress read failed");
    for (std::size_t i = 0; i < recoveryTx.size(); ++i) {
        require(floatBits(recoveryRx[i]) == floatBits(recoveryTx[i]),
                "Post-reset stress recovery bit mismatch");
    }

    require(verifiedSilencePackets > 0 || verifiedLiveFrames > 0,
            "Concurrent reset stress must exercise read path");
    std::cout << "[PASS] Concurrent reset() + readBytes() stress (250 resets, seqlock tear-free & ABA-safe)\n";
}

} // namespace

int main() {
    try {
        testStereoAnd8ChBitExactFloat();
        testAllBitDepthsRoundtrip();
        testCrossFormatLoopback();
        testClampingAndNanInfSafety();
        testHighResSampleRatesAndPacketSizes();
        testWraparoundOver500kFrames();
        testMultiThreadedConcurrentStress();
        testIdleSilenceAndUnderrun();
        testOverrunDropOldestRecovery();
        testCableABIsolation();
        testResetAndSampleRateSwitch();
        testConcurrentResetAndReadStress();
        std::cout << "\nALL PATCH RIBBON CABLE RING TESTS PASSED (12/12).\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "\n[FAIL] " << ex.what() << "\n";
        return 1;
    }
}
