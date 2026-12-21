#import "AudioGraph.h"

#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>

#include "dsp.hpp"
#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <mach/mach_time.h>
#include <libproc.h>
#include <vector>
#include <unistd.h>

namespace {
using namespace patch_ribbon;

constexpr unsigned blockSize = 256;
constexpr AudioObjectID systemObject = kAudioObjectSystemObject;
static_assert(std::atomic<float>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<unsigned>::is_always_lock_free);
static_assert(std::atomic<std::size_t>::is_always_lock_free);

AudioObjectPropertyAddress address(UInt32 selector, UInt32 scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template<class T>
T property(AudioObjectID object, UInt32 selector, T fallback = {},
           UInt32 scope = kAudioObjectPropertyScopeGlobal) {
    auto key = address(selector, scope);
    T result{};
    UInt32 size = sizeof(result);
    return AudioObjectGetPropertyData(object, &key, 0, nullptr, &size, &result) == noErr
        ? result : fallback;
}

NSString *stringProperty(AudioObjectID object, UInt32 selector) {
    CFStringRef value = property<CFStringRef>(object, selector);
    return value ? CFBridgingRelease(value) : @"";
}

std::vector<AudioObjectID> objectList(AudioObjectID object, UInt32 selector,
                                     UInt32 scope = kAudioObjectPropertyScopeGlobal) {
    auto key = address(selector, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &key, 0, nullptr, &size) != noErr || !size) return {};
    std::vector<AudioObjectID> list(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(object, &key, 0, nullptr, &size, list.data()) != noErr) return {};
    list.resize(size / sizeof(AudioObjectID));
    return list;
}

unsigned channelCount(AudioObjectID device, UInt32 scope) {
    auto key = address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &key, 0, nullptr, &size) != noErr ||
        size < offsetof(AudioBufferList, mBuffers)) return 0;
    auto data = std::make_unique<std::byte[]>(size);
    auto *list = reinterpret_cast<AudioBufferList *>(data.get());
    if (AudioObjectGetPropertyData(device, &key, 0, nullptr, &size, list) != noErr) return 0;
    unsigned count = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) count += list->mBuffers[i].mNumberChannels;
    return count;
}

unsigned nominalRate(AudioObjectID device) {
    Float64 rate = property<Float64>(device, kAudioDevicePropertyNominalSampleRate);
    if (rate <= 0) {
        for (UInt32 scope : {kAudioDevicePropertyScopeOutput, kAudioDevicePropertyScopeInput}) {
            for (auto stream : objectList(device, kAudioDevicePropertyStreams, scope)) {
                auto f = property<AudioStreamBasicDescription>(stream, kAudioStreamPropertyVirtualFormat);
                if (f.mSampleRate > 0) {
                    rate = f.mSampleRate;
                    break;
                }
            }
            if (rate > 0) break;
        }
    }
    return rate > 0 ? static_cast<unsigned>(std::lround(rate)) : 0u;
}

enum class PcmKind : uint8_t {
    Unsupported = 0,
    Float32Native,
    Float32Swap,
    Float64Native,
    Float64Swap,
    Int16,
    Int24Packed,
    Int24In32High,
    Int24In32Low,
    Int32,
};

struct StreamDecoder {
    PcmKind kind = PcmKind::Unsupported;
    bool bigEndian = false;
    unsigned channelsPerBuffer = 0;
    unsigned bytesPerFrame = 0;
    unsigned bytesPerSample = 0;
    unsigned validBits = 32;
};

StreamDecoder classifyVirtualStream(const AudioStreamBasicDescription &f) {
    if (f.mFormatID != kAudioFormatLinearPCM || !f.mChannelsPerFrame || !f.mBytesPerFrame) return {};
    const bool nonInterleaved = (f.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    const unsigned channelsPerBuffer = nonInterleaved ? 1u : f.mChannelsPerFrame;
    if (f.mBytesPerFrame % channelsPerBuffer != 0) return {};
    const unsigned bytesPerSample = f.mBytesPerFrame / channelsPerBuffer;
    const bool isFloat = (f.mFormatFlags & kAudioFormatFlagIsFloat) != 0;
    const bool isSigned = (f.mFormatFlags & kAudioFormatFlagIsSignedInteger) != 0;
    const bool bigEndian = (f.mFormatFlags & kAudioFormatFlagIsBigEndian) != 0;
    const bool alignedHigh = (f.mFormatFlags & kAudioFormatFlagIsAlignedHigh) != 0;

    StreamDecoder d{};
    d.bigEndian = bigEndian;
    d.channelsPerBuffer = channelsPerBuffer;
    d.bytesPerFrame = f.mBytesPerFrame;
    d.bytesPerSample = bytesPerSample;
    d.validBits = f.mBitsPerChannel ? f.mBitsPerChannel : bytesPerSample * 8;

    if (isFloat && bytesPerSample == 4 && d.validBits == 32) {
        d.kind = bigEndian ? PcmKind::Float32Swap : PcmKind::Float32Native;
    } else if (isFloat && bytesPerSample == 8 && d.validBits == 64) {
        d.kind = bigEndian ? PcmKind::Float64Swap : PcmKind::Float64Native;
    } else if (!isFloat && isSigned && bytesPerSample == 2 && d.validBits == 16) {
        d.kind = PcmKind::Int16;
    } else if (!isFloat && isSigned && bytesPerSample == 3 && d.validBits == 24) {
        d.kind = PcmKind::Int24Packed;
    } else if (!isFloat && isSigned && bytesPerSample == 4 && d.validBits == 32) {
        d.kind = PcmKind::Int32;
    } else if (!isFloat && isSigned && bytesPerSample == 4 && d.validBits >= 16 && d.validBits < 32) {
        d.kind = alignedHigh ? PcmKind::Int24In32High : PcmKind::Int24In32Low;
    }
    return d;
}

bool inspectCaptureStreams(AudioObjectID device, UInt32 scope,
                           std::vector<StreamDecoder> &decoders, bool &allFloat32Native) {
    decoders.clear();
    allFloat32Native = true;
    auto streams = objectList(device, kAudioDevicePropertyStreams, scope);
    if (streams.empty()) return false;
    for (auto stream : streams) {
        auto format = property<AudioStreamBasicDescription>(stream, kAudioStreamPropertyVirtualFormat);
        auto decoder = classifyVirtualStream(format);
        if (decoder.kind == PcmKind::Unsupported) return false;
        if (decoder.kind != PcmKind::Float32Native) allFloat32Native = false;
        const bool nonInterleaved = (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
        const unsigned bufferCount = nonInterleaved ? format.mChannelsPerFrame : 1u;
        for (unsigned b = 0; b < bufferCount; ++b) decoders.push_back(decoder);
    }
    return !decoders.empty();
}

struct DecodedChannel {
    const uint8_t *base = nullptr;
    StreamDecoder decoder{};
    unsigned frames = 0;
};

DecodedChannel decodedChannel(const AudioBufferList *buffers,
                              const std::vector<StreamDecoder> &decoders, unsigned number) {
    if (!buffers) return {};
    for (unsigned i = 0; i < buffers->mNumberBuffers; ++i) {
        const auto &buffer = buffers->mBuffers[i];
        if (number < buffer.mNumberChannels) {
            if (!buffer.mData || i >= decoders.size()) return {};
            const auto &dec = decoders[i];
            if (!dec.bytesPerFrame || !dec.bytesPerSample) return {};
            return {
                static_cast<const uint8_t *>(buffer.mData) + number * dec.bytesPerSample,
                dec,
                static_cast<unsigned>(buffer.mDataByteSize / dec.bytesPerFrame)
            };
        }
        number -= buffer.mNumberChannels;
    }
    return {};
}

uint16_t loadU16(const uint8_t *p, bool bigEndian) {
    return bigEndian
        ? static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1])
        : static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t loadU32(const uint8_t *p, bool bigEndian) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return bigEndian ? __builtin_bswap32(v) : v;
}

uint64_t loadU64(const uint8_t *p, bool bigEndian) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return bigEndian ? __builtin_bswap64(v) : v;
}

float decodeSample(const DecodedChannel &ch, unsigned frame) {
    if (!ch.base || frame >= ch.frames) return 0.0f;
    const uint8_t *p = ch.base + static_cast<std::size_t>(frame) * ch.decoder.bytesPerFrame;
    switch (ch.decoder.kind) {
        case PcmKind::Float32Native: {
            float v = 0.0f;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }
        case PcmKind::Float32Swap: {
            uint32_t u = loadU32(p, true);
            float v = 0.0f;
            std::memcpy(&v, &u, sizeof(v));
            return v;
        }
        case PcmKind::Float64Native:
        case PcmKind::Float64Swap: {
            uint64_t u = loadU64(p, ch.decoder.bigEndian);
            double v = 0.0;
            std::memcpy(&v, &u, sizeof(v));
            return static_cast<float>(v);
        }
        case PcmKind::Int16: {
            int16_t s = static_cast<int16_t>(loadU16(p, ch.decoder.bigEndian));
            return static_cast<float>(s) * (1.0f / 32768.0f);
        }
        case PcmKind::Int24Packed: {
            uint32_t u = ch.decoder.bigEndian
                ? ((static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | p[2])
                : (static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16));
            int32_t s = static_cast<int32_t>(u << 8) >> 8;
            return static_cast<float>(static_cast<double>(s) * (1.0 / 8388608.0));
        }
        case PcmKind::Int24In32High: {
            const unsigned padBits = 32u - std::clamp(ch.decoder.validBits, 16u, 31u);
            const uint32_t mask = ~((1u << padBits) - 1u);
            int32_t s = static_cast<int32_t>(loadU32(p, ch.decoder.bigEndian) & mask);
            return static_cast<float>(static_cast<double>(s) * (1.0 / 2147483648.0));
        }
        case PcmKind::Int32: {
            int32_t s = static_cast<int32_t>(loadU32(p, ch.decoder.bigEndian));
            return static_cast<float>(static_cast<double>(s) * (1.0 / 2147483648.0));
        }
        case PcmKind::Int24In32Low: {
            uint32_t u = loadU32(p, ch.decoder.bigEndian);
            const unsigned bits = std::clamp(ch.decoder.validBits, 16u, 31u);
            const unsigned shift = 32u - bits;
            int32_t s = static_cast<int32_t>(u << shift) >> shift;
            const double scale = std::ldexp(1.0, -(static_cast<int>(bits) - 1));
            return static_cast<float>(static_cast<double>(s) * scale);
        }
        case PcmKind::Unsupported:
            return 0.0f;
    }
    return 0.0f;
}

struct EndpointFormatInfo {
    unsigned bitDepth = 32;
    bool isFloat = true;
    NSArray<NSNumber *> *supportedRates = @[];
    NSArray<NSNumber *> *supportedBitDepths = @[];
};

EndpointFormatInfo endpointFormatInfo(AudioObjectID device, UInt32 scope, unsigned activeRate) {
    EndpointFormatInfo info;
    auto streams = objectList(device, kAudioDevicePropertyStreams, scope);
    if (!streams.empty()) {
        auto phys = property<AudioStreamBasicDescription>(streams.front(), kAudioStreamPropertyPhysicalFormat);
        auto virt = property<AudioStreamBasicDescription>(streams.front(), kAudioStreamPropertyVirtualFormat);
        const auto &chosen = (phys.mFormatID == kAudioFormatLinearPCM &&
                              (phys.mBitsPerChannel > 0 || phys.mBytesPerFrame > 0)) ? phys : virt;
        if (chosen.mFormatID == kAudioFormatLinearPCM) {
            unsigned bits = chosen.mBitsPerChannel;
            if (!bits && chosen.mChannelsPerFrame > 0) {
                const bool nonInterleaved = (chosen.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
                const unsigned denom = nonInterleaved ? 1u : chosen.mChannelsPerFrame;
                bits = (chosen.mBytesPerFrame / std::max(denom, 1u)) * 8u;
            }
            if (bits > 0) info.bitDepth = bits;
            info.isFloat = (chosen.mFormatFlags & kAudioFormatFlagIsFloat) != 0;
        }

        auto fmtKey = address(kAudioStreamPropertyAvailablePhysicalFormats);
        UInt32 fmtSize = 0;
        NSMutableSet<NSNumber *> *bitsSet = [NSMutableSet setWithObject:@(info.bitDepth)];
        if (AudioObjectGetPropertyDataSize(streams.front(), &fmtKey, 0, nullptr, &fmtSize) == noErr &&
            fmtSize >= sizeof(AudioStreamRangedDescription)) {
            std::vector<AudioStreamRangedDescription> descs(fmtSize / sizeof(AudioStreamRangedDescription));
            if (AudioObjectGetPropertyData(streams.front(), &fmtKey, 0, nullptr, &fmtSize, descs.data()) == noErr) {
                descs.resize(fmtSize / sizeof(AudioStreamRangedDescription));
                for (const auto &d : descs) {
                    if (d.mFormat.mFormatID == kAudioFormatLinearPCM && d.mFormat.mBitsPerChannel >= 16 &&
                        d.mFormat.mBitsPerChannel <= 64) {
                        [bitsSet addObject:@(d.mFormat.mBitsPerChannel)];
                    }
                }
            }
        }
        info.supportedBitDepths = [bitsSet.allObjects sortedArrayUsingSelector:@selector(compare:)];
    } else {
        info.supportedBitDepths = @[@32];
    }

    NSMutableSet<NSNumber *> *rateSet = [NSMutableSet set];
    if (activeRate > 0) [rateSet addObject:@(activeRate)];
    auto rateKey = address(kAudioDevicePropertyAvailableNominalSampleRates);
    UInt32 rateSize = 0;
    if (AudioObjectGetPropertyDataSize(device, &rateKey, 0, nullptr, &rateSize) == noErr &&
        rateSize >= sizeof(AudioValueRange)) {
        std::vector<AudioValueRange> ranges(rateSize / sizeof(AudioValueRange));
        if (AudioObjectGetPropertyData(device, &rateKey, 0, nullptr, &rateSize, ranges.data()) == noErr) {
            ranges.resize(rateSize / sizeof(AudioValueRange));
            constexpr std::array<unsigned, 6> standardRates{44100, 48000, 88200, 96000, 176400, 192000};
            for (const auto &r : ranges) {
                if (std::abs(r.mMaximum - r.mMinimum) < 1.0 && r.mMinimum >= 8000.0 && r.mMinimum <= 384000.0) {
                    [rateSet addObject:@(static_cast<unsigned>(std::lround(r.mMinimum)))];
                } else {
                    for (unsigned stdRate : standardRates) {
                        if (stdRate + 0.5 >= r.mMinimum && stdRate - 0.5 <= r.mMaximum) {
                            [rateSet addObject:@(stdRate)];
                        }
                    }
                }
            }
        }
    }
    info.supportedRates = [rateSet.allObjects sortedArrayUsingSelector:@selector(compare:)];
    return info;
}

struct Channel {
    float *samples = nullptr;
    unsigned stride = 0;
    unsigned frames = 0;
};
Channel channel(const AudioBufferList *buffers, unsigned number) {
    if (!buffers) return {};
    for (unsigned i = 0; i < buffers->mNumberBuffers; ++i) {
        const auto &buffer = buffers->mBuffers[i];
        if (number < buffer.mNumberChannels) {
            if (!buffer.mData) return {};
            return {static_cast<float *>(buffer.mData) + number, buffer.mNumberChannels,
                    static_cast<unsigned>(buffer.mDataByteSize / sizeof(float) / buffer.mNumberChannels)};
        }
        number -= buffer.mNumberChannels;
    }
    return {};
}

float clean(float value) { return std::isfinite(value) ? value : 0.0f; }

struct Level {
    std::atomic<float> left{0}, right{0}, rmsL{0}, rmsR{0};
    void set(float l, float r, float sumL, float sumR, unsigned n) {
        left.store(l, std::memory_order_relaxed);
        right.store(r, std::memory_order_relaxed);
        rmsL.store(std::sqrt(sumL / n), std::memory_order_relaxed);
        rmsR.store(std::sqrt(sumR / n), std::memory_order_relaxed);
    }
};

struct DownsampleFilter {
    static constexpr unsigned taps = 129;
    // Keep the tail contiguous across callbacks so adjacent outputs can be
    // filtered in parallel, without a wrap or gather on each of the 129 taps.
    static constexpr unsigned tail = 2 * (taps - 1);
    struct State {
        std::array<float, taps> kernel{};
        std::array<float, tail> previous{};
    };
    std::unique_ptr<State> state;

    void configure(unsigned sourceRate, unsigned destinationRate) {
        state.reset();
        if (sourceRate <= destinationRate) return;
        state = std::make_unique<State>();
        auto &kernel = state->kernel;
        const double cutoff = 0.47 * destinationRate / sourceRate;
        double total = 0;
        for (unsigned i = 0; i < taps; ++i) {
            const int offset = static_cast<int>(i) - static_cast<int>(taps / 2);
            const double x = 2 * std::numbers::pi * cutoff * offset;
            const double window = 0.42 - 0.5 * std::cos(2 * std::numbers::pi * i / (taps - 1)) +
                0.08 * std::cos(4 * std::numbers::pi * i / (taps - 1));
            const double coefficient = 2 * cutoff * (offset ? std::sin(x) / x : 1) * window;
            kernel[i] = static_cast<float>(coefficient);
            total += coefficient;
        }
        for (auto &value : kernel) value /= static_cast<float>(total);
    }

    void process(StereoFrame *frames, unsigned count) {
        if (!state) return;
        const auto &kernel = state->kernel;
        std::array<float, tail + 2 * blockSize> history;
        std::memcpy(history.data(), state->previous.data(), tail * sizeof(float));
        const unsigned n = 2 * count;
        std::memcpy(history.data() + tail, frames, n * sizeof(float));
        unsigned j = 0;
#if defined(__aarch64__)
        for (; j + 16 <= n; j += 16) {
            float32x4_t a{}, b{}, c{}, d{};
            for (unsigned i = 0; i < taps; ++i) {
                auto *x = history.data() + tail + j - 2 * i;
                a = vfmaq_n_f32(a, vld1q_f32(x), kernel[i]);
                b = vfmaq_n_f32(b, vld1q_f32(x + 4), kernel[i]);
                c = vfmaq_n_f32(c, vld1q_f32(x + 8), kernel[i]);
                d = vfmaq_n_f32(d, vld1q_f32(x + 12), kernel[i]);
            }
            auto *out = frames + j / 2;
            std::memcpy(out, &a, sizeof(a));
            std::memcpy(out + 2, &b, sizeof(b));
            std::memcpy(out + 4, &c, sizeof(c));
            std::memcpy(out + 6, &d, sizeof(d));
        }
#endif
        for (; j < n; j += 2) {
            StereoFrame filtered{};
            for (unsigned i = 0; i < taps; ++i) {
                filtered.left += history[tail + j - 2 * i] * kernel[i];
                filtered.right += history[tail + j + 1 - 2 * i] * kernel[i];
            }
            frames[j / 2] = filtered;
        }
        std::memcpy(state->previous.data(), history.data() + n, tail * sizeof(float));
    }
};

struct Feed {
    StereoRing ring;
    AdaptiveResampler resampler;
    DownsampleFilter antiAlias;
    std::atomic<unsigned> overruns{0}, underruns{0}, resets{0}, fill{0};
    std::atomic<float> drift{0}, targetGain{0};
    std::atomic<bool> swap{false}, mono{false}, clipped{false}, soloSuppressed{false};
    unsigned srcL = 0, srcR = 1, dstL = 0, dstR = 1;
    float currentGain = 0, rampTarget = 0, rampStep = 0;
    unsigned rampRemaining = 0;
    Level input, output;
    std::atomic<bool> retired{false}, hardSilence{false};
};

using FeedList = std::vector<std::shared_ptr<Feed>>;
constexpr OSStatus pending = 1;
constexpr OSStatus microphoneDenied = 2;
constexpr double stallTimeout = 2.5;
// Healthy opens take well under a second, a slow Bluetooth or USB device a few.
// This only changes what the route reports. An open that returns late still goes
// live, unless a retry has replaced it by then (see reopenDelay).
constexpr double openTimeout = 5;
constexpr unsigned maxBlockedOpens = 2;
double reopenDelay(unsigned attempt) { return std::min(10.0 * (1u << std::min(attempt, 4u)), 120.0); }

#ifdef PATCH_RIBBON_VERIFY
std::atomic<int> liveNodes{0}, opensEntered{0}, opensHeld{0};
dispatch_semaphore_t openGate = dispatch_semaphore_create(0);
#endif

const FeedList emptyFeeds;

struct CallbackUse {
    std::atomic<unsigned> &active;
    explicit CallbackUse(std::atomic<unsigned> &count) : active(count) { active.fetch_add(1); }
    ~CallbackUse() { active.fetch_sub(1); }
};

struct IO {
    AudioObjectID device = kAudioObjectUnknown, tap = kAudioObjectUnknown;
    AudioDeviceIOProcID proc = nullptr;
    AudioUnit unit = nullptr;
    bool aggregate = false, started = false;
    unsigned rate = 0, channels = 0;
    std::shared_ptr<std::atomic<bool>> safeMute;
    std::atomic<const FeedList *> feeds{nullptr};
    std::atomic<unsigned> callbacks{0};
    std::atomic<uint64_t> lastCallback{0};
    std::atomic<OSStatus> result{pending};
    NSTimeInterval requestedAt = NSProcessInfo.processInfo.systemUptime;
    // Main thread only: when this open was last seen waiting for a permission answer,
    // and how many stuck opens of the same device it follows.
    NSTimeInterval promptSeenAt = 0;
    unsigned attempt = 0;
    std::unique_ptr<FeedList> owned;
    std::vector<std::unique_ptr<FeedList>> retiredLists;

    void collect() {
        // A callback enters before loading feeds. Once the old pointer is unpublished,
        // a zero count means no reader still owns it, including a stopped device.
        if (callbacks.load() == 0) retiredLists.clear();
    }

    void publish(const FeedList &list) {
        if (!owned || *owned != list) {
            auto next = std::make_unique<FeedList>(list);
            feeds.store(next.get());
            if (owned) retiredLists.push_back(std::move(owned));
            owned = std::move(next);
        }
        collect();
    }
    std::vector<Channel> outputChannels;
    std::vector<StreamDecoder> inputDecoders;
    bool allFloat32Native = true;
    std::atomic<bool> clipped{false};
    Level output;
#ifdef PATCH_RIBBON_VERIFY
    StereoRing probe;
    std::atomic<unsigned> probeOverruns{0};
    std::atomic<unsigned> probeFrames{0}, clockGaps{0};
    double nextSampleTime = 0;
    bool seenSampleTime = false;
    IO() { liveNodes.fetch_add(1); }
#endif

    OSStatus start(AudioDeviceIOProc callback, UInt32 unusedScope) {
        OSStatus result = AudioDeviceCreateIOProcID(device, callback, this, &proc);
        if (result != noErr) return result;
        const auto count = objectList(device, kAudioDevicePropertyStreams, unusedScope).size();
        if (count) {
            UInt32 size = static_cast<UInt32>(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) +
                                              count * sizeof(UInt32));
            auto data = std::make_unique<std::byte[]>(size);
            auto *usage = reinterpret_cast<AudioHardwareIOProcStreamUsage *>(data.get());
            usage->mIOProc = reinterpret_cast<void *>(proc);
            usage->mNumberStreams = static_cast<UInt32>(count);
            std::fill_n(usage->mStreamIsOn, count, 0);
            auto key = address(kAudioDevicePropertyIOProcStreamUsage, unusedScope);
            result = AudioObjectSetPropertyData(device, &key, 0, nullptr, size, usage);
        }
        if (result == noErr) {
            result = AudioDeviceStart(device, proc);
            started = result == noErr;
        }
        return result;
    }

    bool close() {
        if (unit) {
            if (started) AudioOutputUnitStop(unit);
            AudioUnitUninitialize(unit);
            if (AudioComponentInstanceDispose(unit) != noErr) return false;
            unit = nullptr;
        }
        if (proc) {
            if (started) AudioDeviceStop(device, proc);
            const auto status = AudioDeviceDestroyIOProcID(device, proc);
            if (status != noErr && status != kAudioHardwareBadObjectError && status != kAudioHardwareBadDeviceError) {
                return false;
            }
            proc = nullptr;
        }
        if (aggregate) {
            AudioHardwareDestroyAggregateDevice(device);
            aggregate = false;
        }
        if (tap != kAudioObjectUnknown) {
            AudioHardwareDestroyProcessTap(tap);
            tap = kAudioObjectUnknown;
        }
        return callbacks.load() == 0;
    }

    ~IO() {
        close();
#ifdef PATCH_RIBBON_VERIFY
        liveNodes.fetch_sub(1);
#endif
    }
};

OSStatus capture(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *in,
                 const AudioTimeStamp *, AudioBufferList *, const AudioTimeStamp *, void *context) {
    auto &io = *static_cast<IO *>(context);
    CallbackUse use(io.callbacks);
    io.lastCallback.store(mach_continuous_time(), std::memory_order_relaxed);
    auto *list = io.feeds.load();
    if (!list) return noErr;
    std::array<StereoFrame, blockSize> samples;
    for (const auto &feed : *list) {
        if (feed->retired.load(std::memory_order_relaxed)) continue;
        float peakL = 0, peakR = 0, sumL = 0, sumR = 0;
        unsigned frames = 0;
        if (io.allFloat32Native) {
            auto left = channel(in, feed->srcL);
            auto right = channel(in, feed->srcR);
            frames = std::min(left.frames, right.frames);
            for (unsigned offset = 0; offset < frames; offset += blockSize) {
                const unsigned count = std::min(blockSize, frames - offset);
                for (unsigned n = 0; n < count; ++n) {
                    const float l = clean(left.samples[(offset + n) * left.stride]);
                    const float r = clean(right.samples[(offset + n) * right.stride]);
                    samples[n] = {l, r};
                    peakL = std::max(peakL, std::abs(l));
                    peakR = std::max(peakR, std::abs(r));
                    sumL += l * l;
                    sumR += r * r;
                }
                feed->antiAlias.process(samples.data(), count);
                feed->ring.push(samples.data(), count, feed->overruns);
            }
        } else {
            auto left = decodedChannel(in, io.inputDecoders, feed->srcL);
            auto right = decodedChannel(in, io.inputDecoders, feed->srcR);
            frames = std::min(left.frames, right.frames);
            for (unsigned offset = 0; offset < frames; offset += blockSize) {
                const unsigned count = std::min(blockSize, frames - offset);
                for (unsigned n = 0; n < count; ++n) {
                    const float l = clean(decodeSample(left, offset + n));
                    const float r = clean(decodeSample(right, offset + n));
                    samples[n] = {l, r};
                    peakL = std::max(peakL, std::abs(l));
                    peakR = std::max(peakR, std::abs(r));
                    sumL += l * l;
                    sumR += r * r;
                }
                feed->antiAlias.process(samples.data(), count);
                feed->ring.push(samples.data(), count, feed->overruns);
            }
        }
        feed->input.set(peakL, peakR, sumL, sumR, std::max(frames, 1u));
    }
    return noErr;
}

float limited(float value) {
    constexpr float knee = 0.85f;
    float magnitude = std::abs(value);
    if (magnitude <= knee) return value;
    float excess = magnitude - knee;
    return std::copysign(knee + (1 - knee) * excess / (excess + (1 - knee)), value);
}

OSStatus render(AudioObjectID, [[maybe_unused]] const AudioTimeStamp *time, const AudioBufferList *,
                const AudioTimeStamp *, AudioBufferList *out, const AudioTimeStamp *, void *context) {
    auto &io = *static_cast<IO *>(context);
    CallbackUse use(io.callbacks);
    io.lastCallback.store(mach_continuous_time(), std::memory_order_relaxed);
    if (!out) return noErr;
    for (unsigned i = 0; i < out->mNumberBuffers; ++i) {
        auto &buffer = out->mBuffers[i];
        if (buffer.mData) std::memset(buffer.mData, 0, buffer.mDataByteSize);
    }

    for (unsigned i = 0; i < io.channels; ++i) io.outputChannels[i] = channel(out, i);
    std::array<StereoFrame, blockSize> samples;
    const bool muted = io.safeMute->load(std::memory_order_relaxed);
    auto *list = io.feeds.load();
    for (const auto &feed : list ? *list : emptyFeeds) {
        if (feed->retired.load(std::memory_order_relaxed)) continue;
        const bool gated = feed->hardSilence.load();
        if (gated) {
            feed->currentGain = feed->rampTarget = 0;
            feed->rampRemaining = 0;
            feed->output.set(0, 0, 0, 0, 1);
        }
        auto left = io.outputChannels[feed->dstL];
        auto right = io.outputChannels[feed->dstR];
        const unsigned frames = std::min(left.frames, right.frames);
        const bool swap = feed->swap.load(std::memory_order_relaxed);
        const bool mono = feed->mono.load(std::memory_order_relaxed);
        const float target = muted || gated ? 0.0f : feed->targetGain.load(std::memory_order_relaxed);
        if (target != feed->rampTarget) {
            feed->rampTarget = target;
            feed->rampRemaining = std::max(1u, static_cast<unsigned>(0.015 * io.rate));
            feed->rampStep = (target - feed->currentGain) / feed->rampRemaining;
        }
        float peakL = 0, peakR = 0, sumL = 0, sumR = 0;
        for (unsigned offset = 0; offset < frames; offset += blockSize) {
            const unsigned count = std::min(blockSize, frames - offset);
            const bool closed = !feed->rampRemaining && feed->currentGain == 0;
            auto pull = feed->resampler.pull(feed->ring, closed ? nullptr : samples.data(),
                                             count, feed->underruns, feed->resets);
            feed->fill.store(static_cast<unsigned>(pull.measuredFill), std::memory_order_relaxed);
            feed->drift.store(static_cast<float>(pull.currentTrimPpm), std::memory_order_relaxed);
            if (closed) continue;
            for (unsigned n = 0; n < count; ++n) {
                if (feed->rampRemaining) {
                    feed->currentGain += feed->rampStep;
                    if (--feed->rampRemaining == 0) feed->currentGain = feed->rampTarget;
                }
                auto [l, r] = samples[n];
                if (swap) std::swap(l, r);
                if (mono) l = r = 0.5f * (l + r);
                l *= feed->currentGain;
                r *= feed->currentGain;
                if (feed->dstL == feed->dstR) {
                    left.samples[(offset + n) * left.stride] += (l + r) * 0.5f;
                } else {
                    left.samples[(offset + n) * left.stride] += l;
                    right.samples[(offset + n) * right.stride] += r;
                }
                peakL = std::max(peakL, std::abs(l));
                peakR = std::max(peakR, std::abs(r));
                sumL += l * l;
                sumR += r * r;
            }
        }
        if (std::max(peakL, peakR) > 1) feed->clipped.store(true, std::memory_order_relaxed);
        feed->output.set(peakL, peakR, sumL, sumR, std::max(frames, 1u));
    }

    float peak[2]{}, sum[2]{};
    unsigned count[2]{};
    bool clipped = false;
    for (unsigned ch = 0; ch < io.channels; ++ch) {
        const auto dest = io.outputChannels[ch];
        float p = 0, s = 0;
        for (unsigned n = 0; n < dest.frames; ++n) {
            auto &value = dest.samples[n * dest.stride];
            clipped |= std::abs(value) > 1;
            value = limited(value);
            p = std::max(p, std::abs(value));
            s += value * value;
        }
        unsigned side = ch % 2;
        peak[side] = std::max(peak[side], p);
        sum[side] += s;
        count[side] += dest.frames;
    }
#ifdef PATCH_RIBBON_VERIFY
    if (io.channels >= 2) {
        const auto left = io.outputChannels[0], right = io.outputChannels[1];
        const unsigned frames = std::min(left.frames, right.frames);
        if (time && (time->mFlags & kAudioTimeStampSampleTimeValid)) {
            if (io.seenSampleTime && std::abs(time->mSampleTime - io.nextSampleTime) >= 1) {
                io.clockGaps.fetch_add(1, std::memory_order_relaxed);
            }
            io.nextSampleTime = time->mSampleTime + frames;
            io.seenSampleTime = true;
        }
        for (unsigned offset = 0; offset < frames; offset += blockSize) {
            unsigned count = std::min(blockSize, frames - offset);
            for (unsigned n = 0; n < count; ++n) {
                samples[n] = {left.samples[(offset + n) * left.stride], right.samples[(offset + n) * right.stride]};
            }
            io.probe.push(samples.data(), count, io.probeOverruns);
            io.probeFrames.fetch_add(count, std::memory_order_relaxed);
        }
    }
#endif
    if (clipped) io.clipped.store(true, std::memory_order_relaxed);
    io.output.set(peak[0], peak[1], sum[0] / std::max(count[0], 1u),
                  sum[1] / std::max(count[1], 1u), 1);
    return noErr;
}

OSStatus renderOutput(void *context, AudioUnitRenderActionFlags *, const AudioTimeStamp *time,
                      UInt32, UInt32, AudioBufferList *out) {
    return render(0, time, nullptr, nullptr, out, time, context);
}

OSStatus startOutput(IO &io) {
    AudioComponentDescription description{
        kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0,
    };
    auto component = AudioComponentFindNext(nullptr, &description);
    if (!component) return kAudioHardwareUnsupportedOperationError;
    UInt32 disabled = 0, enabled = 1;
    AURenderCallbackStruct callback{renderOutput, &io};
    AudioStreamBasicDescription format{};
    format.mSampleRate = io.rate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = static_cast<UInt32>(kAudioFormatFlagsNativeFloatPacked) | kAudioFormatFlagIsNonInterleaved;
    format.mBytesPerPacket = format.mBytesPerFrame = sizeof(float);
    format.mFramesPerPacket = 1;
    format.mChannelsPerFrame = io.channels;
    format.mBitsPerChannel = 32;
    UInt32 deviceFrames = property<UInt32>(io.device, kAudioDevicePropertyBufferFrameSize, 512);
    UInt32 maxFramesPerSlice = std::max<UInt32>(4096u, deviceFrames * 2u);
    OSStatus status = AudioComponentInstanceNew(component, &io.unit);
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioOutputUnitProperty_EnableIO,
        kAudioUnitScope_Input, 1, &disabled, sizeof(disabled));
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioOutputUnitProperty_EnableIO,
        kAudioUnitScope_Output, 0, &enabled, sizeof(enabled));
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioOutputUnitProperty_CurrentDevice,
        kAudioUnitScope_Global, 0, &io.device, sizeof(io.device));
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioUnitProperty_StreamFormat,
        kAudioUnitScope_Input, 0, &format, sizeof(format));
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioUnitProperty_MaximumFramesPerSlice,
        kAudioUnitScope_Global, 0, &maxFramesPerSlice, sizeof(maxFramesPerSlice));
    if (status == noErr) status = AudioUnitSetProperty(io.unit, kAudioUnitProperty_SetRenderCallback,
        kAudioUnitScope_Input, 0, &callback, sizeof(callback));
    if (status == noErr) status = AudioUnitInitialize(io.unit);
    if (status == noErr) status = AudioOutputUnitStart(io.unit);
    io.started = status == noErr;
    return status;
}

OSStatus configureTap(IO &io, NSArray<NSNumber *> *processes, bool system) {
    CATapDescription *description = system
        ? [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:processes]
        : [[CATapDescription alloc] initStereoMixdownOfProcesses:processes];
    description.name = @"Patch Ribbon Capture";
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;

    OSStatus error = AudioHardwareCreateProcessTap(description, &io.tap);
    if (error != noErr) return error;

    NSString *tapUID = stringProperty(io.tap, kAudioTapPropertyUID);
    if (!tapUID.length) return kAudioHardwareBadObjectError;
    NSDictionary *config = @{
        @kAudioAggregateDeviceNameKey: @"Patch Ribbon Capture",
        @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
        @kAudioAggregateDeviceIsPrivateKey: @YES,
        @kAudioAggregateDeviceTapAutoStartKey: @YES,
        @kAudioAggregateDeviceTapListKey: @[@{
            @kAudioSubTapUIDKey: tapUID,
            @kAudioSubTapDriftCompensationKey: @YES,
        }],
    };
    error = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)config, &io.device);
    io.aggregate = error == noErr;
    return error;
}

NSString *sourceKey(NSDictionary *route) {
    NSString *kind = route[@"sourceKind"];
    if ([kind isEqualToString:@"capture"]) return [@"input:" stringByAppendingString:route[@"sourceEndpointId"]];
    if ([kind isEqualToString:@"system"]) return @"system";
    NSString *identity = route[@"sourceIdentityKey"];
    if (identity.length) return [@"app:" stringByAppendingString:identity];
    return [NSString stringWithFormat:@"pid:%@", route[@"sourcePid"]];
}

NSString *enclosingApplication(pid_t pid) {
    char path[PROC_PIDPATHINFO_MAXSIZE]{};
    if (proc_pidpath(pid, path, sizeof(path)) <= 0) return @"";
    NSString *executable = [NSString stringWithUTF8String:path];
    NSRange enclosing = [executable rangeOfString:@".app/Contents/"];
    return enclosing.location != NSNotFound ? [executable substringToIndex:enclosing.location + 4] : @"";
}

NSString *identityForProcess(AudioObjectID process, pid_t pid, NSString *application) {
    if (application.length) {
        NSString *bundle = [NSBundle bundleWithPath:application].bundleIdentifier;
        if (bundle.length) return bundle;
    }
    NSString *bundle = stringProperty(process, kAudioProcessPropertyBundleID);
    if (bundle.length) return bundle;
    struct proc_bsdinfo info{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info)) return @"";
    return [NSString stringWithFormat:@"live-pid:%d:%llu:%llu", pid, info.pbi_start_tvsec, info.pbi_start_tvusec];
}

AudioObjectID ownProcessObject() {
    pid_t pid = getpid();
    auto key = address(kAudioHardwarePropertyTranslatePIDToProcessObject);
    AudioObjectID object = kAudioObjectUnknown;
    UInt32 size = sizeof(object);
    if (AudioObjectGetPropertyData(systemObject, &key, sizeof(pid), &pid, &size, &object) != noErr ||
        object == kAudioObjectUnknown || property<pid_t>(object, kAudioProcessPropertyPID) != pid) {
        return kAudioObjectUnknown;
    }
    return object;
}

NSDictionary *tapProcessIndex() {
    NSMutableDictionary<NSString *, NSMutableArray *> *index = [NSMutableDictionary dictionary];
    for (auto object : objectList(systemObject, kAudioHardwarePropertyProcessObjectList)) {
        pid_t pid = property<pid_t>(object, kAudioProcessPropertyPID);
        if (pid <= 0 || pid == getpid()) continue;
        NSString *identity = identityForProcess(object, pid, enclosingApplication(pid));
        if (identity.length) {
            NSString *key = [@"app:" stringByAppendingString:identity];
            if (!index[key]) index[key] = [NSMutableArray array];
            [index[key] addObject:@(object)];
        }
#ifdef PATCH_RIBBON_VERIFY
        NSString *pidKey = [NSString stringWithFormat:@"pid:%d", pid];
        if (!index[pidKey]) index[pidKey] = [NSMutableArray array];
        [index[pidKey] addObject:@(object)];
#endif
    }
    for (NSMutableArray *objects in index.allValues) [objects sortUsingSelector:@selector(compare:)];
    return index;
}

NSArray<NSString *> *aggregateMembers(AudioObjectID device) {
    if (property<UInt32>(device, kAudioDevicePropertyTransportType) != kAudioDeviceTransportTypeAggregate) return @[];
    CFArrayRef list = property<CFArrayRef>(device, kAudioAggregateDevicePropertyFullSubDeviceList);
    NSArray *members = list ? CFBridgingRelease(list) : @[];
    return [members filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(id member, NSDictionary *) {
        return [member isKindOfClass:NSString.class];
    }]];
}

NSDictionary *routeError(NSString *state, NSString *reason) {
    return @{@"state": state, @"reason": reason};
}
#ifdef PATCH_RIBBON_VERIFY
double filterResponse(unsigned input, unsigned output, double frequency) {
    DownsampleFilter filter;
    filter.configure(input, output);
    double sum = 0;
    std::array<StereoFrame, blockSize> samples;
    for (unsigned i = 0; i < 10000; i += 127) {
        auto count = std::min(127u, 10000 - i);
        for (unsigned j = 0; j < count; ++j) {
            auto wave = static_cast<float>(std::sin(2 * std::numbers::pi * frequency * (i + j) / input));
            samples[j] = {wave, wave};
        }
        filter.process(samples.data(), count);
        for (unsigned j = 0; j < count; ++j) {
            if (i + j >= 1000) sum += samples[j].left * samples[j].left;
        }
    }
    return 20 * std::log10(std::sqrt(2 * sum / 9000));
}

bool verifyCallbackMix() {
    if (std::abs(filterResponse(96000, 48000, 20000)) > 0.6 ||
        filterResponse(96000, 48000, 30000) > -65 ||
        filterResponse(48000, 44100, 23800) > -55 ||
        filterResponse(192000, 48000, 40000) > -60 ||
        std::abs(filterResponse(192000, 44100, 18000)) > 0.5 ||
        filterResponse(192000, 44100, 26100) > -65) return false;
    constexpr unsigned frames = 128;
    auto a = std::make_shared<Feed>(), b = std::make_shared<Feed>(), c = std::make_shared<Feed>();
    auto &first = *a, &second = *b, &split = *c;
    first.srcL = 1; first.srcR = 2; first.dstL = 2; first.dstR = 3;
    second.srcL = 0; second.srcR = 3; second.dstL = 2; second.dstR = 3;
    split.srcL = 1; split.srcR = 2; split.dstL = 0; split.dstR = 1;
    for (Feed *feed : {&first, &second, &split}) {
        feed->resampler.configure(48000, 48000);
        feed->targetGain.store(1);
    }
    auto muted = std::make_shared<std::atomic<bool>>(false);
    IO source, destination, branch;
    source.publish({a, b, c});
    destination.publish({a, b});
    branch.publish({c});
    for (IO *io : {&destination, &branch}) {
        io->rate = 48000;
        io->channels = 4;
        io->safeMute = muted;
        io->outputChannels.resize(4);
    }
    std::array<float, frames * 4> input, summed, splitOut;
    for (unsigned n = 0; n < frames; ++n) {
        input[n * 4] = 0.30f;
        input[n * 4 + 1] = 0.20f;
        input[n * 4 + 2] = -0.20f;
        input[n * 4 + 3] = -0.10f;
    }
    constexpr UInt32 bytes = sizeof(input);
    AudioBufferList in{1, {{4, bytes, input.data()}}};
    AudioBufferList out{1, {{4, bytes, summed.data()}}};
    AudioBufferList fork{1, {{4, bytes, splitOut.data()}}};
    auto tick = [&] {
        capture(0, nullptr, &in, nullptr, nullptr, nullptr, &source);
        render(0, nullptr, nullptr, nullptr, &out, nullptr, &destination);
        render(0, nullptr, nullptr, nullptr, &fork, nullptr, &branch);
    };
    for (unsigned i = 0; i < 32; ++i) tick();
    const auto near = [](float value, float expected) { return std::abs(value - expected) < 0.002; };
    if (!near(summed[0], 0) || !near(summed[1], 0) || !near(summed[2], 0.50f) ||
        !near(summed[3], -0.30f) || !near(splitOut[0], 0.20f) || !near(splitOut[1], -0.20f)) return false;

    // Verify 16-bit, 24-bit packed, and 32-bit integer capture decoding + 192 kHz -> 44.1 kHz resampling.
    {
        auto hiFeed = std::make_shared<Feed>();
        hiFeed->resampler.configure(192000, 44100, 3072);
        hiFeed->antiAlias.configure(192000, 44100);
        hiFeed->targetGain.store(1.0f);
        IO hiSrc, hiDst;
        hiSrc.rate = 192000;
        hiSrc.channels = 2;
        hiSrc.allFloat32Native = false;
        hiSrc.inputDecoders = {{PcmKind::Int24Packed, false, 2, 6, 3, 24}};
        hiSrc.publish({hiFeed});
        hiDst.rate = 44100;
        hiDst.channels = 2;
        hiDst.safeMute = std::make_shared<std::atomic<bool>>(false);
        hiDst.outputChannels.resize(2);
        hiDst.publish({hiFeed});

        constexpr unsigned srcBlock = 1024, dstBlock = 235;
        std::vector<uint8_t> packed24(srcBlock * 6);
        const int32_t pos24 = static_cast<int32_t>(std::lround(0.25 * 8388608.0));
        const int32_t neg24 = static_cast<int32_t>(std::lround(-0.125 * 8388608.0));
        for (unsigned n = 0; n < srcBlock; ++n) {
            uint32_t uL = static_cast<uint32_t>(pos24) & 0xFFFFFFu;
            uint32_t uR = static_cast<uint32_t>(neg24) & 0xFFFFFFu;
            packed24[n * 6 + 0] = static_cast<uint8_t>(uL & 0xFF);
            packed24[n * 6 + 1] = static_cast<uint8_t>((uL >> 8) & 0xFF);
            packed24[n * 6 + 2] = static_cast<uint8_t>((uL >> 16) & 0xFF);
            packed24[n * 6 + 3] = static_cast<uint8_t>(uR & 0xFF);
            packed24[n * 6 + 4] = static_cast<uint8_t>((uR >> 8) & 0xFF);
            packed24[n * 6 + 5] = static_cast<uint8_t>((uR >> 16) & 0xFF);
        }
        std::vector<float> out44(dstBlock * 2, 0.0f);
        AudioBufferList in24{1, {{2, static_cast<UInt32>(packed24.size()), packed24.data()}}};
        AudioBufferList out44Buf{1, {{2, static_cast<UInt32>(out44.size() * sizeof(float)), out44.data()}}};
        for (unsigned p = 0; p < 3; ++p) capture(0, nullptr, &in24, nullptr, nullptr, nullptr, &hiSrc);
        for (unsigned i = 0; i < 24; ++i) {
            capture(0, nullptr, &in24, nullptr, nullptr, nullptr, &hiSrc);
            render(0, nullptr, nullptr, nullptr, &out44Buf, nullptr, &hiDst);
        }
        if (hiFeed->overruns.load() || hiFeed->underruns.load() || hiFeed->resets.load()) return false;
        if (std::abs(out44[200] - 0.25f) > 0.005f || std::abs(out44[201] - (-0.125f)) > 0.005f) return false;

        // Verify Int24In32High masks off dirty low 8 padding bits.
        uint32_t dirtyHigh24 = (static_cast<uint32_t>(pos24) << 8) | 0xFFu;
        AudioBufferList dirtyBuf{1, {{1, sizeof(dirtyHigh24), &dirtyHigh24}}};
        std::vector<StreamDecoder> highDec{{PcmKind::Int24In32High, false, 1, 4, 4, 24}};
        float decodedHigh24 = decodeSample(decodedChannel(&dirtyBuf, highDec, 0), 0);
        if (std::abs(decodedHigh24 - 0.25f) > 1e-6f) return false;
    }

    muted->store(true);
    for (unsigned i = 0; i < 8; ++i) tick();
    return std::all_of(summed.begin(), summed.end(), [](float sample) { return sample == 0; }) &&
        std::all_of(splitOut.begin(), splitOut.end(), [](float sample) { return sample == 0; });
}
#endif
std::string utf8(NSString *value) { return value.UTF8String ?: ""; }

struct Binding {
    std::shared_ptr<IO> source, output;
    std::shared_ptr<Feed> feed;
    bool capture = false, allowed = false;
};

struct CaptureDrain {
    std::shared_ptr<IO> output;
    double tailSeconds;
};

using Nodes = std::unordered_map<std::string, std::shared_ptr<IO>>;
using Bindings = std::unordered_map<std::string, Binding>;

NSString *deviceKey(NSDictionary *endpoint, UInt32 scope) {
    AudioObjectID object = [endpoint[@"object"] unsignedIntValue];
    NSMutableString *key = [NSMutableString stringWithFormat:@"%@:%@:%@:%@:%@", endpoint[@"id"],
                            endpoint[@"object"], endpoint[@"sampleRate"], endpoint[@"channels"],
                            endpoint[@"bitDepth"] ?: @32];
    for (auto stream : objectList(object, kAudioDevicePropertyStreams, scope)) {
        auto f = property<AudioStreamBasicDescription>(stream, kAudioStreamPropertyVirtualFormat);
        auto pf = property<AudioStreamBasicDescription>(stream, kAudioStreamPropertyPhysicalFormat);
        [key appendFormat:@":%u/%u/%u/%u/%u/%u/%u/%u/%u/%u",
            stream, f.mFormatID, f.mFormatFlags, f.mBitsPerChannel, f.mChannelsPerFrame, f.mBytesPerFrame,
            static_cast<unsigned>(std::lround(f.mSampleRate)),
            pf.mFormatFlags, pf.mBitsPerChannel, pf.mBytesPerFrame];
    }
    return key;
}

// Includes time asleep. Stall checks also use _stallsCountFrom, which does not.
double callbackAge(const IO &io) {
    const uint64_t last = io.lastCallback.load(std::memory_order_relaxed);
    if (!last) return NSProcessInfo.processInfo.systemUptime - io.requestedAt;
    static const auto scale = [] {
        mach_timebase_info_data_t timebase{};
        mach_timebase_info(&timebase);
        return static_cast<double>(timebase.numer) / timebase.denom / 1e9;
    }();
    return static_cast<double>(mach_continuous_time() - last) * scale;
}

// macOS asks for the microphone when any device with inputs is opened, playback
// included, and blocks the open until someone answers.
bool awaitingMicrophonePrompt(NSDictionary *endpoint) {
    return endpoint &&
        [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] == AVAuthorizationStatusNotDetermined &&
        !objectList([endpoint[@"object"] unsignedIntValue], kAudioDevicePropertyStreams, kAudioDevicePropertyScopeInput).empty();
}

bool openStuck(const IO &io) {
    return io.result.load() == pending &&
        (io.attempt || NSProcessInfo.processInfo.systemUptime - io.requestedAt > openTimeout);
}

// Waiting for a permission answer is not the device's fault, and the open needs a
// moment to return after the answer. Its timeouts count from the answer.
double openOverdue(const IO &io, NSTimeInterval now) { return now - std::max(io.requestedAt, io.promptSeenAt); }
} // namespace

@implementation PRAudioGraph {
    std::shared_ptr<std::atomic<bool>> _safeMute;
    Nodes _sources, _outputs, _outputNodes;
    Bindings _bindings;
    NSMutableDictionary<NSString *, NSDictionary *> *_statuses;
    std::vector<CaptureDrain> _drainingCaptureOutputs;
    NSTimeInterval _captureBarrierUntil, _stallsCountFrom;
    std::vector<std::pair<std::weak_ptr<IO>, AudioObjectID>> _opening;
    NSArray<NSDictionary *> *_lastInputs, *_lastOutputs;
}

- (instancetype)init {
    if ((self = [super init])) {
        _safeMute = std::make_shared<std::atomic<bool>>(true);
        _statuses = [NSMutableDictionary dictionary];
        NSNotificationCenter *power = NSWorkspace.sharedWorkspace.notificationCenter;
        [power addObserver:self selector:@selector(willSleep) name:NSWorkspaceWillSleepNotification object:nil];
        [power addObserver:self selector:@selector(didWake) name:NSWorkspaceDidWakeNotification object:nil];
    }
    return self;
}

// Core Audio stops devices before the Mac sleeps and during its brief background
// wakes. Hold stall detection until the real wake, then give every stream a fresh
// timeout to resume. The hold ends by itself after 60 awake seconds.
- (void)willSleep { _stallsCountFrom = NSProcessInfo.processInfo.systemUptime + 60; }
- (void)didWake { _stallsCountFrom = NSProcessInfo.processInfo.systemUptime; }

// Device object numbers do not survive a Core Audio restart, so nothing
// remembered about the old ones may be matched against the new ones.
- (void)setSuspended:(BOOL)suspended {
    _suspended = suspended;
    if (!suspended) return;
    _opening.clear();
    _lastInputs = _lastOutputs = nil;
}

// Opens of this device that Core Audio has not returned from, whichever route,
// retry or edit started them. Each one holds a thread until it returns.
- (unsigned)blockedOpensOn:(AudioObjectID)device {
    unsigned blocked = 0;
    for (const auto &[open, object] : _opening) {
        const auto io = open.lock();
        blocked += object == device && io && io->result.load() == pending;
    }
    return blocked;
}

- (void)dealloc {
    _safeMute->store(true);
}
- (BOOL)isSafeMuted { return _safeMute->load(std::memory_order_relaxed); }
- (void)setSafeMuted:(BOOL)value { _safeMute->store(value, std::memory_order_relaxed); }

- (NSArray<NSDictionary *> *)endpointsForInput:(BOOL)input {
    auto selector = input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice;
    auto scope = input ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput;
    auto defaultDevice = property<AudioObjectID>(systemObject, selector);
    NSMutableArray *endpoints = [NSMutableArray array];
    std::erase_if(_opening, [](const auto &entry) {
        auto io = entry.first.lock();
        return !io || io->result.load() != pending;
    });
    for (auto object : objectList(systemObject, kAudioHardwarePropertyDevices)) {
        // Until a device open returns, asking for its channels or buffer size blocks this
        // thread too. A permission prompt or a hung driver can hold an open for minutes.
        auto transport = property<UInt32>(object, kAudioDevicePropertyTransportType);
        if (transport == kAudioDeviceTransportTypeAggregate &&
            [stringProperty(object, kAudioObjectPropertyName) isEqual:@"Patch Ribbon Capture"]) continue;
        if (std::any_of(_opening.begin(), _opening.end(), [&](const auto &entry) { return entry.second == object; })) {
            for (NSDictionary *known in input ? _lastInputs : _lastOutputs)
                if ([known[@"object"] unsignedIntValue] == object) [endpoints addObject:known];
            continue;
        }
        unsigned channels = channelCount(object, scope);
        if (!channels || property<UInt32>(object, kAudioDevicePropertyIsHidden)) continue;
        NSString *uid = stringProperty(object, kAudioDevicePropertyDeviceUID);
        NSString *name = stringProperty(object, kAudioObjectPropertyName);
        if (!uid.length) continue;
        unsigned rate = nominalRate(object);
        auto fmt = endpointFormatInfo(object, scope, rate);
        BOOL isPatchRibbonCable = [uid hasPrefix:@"com.patchribbon.cable."] ||
            [name localizedCaseInsensitiveContainsString:@"Patch Ribbon Cable"];
        [endpoints addObject:@{
            @"id": uid, @"name": name,
            @"channels": @(channels), @"sampleRate": @(rate),
            @"bitDepth": @(fmt.bitDepth), @"isFloat": @(fmt.isFloat),
            @"sampleFormat": fmt.isFloat ? @"float" : @"int",
            @"supportedSampleRates": fmt.supportedRates, @"supportedBitDepths": fmt.supportedBitDepths,
            @"isDefault": @(object == defaultDevice),
            @"isPatchRibbonCable": @(isPatchRibbonCable),
            @"isVirtual": @(isPatchRibbonCable ||
                            transport == kAudioDeviceTransportTypeVirtual ||
                            transport == kAudioDeviceTransportTypeAggregate),
            @"object": @(object), @"members": aggregateMembers(object),
            @"bufferFrames": @(property<UInt32>(object, kAudioDevicePropertyBufferFrameSize)),
        }];
    }
    if (input) _lastInputs = endpoints;
    else _lastOutputs = endpoints;
    return endpoints;
}

- (NSArray<NSDictionary *> *)applications {
    NSMutableDictionary<NSString *, NSMutableDictionary *> *apps = [NSMutableDictionary dictionary];
    for (auto object : objectList(systemObject, kAudioHardwarePropertyProcessObjectList)) {
        pid_t pid = property<pid_t>(object, kAudioProcessPropertyPID);
        if (pid <= 0 || pid == getpid()) continue;
        BOOL active = property<UInt32>(object, kAudioProcessPropertyIsRunningOutput) != 0;
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (!active && (!app || app.activationPolicy != NSApplicationActivationPolicyRegular)) continue;
        NSString *path = enclosingApplication(pid);
        NSString *identity = identityForProcess(object, pid, path);
        if (!identity.length) continue;
        auto devices = objectList(object, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput);
        auto device = devices.empty() ? kAudioObjectUnknown : devices.front();
        NSString *outputName = device == kAudioObjectUnknown ? @"Output unknown" : stringProperty(device, kAudioObjectPropertyName);
        if (!path.length) path = app.bundleURL.path ?: @"";
        NSString *name = [path.lastPathComponent stringByDeletingPathExtension];
        if (!name.length) name = app.localizedName;
        if ([identity isEqual:@"com.apple.WebKit.GPU"]) name = @"Shared WebKit audio";
        NSString *exe = app.executableURL.lastPathComponent ?: identity;
        NSMutableDictionary *entry = apps[identity];
        if (!entry || (active && ![entry[@"active"] boolValue])) {
            auto count = [entry[@"streamCount"] integerValue];
            entry = [@{
                @"pid": @(pid), @"identityKey": identity, @"exe": exe, @"exePath": path,
                @"name": name ?: exe, @"active": @(active), @"muted": @NO,
                @"endpoint": outputName,
                @"endpointId": stringProperty(device, kAudioDevicePropertyDeviceUID),
                @"streamCount": @(count + 1),
            } mutableCopy];
            apps[identity] = entry;
        } else {
            entry[@"streamCount"] = @([entry[@"streamCount"] integerValue] + 1);
        }
    }
    return [apps.allValues sortedArrayUsingDescriptors:@[
        [NSSortDescriptor sortDescriptorWithKey:@"name" ascending:YES selector:@selector(localizedStandardCompare:)],
        [NSSortDescriptor sortDescriptorWithKey:@"identityKey" ascending:YES],
    ]];
}

- (void)beginIO:(const std::shared_ptr<IO> &)io endpoint:(NSDictionary *)endpoint
        processes:(NSArray<NSNumber *> *)processes system:(BOOL)system output:(BOOL)output {
    auto held = io;
    if (endpoint) {
        io->device = [endpoint[@"object"] unsignedIntValue];
        if (_asyncSetup) _opening.push_back({io, io->device});
    }
    auto open = ^{
        @autoreleasepool {
#ifdef PATCH_RIBBON_VERIFY
            if (output) {
                opensEntered.fetch_add(1);
                if (opensHeld.fetch_sub(1) > 0) dispatch_semaphore_wait(openGate, DISPATCH_TIME_FOREVER);
            }
#endif
            OSStatus status = noErr;
            if (endpoint) {
                if (!output) {
                    AVAuthorizationStatus permission = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
                    if (permission == AVAuthorizationStatusDenied || permission == AVAuthorizationStatusRestricted) {
                        status = microphoneDenied;
                    }
                }
            } else {
                status = configureTap(*held, processes, system);
            }
            if (status == noErr) {
                held->rate = nominalRate(held->device);
                auto scope = output ? kAudioDevicePropertyScopeOutput : kAudioDevicePropertyScopeInput;
                held->channels = channelCount(held->device, scope);
                if (!held->rate || !held->channels ||
                    (!output && !inspectCaptureStreams(held->device, scope, held->inputDecoders, held->allFloat32Native))) {
                    status = kAudioHardwareUnsupportedOperationError;
                } else if (output) {
                    held->outputChannels.resize(held->channels);
                    status = startOutput(*held);
                } else {
                    status = held->start(capture, kAudioDevicePropertyScopeOutput);
                }
            }
            held->result.store(status);
        }
    };
    if (_asyncSetup) dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), open);
    else open();
}

- (std::shared_ptr<IO>)nodeForKey:(NSString *)identifier old:(Nodes &)old ready:(Nodes &)next
                       endpoint:(NSDictionary *)endpoint processes:(NSArray<NSNumber *> *)processes
                         system:(BOOL)system output:(BOOL)output {
    const auto key = utf8(identifier);
    std::shared_ptr<IO> stuck;
    if (auto existing = next.find(key); existing != next.end()) return existing->second;
    if (auto existing = old.find(key); existing != old.end()) {
        auto io = existing->second;
        const auto status = io->result.load();
        bool running = status == noErr;
        const auto now = NSProcessInfo.processInfo.systemUptime;
        const bool retryFailed = status != noErr && status != pending && now - io->requestedAt > 10;
        // The abandoned open owns its IO. If Core Audio ever returns, the last
        // reference closes it. Never leave more than two blocked per device, however
        // they came about. An open waiting for a permission prompt goes ahead by
        // itself after the answer.
        const bool prompting = status == pending && awaitingMicrophonePrompt(endpoint);
        if (prompting) io->promptSeenAt = now;
        const bool retryStuck = status == pending && endpoint && !prompting &&
            openOverdue(*io, now) > reopenDelay(io->attempt) && [self blockedOpensOn:io->device] < maxBlockedOpens;
        const bool stalled = running && std::min(callbackAge(*io), now - _stallsCountFrom) > stallTimeout;
        const bool rateChanged = running && io->device != kAudioObjectUnknown &&
            nominalRate(io->device) != io->rate;
        if (!stalled && !rateChanged && !retryFailed && !retryStuck) {
            next.emplace(key, io);
            return io;
        }
        if (retryStuck) stuck = io;
    }
    const bool background = _asyncSetup;
    auto io = std::shared_ptr<IO>(new IO, [background](IO *node) {
        if (background) {
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                if (node->close()) delete node;
                else NSLog(@"Patch Ribbon retained an I/O context after Core Audio refused teardown.");
            });
        } else {
            if (node->close()) delete node;
        }
    });
    io->safeMute = _safeMute;
    if (stuck) io->attempt = stuck->attempt + 1;
    next.emplace(key, io);
    [self beginIO:io endpoint:endpoint processes:processes system:system output:output];
    return io;
}

- (void)drainCaptureOutput:(const std::shared_ptr<IO> &)output {
    if (std::any_of(_drainingCaptureOutputs.begin(), _drainingCaptureOutputs.end(),
                   [&](const auto &drain) { return drain.output == output; })) return;
    const auto frames = property<UInt32>(output->device, kAudioDevicePropertyBufferFrameSize, 512);
    const auto delay = property<UInt32>(output->device, kAudioDevicePropertyLatency, 0, kAudioDevicePropertyScopeOutput);
    const auto offset = property<UInt32>(output->device, kAudioDevicePropertySafetyOffset, 0, kAudioDevicePropertyScopeOutput);
    const double seconds = static_cast<double>(2 * frames + delay + offset) / std::max(output->rate, 1u);
    _drainingCaptureOutputs.push_back({output, seconds});
}

- (void)rebuildWithRoutes:(NSArray<NSDictionary *> *)routes {
    [self rebuildWithRoutes:routes inputs:_suspended ? @[] : [self endpointsForInput:YES]
                    outputs:_suspended ? @[] : [self endpointsForInput:NO]];
}

- (void)rebuildWithRoutes:(NSArray<NSDictionary *> *)routes inputs:(NSArray *)inputDevices outputs:(NSArray *)outputDevices {
    Nodes sources, outputs, outputNodes;
    Bindings bindings;
    std::unordered_map<IO *, FeedList> lists;
    NSMutableDictionary *statuses = [NSMutableDictionary dictionary];
    NSMutableDictionary *inputs = [NSMutableDictionary dictionary], *destinations = [NSMutableDictionary dictionary];
    NSDictionary *processLists = nil;
    NSArray *systemProcesses = nil;
    for (NSDictionary *d in inputDevices) inputs[d[@"id"]] = d;
    for (NSDictionary *d in outputDevices) destinations[d[@"id"]] = d;

    for (NSDictionary *route in routes) {
        NSString *identifier = route[@"id"], *destID = route[@"destEndpointId"];
        if (![route[@"enabled"] boolValue]) continue;
        if (_suspended) {
            statuses[identifier] = routeError(@"retrying",
                @"macOS audio is restarting for the virtual cable change. This route resumes by itself.");
            continue;
        }
        NSDictionary *dest = destinations[destID];
        if (!dest) {
            statuses[identifier] = routeError(@"waiting_output", @"The destination is disconnected.");
            continue;
        }
        unsigned dstL = [route[@"destChL"] unsignedIntValue], dstR = [route[@"destChR"] unsignedIntValue];
        unsigned dstChannels = [dest[@"channels"] unsignedIntValue];
        if (dstChannels == 1) dstL = dstR = 0;
        if (dstL >= dstChannels || dstR >= dstChannels) {
            statuses[identifier] = routeError(@"channel_unavailable", @"The destination channel pair is unavailable.");
            continue;
        }

        NSString *key = sourceKey(route);
        bool hardware = [route[@"sourceKind"] isEqual:@"capture"];
        bool system = [route[@"sourceKind"] isEqual:@"system"];
        NSDictionary *input = nil;
        NSArray *processes = nil;
        if (hardware) {
            input = inputs[route[@"sourceEndpointId"]];
            if (!input) {
                statuses[identifier] = routeError(@"retrying", @"The input device is disconnected.");
                continue;
            }
            key = [@"input:" stringByAppendingString:deviceKey(input, kAudioDevicePropertyScopeInput)];
        } else {
            if (system) {
                if (!systemProcesses) {
                    auto own = ownProcessObject();
                    systemProcesses = own == kAudioObjectUnknown ? @[] : @[@(own)];
                }
                processes = systemProcesses;
            } else {
                if (!processLists) processLists = tapProcessIndex();
                processes = processLists[key];
            }
            if (!processes.count) {
                statuses[identifier] = system
                    ? routeError(@"error", @"System Audio could not verify Patch Ribbon’s exclusion.")
                    : routeError(@"waiting_app", @"Waiting for the app to open an audio stream.");
                continue;
            }
            key = [NSString stringWithFormat:@"%@:%@", key, [processes componentsJoinedByString:@","]];
        }
        auto source = [self nodeForKey:key old:_sources ready:sources endpoint:input processes:processes system:system output:NO];
        auto output = [self nodeForKey:deviceKey(dest, kAudioDevicePropertyScopeOutput) old:_outputs ready:outputs
                              endpoint:dest processes:nil system:NO output:YES];
        outputNodes.emplace(utf8(destID), output);

        const OSStatus sourceResult = source->result.load(), outputResult = output->result.load();
        if (openStuck(*output) || openStuck(*source)) {
            const bool outputLate = openStuck(*output);
            NSDictionary *device = outputLate ? dest : input;
            const IO &late = outputLate ? *output : *source;
            statuses[identifier] = awaitingMicrophonePrompt(device)
                ? routeError(@"retrying", [NSString stringWithFormat:@"Answer the macOS microphone prompt to open %@. "
                    @"macOS asks for every device that has inputs, even for playback.", device[@"name"]])
                : !device ? routeError(@"retrying", @"macOS has not started this capture yet. "
                    @"Answer the System Audio Recording prompt if one is open.")
                : late.attempt || openOverdue(late, NSProcessInfo.processInfo.systemUptime) > openTimeout
                ? routeError(@"error", [NSString stringWithFormat:@"%@ is not responding. Patch Ribbon keeps trying. "
                    @"Restart the device or its software, or choose another one.", device[@"name"]])
                : routeError(@"retrying", @"Opening Core Audio. Check for a macOS permission prompt.");
            continue;
        }
        if (sourceResult == pending || outputResult == pending) {
            statuses[identifier] = routeError(@"retrying", @"Opening Core Audio. Check for a macOS permission prompt.");
            continue;
        }
        if (sourceResult != noErr || outputResult != noErr) {
            NSString *stage = sourceResult != noErr ? @"Capture" : @"Playback";
            OSStatus error = sourceResult != noErr ? sourceResult : outputResult;
            NSString *reason = error == microphoneDenied ? @"Allow Patch Ribbon in System Settings → Privacy & Security → Microphone."
                : [NSString stringWithFormat:@"%@ could not start (%d).", stage, error];
            statuses[identifier] = routeError(@"error", reason);
            continue;
        }

        unsigned srcL = [route[@"srcChL"] unsignedIntValue], srcR = [route[@"srcChR"] unsignedIntValue];
        if (source->channels == 1) srcL = srcR = 0;
        else if ([route[@"inputMode"] isEqual:@"mono_l"]) srcR = srcL;
        else if ([route[@"inputMode"] isEqual:@"mono_r"]) srcL = srcR;
        if (srcL >= source->channels || srcR >= source->channels || dstL >= output->channels || dstR >= output->channels) {
            statuses[identifier] = routeError(@"channel_unavailable", @"The selected channel pair is unavailable.");
            continue;
        }
        if (source->rate > 8.0 * output->rate || output->rate > 8.0 * source->rate) {
            statuses[identifier] = routeError(@"error", @"This pair of sample rates is outside the supported conversion range.");
            continue;
        }

        auto old = _bindings.find(utf8(identifier));
        Binding binding{source, output, nullptr, hardware};
        if (old != _bindings.end() && old->second.source == source && old->second.output == output) {
            const auto &f = old->second.feed;
            if (f->srcL == srcL && f->srcR == srcR && f->dstL == dstL && f->dstR == dstR) binding = old->second;
        }
        if (!binding.feed) {
            auto f = std::make_shared<Feed>();
            f->srcL = srcL;
            f->srcR = srcR;
            f->dstL = dstL;
            f->dstR = dstR;
            const unsigned srcBuf = input ? ([input[@"bufferFrames"] unsignedIntValue] ?: 512u)
                                          : property<UInt32>(source->device, kAudioDevicePropertyBufferFrameSize, 512);
            const unsigned dstBuf = [dest[@"bufferFrames"] unsignedIntValue] ?: 512u;
            const std::size_t timePrefill = (static_cast<std::size_t>(source->rate) * 16) / 1000;
            const std::size_t dstDrainInSrc = static_cast<std::size_t>(
                std::ceil(static_cast<double>(dstBuf) * source->rate / std::max(output->rate, 1u)));
            const std::size_t callbackFloor = std::max<std::size_t>(srcBuf, dstDrainInSrc) + 256;
            const std::size_t prefill = std::clamp<std::size_t>(
                std::max({kDefaultPrefill, timePrefill, callbackFloor}),
                kDefaultPrefill,
                kRingCapacity / 4);
            f->resampler.configure(source->rate, output->rate, prefill);
            f->antiAlias.configure(source->rate, output->rate);
            f->hardSilence.store(hardware);
            binding.feed = std::move(f);
        }
        lists[source.get()].push_back(binding.feed);
        lists[output.get()].push_back(binding.feed);
        bindings.emplace(utf8(identifier), std::move(binding));
        statuses[identifier] = @{@"sampleRate": @(output->rate), @"sourceSampleRate": @(source->rate),
            @"bufferFrames": dest[@"bufferFrames"],
            @"srcChL": @(srcL), @"srcChR": @(srcR), @"destChL": @(dstL), @"destChR": @(dstR)};
    }

    for (auto &[id, binding] : _bindings) {
        auto replacement = bindings.find(id);
        if (replacement != bindings.end() && binding.feed == replacement->second.feed) continue;
        binding.feed->retired.store(true);
        if (binding.capture && binding.allowed) [self drainCaptureOutput:binding.output];
    }
    for (auto &[key, io] : _sources) if (!sources.contains(key) || sources.at(key) != io) io->publish({});
    for (auto &[key, io] : _outputs) if (!outputs.contains(key) || outputs.at(key) != io) io->publish({});
    for (auto &[key, io] : sources) {
        auto list = lists.find(io.get());
        io->publish(list != lists.end() ? list->second : emptyFeeds);
    }
    for (auto &[key, io] : outputs) {
        auto list = lists.find(io.get());
        io->publish(list != lists.end() ? list->second : emptyFeeds);
    }
    _bindings = std::move(bindings);
    _sources = std::move(sources);
    _outputs = std::move(outputs);
    _outputNodes = std::move(outputNodes);
    _statuses = statuses;
    [self updateMixWithRoutes:routes];
}

- (void)updateMixWithRoutes:(NSArray<NSDictionary *> *)routes {
    NSMutableSet *soloed = [NSMutableSet set];
    for (NSDictionary *route in routes) {
        auto item = _bindings.find(utf8(route[@"id"]));
        if (item == _bindings.end()) continue;
        auto &binding = item->second;
        if (binding.capture && binding.allowed && [route[@"muted"] boolValue]) {
            binding.feed->hardSilence.store(true);
            binding.allowed = false;
            [self drainCaptureOutput:binding.output];
        }
        if ([route[@"solo"] boolValue] && ![route[@"muted"] boolValue]) [soloed addObject:route[@"destEndpointId"]];
    }
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    std::erase_if(_drainingCaptureOutputs, [&](const auto &drain) {
        if (drain.output->callbacks.load() != 0) return false;
        _captureBarrierUntil = std::max(_captureBarrierUntil, now + drain.tailSeconds);
        return true;
    });
    const bool transitioning = !_drainingCaptureOutputs.empty() || now < _captureBarrierUntil;

    for (NSDictionary *route in routes) {
        auto item = _bindings.find(utf8(route[@"id"]));
        if (item == _bindings.end()) continue;
        auto &binding = item->second;
        auto &feed = *binding.feed;
        const bool soloSuppressed = [soloed containsObject:route[@"destEndpointId"]] && ![route[@"solo"] boolValue];
        const bool muted = [route[@"muted"] boolValue];
        if (binding.capture && !muted && !binding.allowed && !transitioning) {
            binding.allowed = true;
            feed.hardSilence.store(false);
        }
        const bool audible = !muted && !soloSuppressed && (!binding.capture || binding.allowed);
        const float gain = [route[@"gainDb"] floatValue];
        feed.targetGain.store(audible ? std::pow(10.0f, std::clamp(clean(gain), -90.0f, 18.0f) / 20.0f) : 0);
        feed.soloSuppressed.store(soloSuppressed, std::memory_order_relaxed);
        feed.swap.store([route[@"swapLR"] boolValue]);
        feed.mono.store([route[@"mono"] boolValue]);
    }
}

- (NSDictionary *)statusForRoute:(NSString *)identifier {
    NSMutableDictionary *status = [_statuses[identifier] mutableCopy] ?: [NSMutableDictionary dictionary];
    if (auto item = _bindings.find(utf8(identifier)); item != _bindings.end()) {
        const auto &binding = item->second;
        const auto &feed = *binding.feed;
        const bool sourceStale = callbackAge(*binding.source) > stallTimeout;
        const bool outputStale = callbackAge(*binding.output) > stallTimeout;
        const bool inputSignal = feed.input.left.load() > 0.00001f || feed.input.right.load() > 0.00001f;
        status[@"sourceState"] = sourceStale ? @"retrying" : inputSignal ? @"running" : @"no_signal";
        status[@"destState"] = outputStale ? @"retrying" : @"running";
        status[@"state"] = sourceStale || outputStale ? @"retrying" : status[@"sourceState"];
        if (sourceStale || outputStale) status[@"reason"] = sourceStale
            ? @"Waiting for Core Audio capture to recover." : @"Waiting for Core Audio playback to recover.";
        status[@"measuredFillFrames"] = @(feed.fill.load());
        const double srcRate = (binding.source && binding.source->rate)
            ? static_cast<double>(binding.source->rate)
            : [status[@"sampleRate"] doubleValue];
        status[@"latencyMs"] = @(srcRate > 0 ? 1000.0 * feed.fill.load() / srcRate : 0);
        status[@"underruns"] = @(feed.underruns.load());
        status[@"overruns"] = @(feed.overruns.load());
        status[@"hardResets"] = @(feed.resets.load());
        status[@"driftPpm"] = @(feed.drift.load());
        status[@"clipped"] = @(feed.clipped.load());
        status[@"soloSuppressed"] = @(feed.soloSuppressed.load());
    }
    return status;
}

- (BOOL)hasMeterSources { return !_bindings.empty() || !_outputNodes.empty(); }
- (BOOL)hasPendingDrains { return !_drainingCaptureOutputs.empty(); }

- (NSDictionary *)meters {
    NSMutableDictionary *routes = [NSMutableDictionary dictionary], *dests = [NSMutableDictionary dictionary];
    for (const auto &[id, binding] : _bindings) {
        const auto &feed = *binding.feed;
        const bool input = callbackAge(*binding.source) <= stallTimeout, output = callbackAge(*binding.output) <= stallTimeout;
        routes[@(id.c_str())] = @[@(input ? feed.input.left.load() : 0), @(input ? feed.input.right.load() : 0),
            @(output ? feed.output.left.load() : 0), @(output ? feed.output.right.load() : 0),
            @(output ? feed.output.rmsL.load() : 0), @(output ? feed.output.rmsR.load() : 0), @(feed.clipped.load()),
            @(input ? feed.input.rmsL.load() : 0), @(input ? feed.input.rmsR.load() : 0)];
    }
    for (const auto &[id, io] : _outputNodes) {
        const bool live = io->result.load() == noErr && callbackAge(*io) <= stallTimeout;
        dests[@(id.c_str())] = @[@(live ? io->output.left.load() : 0), @(live ? io->output.right.load() : 0),
            @(live ? io->output.rmsL.load() : 0), @(live ? io->output.rmsR.load() : 0), @(io->clipped.load())];
    }
    return @{@"routes": routes, @"dests": dests, @"apps": @{}};
}

#ifdef PATCH_RIBBON_VERIFY
+ (BOOL)verifyCallbackMix { return ::verifyCallbackMix(); }
+ (void)verifyHoldOpens:(int)count { opensHeld.store(count); }
+ (void)verifyReleaseOpen { dispatch_semaphore_signal(openGate); }
+ (int)verifyOpenCount { return opensEntered.load(); }
+ (int)verifyLiveNodes { return liveNodes.load(); }
- (void)verifyAdvance:(double)seconds {
    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    const auto ticks = static_cast<uint64_t>(seconds * 1e9 * timebase.denom / timebase.numer);
    _stallsCountFrom -= seconds;
    for (auto *nodes : {&_sources, &_outputs}) {
        for (auto &[key, io] : *nodes) {
            io->requestedAt -= seconds;
            if (io->promptSeenAt > 0) io->promptSeenAt -= seconds;
            if (auto last = io->lastCallback.load()) io->lastCallback.store(last - ticks);
        }
    }
}
+ (NSString *)verifySleepWake {
    PRAudioGraph *graph = [PRAudioGraph new];
    auto io = std::make_shared<IO>();
    io->result.store(noErr);
    graph->_outputs = {{"stream", io}};
    const auto callback = [&] { render(0, nullptr, nullptr, nullptr, nullptr, nullptr, io.get()); };
    const auto kept = [&] {
        Nodes next;
        return [graph nodeForKey:@"stream" old:graph->_outputs ready:next endpoint:@{@"object": @0}
                       processes:nil system:NO output:YES] == io;
    };
    const auto post = [](NSNotificationName name) {
        [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:name object:NSWorkspace.sharedWorkspace];
    };

    callback();
    [graph verifyAdvance:2.4];
    if (!kept()) return @"a short gap keeps the stream";
    [graph verifyAdvance:0.2];
    if (kept()) return @"an awake stall is rebuilt";

    callback();
    post(NSWorkspaceWillSleepNotification);
    [graph verifyAdvance:20];
    if (!kept()) return @"a device stopped for sleep is left alone";
    post(NSWorkspaceDidWakeNotification);
    [graph verifyAdvance:2.4];
    if (!kept()) return @"a stream gets time to resume after wake";
    callback();
    [graph verifyAdvance:2.4];
    if (!kept()) return @"a resumed stream survives the sleep";

    // The callback clock runs on through eight hours of sleep. Uptime does not.
    callback();
    post(NSWorkspaceWillSleepNotification);
    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    io->lastCallback.fetch_sub(8ull * 3600 * 1000000000 * timebase.denom / timebase.numer);
    if (callbackAge(*io) < 8 * 3600 - 1 || !kept()) return @"a check before the wake notice keeps the stream";
    post(NSWorkspaceDidWakeNotification);
    if (!kept()) return @"a long sleep keeps the stream";

    callback();
    post(NSWorkspaceWillSleepNotification);
    [graph verifyAdvance:20];
    post(NSWorkspaceDidWakeNotification);
    [graph verifyAdvance:2.6];
    if (kept()) return @"a stream that stays dead after wake is rebuilt";

    callback();
    post(NSWorkspaceWillSleepNotification);
    [graph verifyAdvance:63];
    if (kept()) return @"a missing wake notice cannot hide a dead stream";
    return nil;
}
+ (NSDictionary *)verifyPlayback:(NSDictionary *)endpoint {
    IO output;
    auto muted = std::make_shared<std::atomic<bool>>(true);
    output.device = [endpoint[@"object"] unsignedIntValue];
    output.channels = [endpoint[@"channels"] unsignedIntValue];
    output.rate = [endpoint[@"sampleRate"] unsignedIntValue];
    output.outputChannels.resize(output.channels);
    output.safeMute = muted;
    OSStatus status = startOutput(output);
    if (status != noErr) return @{@"error": @(status)};
    unsigned frames = 0;
    auto end = NSProcessInfo.processInfo.systemUptime + 2;
    while (NSProcessInfo.processInfo.systemUptime < end && frames < output.rate / 4) {
        StereoFrame sample;
        while (output.probe.popOne(sample)) {
            if (sample.left != 0 || sample.right != 0) return @{@"unexpectedSignal": @YES};
            ++frames;
        }
        [NSThread sleepForTimeInterval:0.005];
    }
    return @{@"frames": @(frames)};
}
- (NSDictionary *)outputProbeInfo:(NSString *)uid {
    auto output = _outputNodes.find(utf8(uid));
    if (output == _outputNodes.end()) return @{};
    const auto &io = *output->second;
    return @{@"frames": @(io.probeFrames.load()), @"overruns": @(io.probeOverruns.load()),
        @"lastCallback": @(io.lastCallback.load()), @"clockGaps": @(io.clockGaps.load())};
}
- (BOOL)takeOutput:(NSString *)uid left:(float *)left right:(float *)right {
    auto output = _outputNodes.find(utf8(uid));
    StereoFrame sample;
    if (output == _outputNodes.end() || !output->second->probe.popOne(sample)) return NO;
    *left = sample.left;
    *right = sample.right;
    return YES;
}
#endif

- (void)clearClips {
    for (auto &[id, binding] : _bindings) binding.feed->clipped.store(false);
    for (auto &[id, io] : _outputs) io->clipped.store(false);
}
@end
