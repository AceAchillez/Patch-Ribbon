#include "RingBuffer.hpp"

#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

namespace {

using patchribbon::LoopbackRingBuffer;

constexpr uint32_t kMinCables = 1;
constexpr uint32_t kMaxCables = 4;
constexpr uint32_t kDefaultCables = 2;
constexpr uint32_t kDefaultChannels = 2;

constexpr Float64 kDefaultSampleRate = 48000.0;
constexpr std::array<Float64, 6> kSupportedSampleRates = {
    44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0
};

enum class PhysicalFormatKind : uint32_t {
    Float32 = 0,
    Int32 = 1,
    Int24 = 2,
    Int16 = 3
};

constexpr std::array<PhysicalFormatKind, 4> kSupportedPhysicalFormats = {
    PhysicalFormatKind::Float32,
    PhysicalFormatKind::Int32,
    PhysicalFormatKind::Int24,
    PhysicalFormatKind::Int16
};

constexpr UInt32 kMinBufferFrameSize = 16;
constexpr UInt32 kMaxBufferFrameSize = 4096;
constexpr UInt32 kDefaultBufferFrameSize = 512;

constexpr UInt32 kClockDomain = 0x50524330; // 'PRC0' - shared mach_absolute_time domain
constexpr Float32 kMinVolumeDecibels = -96.0f;
constexpr Float32 kMaxVolumeDecibels = 0.0f;

constexpr const char* kDefaultConfigPath = "/Library/Application Support/PatchRibbon/cable.json";
constexpr const char* kConfigPathEnvVar = "PATCH_RIBBON_CABLE_CONFIG";

// Configuration change action encoding (UInt64):
//   bits [31:0]  = integer target sample rate (e.g. 48000, 96000, 192000)
//   bit  32      = apply physical format to input stream
//   bit  33      = apply physical format to output stream
//   bits [37:34] = PhysicalFormatKind value
constexpr UInt64 kConfigFlagApplyInputFormat = (1ULL << 32);
constexpr UInt64 kConfigFlagApplyOutputFormat = (1ULL << 33);
constexpr unsigned kConfigFormatShift = 34;
constexpr UInt64 kConfigFormatMask = 0xFULL;

// Object ID layout:
//   1 = kAudioObjectPlugInObject
//   For cable index i in [0, 3], base = 100 + i * 16:
//     base + 0 = Device
//     base + 1 = Input Stream
//     base + 2 = Output Stream
//     base + 3 = Output Volume Control
//     base + 4 = Output Mute Control
//     base + 5 = Input Volume Control
//     base + 6 = Input Mute Control
constexpr AudioObjectID kDeviceIDBase = 100;
constexpr AudioObjectID kDeviceIDStride = 16;

enum ObjectSubKind : UInt32 {
    kSubKind_Device = 0,
    kSubKind_InputStream = 1,
    kSubKind_OutputStream = 2,
    kSubKind_OutputVolume = 3,
    kSubKind_OutputMute = 4,
    kSubKind_InputVolume = 5,
    kSubKind_InputMute = 6,
    kSubKind_Count = 7
};

constexpr AudioObjectID makeObjectID(uint32_t cableIndex, ObjectSubKind kind) noexcept {
    return kDeviceIDBase + cableIndex * kDeviceIDStride + static_cast<AudioObjectID>(kind);
}

// Keep zero-timestamp cadence ~85-93 ms across all rates (44.1 kHz to 192 kHz),
// always power-of-two, >= kMaxBufferFrameSize, and dividing LoopbackRingBuffer::kCapacityFrames.
constexpr UInt32 zeroTimeStampPeriodForRate(Float64 sampleRate) noexcept {
    if (sampleRate > 120000.0) {
        return 16384; // 176.4 kHz (92.9 ms) / 192 kHz (85.3 ms)
    }
    if (sampleRate > 60000.0) {
        return 8192; // 88.2 kHz (92.9 ms) / 96 kHz (85.3 ms)
    }
    return 4096; // 44.1 kHz (92.9 ms) / 48 kHz (85.3 ms)
}

struct DecodedObject {
    bool valid = false;
    bool isPlugIn = false;
    uint32_t cableIndex = 0;
    ObjectSubKind kind = kSubKind_Device;
};

struct CableConfig {
    uint32_t cableCount = kDefaultCables;
    uint32_t channelsPerCable = kDefaultChannels;
};

struct CableDevice {
    uint32_t index = 0;
    uint32_t channels = kDefaultChannels;

    // Non-real-time control synchronization (never locked on RT audio threads).
    std::mutex controlMutex;
    uint32_t ioRefCount = 0;

    // Real-time-safe atomic device state.
    std::atomic<bool> ioRunning{false};
    std::atomic<Float64> sampleRate{kDefaultSampleRate};
    std::atomic<UInt32> bufferFrameSize{kDefaultBufferFrameSize};
    std::atomic<UInt32> zeroTimeStampPeriod{zeroTimeStampPeriodForRate(kDefaultSampleRate)};
    std::atomic<bool> inputStreamActive{true};
    std::atomic<bool> outputStreamActive{true};
    std::atomic<PhysicalFormatKind> inputPhysicalFormat{PhysicalFormatKind::Float32};
    std::atomic<PhysicalFormatKind> outputPhysicalFormat{PhysicalFormatKind::Float32};

    std::atomic<float> outputVolume{1.0f};
    std::atomic<bool> outputMuted{false};
    std::atomic<float> inputVolume{1.0f};
    std::atomic<bool> inputMuted{false};

    // Lock-free seqlock-protected host clock snapshot for GetZeroTimeStamp.
    std::atomic<uint64_t> clockSeq{0};
    std::atomic<uint64_t> clockAnchorHostTime{0};
    std::atomic<double> clockHostTicksPerFrame{0.0};
    std::atomic<UInt32> clockZeroTimeStampPeriod{zeroTimeStampPeriodForRate(kDefaultSampleRate)};
    std::atomic<uint64_t> clockSeed{1};

    // Lock-free loopback ring buffer.
    LoopbackRingBuffer ring;
};

struct DriverState {
    std::atomic<ULONG> refCount{0};
    std::atomic<AudioServerPlugInHostRef> host{nullptr};
    std::atomic<uint32_t> cableCount{kDefaultCables};
    std::atomic<uint32_t> channelsPerCable{kDefaultChannels};
    std::atomic<double> hostTicksPerSecond{1000000000.0};
    std::mutex initMutex;
    std::array<CableDevice, kMaxCables> cables{};
};

DriverState gState;

// Static CoreFoundation string constants (retained on return from GetPropertyData).
CFStringRef deviceNameForIndex(uint32_t index) noexcept {
    switch (index) {
        case 0: return CFSTR("Patch Ribbon Cable A");
        case 1: return CFSTR("Patch Ribbon Cable B");
        case 2: return CFSTR("Patch Ribbon Cable C");
        case 3: return CFSTR("Patch Ribbon Cable D");
        default: return CFSTR("Patch Ribbon Cable");
    }
}

CFStringRef deviceUIDForIndex(uint32_t index) noexcept {
    switch (index) {
        case 0: return CFSTR("com.patchribbon.cable.a");
        case 1: return CFSTR("com.patchribbon.cable.b");
        case 2: return CFSTR("com.patchribbon.cable.c");
        case 3: return CFSTR("com.patchribbon.cable.d");
        default: return CFSTR("com.patchribbon.cable.a");
    }
}

CFStringRef manufacturerString() noexcept {
    return CFSTR("Patch Ribbon");
}

CFStringRef modelUIDString() noexcept {
    return CFSTR("com.patchribbon.cable.model");
}

DecodedObject decodeObjectID(AudioObjectID objectID) noexcept {
    DecodedObject result{};
    if (objectID == kAudioObjectPlugInObject) {
        result.valid = true;
        result.isPlugIn = true;
        return result;
    }
    if (objectID < kDeviceIDBase) {
        return result;
    }
    const uint32_t rel = objectID - kDeviceIDBase;
    const uint32_t cableIdx = rel / kDeviceIDStride;
    const uint32_t sub = rel % kDeviceIDStride;
    const uint32_t activeCables = gState.cableCount.load(std::memory_order_acquire);
    if (cableIdx >= activeCables || sub >= static_cast<uint32_t>(kSubKind_Count)) {
        return result;
    }
    result.valid = true;
    result.isPlugIn = false;
    result.cableIndex = cableIdx;
    result.kind = static_cast<ObjectSubKind>(sub);
    return result;
}

bool isSupportedSampleRate(Float64 rate, Float64* canonicalOut = nullptr) noexcept {
    for (Float64 supported : kSupportedSampleRates) {
        if (std::fabs(rate - supported) < 0.5) {
            if (canonicalOut != nullptr) {
                *canonicalOut = supported;
            }
            return true;
        }
    }
    return false;
}

bool isMainOrWildcardElement(AudioObjectPropertyElement element) noexcept {
    return element == kAudioObjectPropertyElementMain ||
           element == kAudioObjectPropertyElementWildcard;
}

bool isGlobalOrWildcardScope(AudioObjectPropertyScope scope) noexcept {
    return scope == kAudioObjectPropertyScopeGlobal ||
           scope == kAudioObjectPropertyScopeWildcard;
}

bool isAnyStandardScope(AudioObjectPropertyScope scope) noexcept {
    return scope == kAudioObjectPropertyScopeGlobal ||
           scope == kAudioObjectPropertyScopeInput ||
           scope == kAudioObjectPropertyScopeOutput ||
           scope == kAudioObjectPropertyScopeWildcard;
}

Float32 scalarToDecibels(Float32 scalar) noexcept {
    const Float32 clamped = std::clamp(scalar, 0.0f, 1.0f);
    if (clamped <= 1.0e-5f) {
        return kMinVolumeDecibels;
    }
    const Float32 db = 20.0f * std::log10(clamped);
    return std::clamp(db, kMinVolumeDecibels, kMaxVolumeDecibels);
}

Float32 decibelsToScalar(Float32 db) noexcept {
    if (db <= kMinVolumeDecibels) {
        return 0.0f;
    }
    if (db >= kMaxVolumeDecibels) {
        return 1.0f;
    }
    return std::clamp(std::pow(10.0f, db / 20.0f), 0.0f, 1.0f);
}

constexpr uint32_t kConvertChunkFrames = 256;

inline uint32_t bytesPerSampleForKind(PhysicalFormatKind kind) noexcept {
    switch (kind) {
        case PhysicalFormatKind::Float32: return 4;
        case PhysicalFormatKind::Int32: return 4;
        case PhysicalFormatKind::Int24: return 3;
        case PhysicalFormatKind::Int16: return 2;
    }
    return 4;
}

inline float sanitizeUnitFloat(float x) noexcept {
    if (!std::isfinite(x)) {
        return 0.0f;
    }
    return std::clamp(x, -1.0f, 1.0f);
}

void decodePhysicalToFloat(PhysicalFormatKind kind,
                           const uint8_t* src,
                           float* dst,
                           size_t sampleCount) noexcept {
    switch (kind) {
        case PhysicalFormatKind::Float32:
            std::memcpy(dst, src, sampleCount * sizeof(float));
            return;
        case PhysicalFormatKind::Int32:
            for (size_t i = 0; i < sampleCount; ++i) {
                int32_t v = 0;
                std::memcpy(&v, src + i * 4, 4);
                dst[i] = static_cast<float>(static_cast<double>(v) / 2147483648.0);
            }
            return;
        case PhysicalFormatKind::Int24:
            for (size_t i = 0; i < sampleCount; ++i) {
                const uint8_t* p = src + i * 3;
                const uint32_t u = static_cast<uint32_t>(p[0]) |
                                   (static_cast<uint32_t>(p[1]) << 8) |
                                   (static_cast<uint32_t>(p[2]) << 16);
                const int32_t v = (u & 0x00800000U)
                                      ? static_cast<int32_t>(u | 0xFF000000U)
                                      : static_cast<int32_t>(u);
                dst[i] = static_cast<float>(v) / 8388608.0f;
            }
            return;
        case PhysicalFormatKind::Int16:
            for (size_t i = 0; i < sampleCount; ++i) {
                int16_t v = 0;
                std::memcpy(&v, src + i * 2, 2);
                dst[i] = static_cast<float>(v) / 32768.0f;
            }
            return;
    }
}

void encodeFloatToPhysical(PhysicalFormatKind kind,
                           const float* src,
                           uint8_t* dst,
                           size_t sampleCount) noexcept {
    switch (kind) {
        case PhysicalFormatKind::Float32:
            std::memcpy(dst, src, sampleCount * sizeof(float));
            return;
        case PhysicalFormatKind::Int32:
            for (size_t i = 0; i < sampleCount; ++i) {
                const double scaled = static_cast<double>(sanitizeUnitFloat(src[i])) * 2147483648.0;
                const int32_t v = static_cast<int32_t>(std::clamp(
                    std::llround(scaled),
                    static_cast<long long>(-2147483648LL),
                    static_cast<long long>(2147483647LL)));
                std::memcpy(dst + i * 4, &v, 4);
            }
            return;
        case PhysicalFormatKind::Int24:
            for (size_t i = 0; i < sampleCount; ++i) {
                const double scaled = static_cast<double>(sanitizeUnitFloat(src[i])) * 8388608.0;
                const int32_t v = static_cast<int32_t>(std::clamp(
                    std::llround(scaled),
                    static_cast<long long>(-8388608LL),
                    static_cast<long long>(8388607LL)));
                const uint32_t u = static_cast<uint32_t>(v);
                uint8_t* p = dst + i * 3;
                p[0] = static_cast<uint8_t>(u & 0xFFU);
                p[1] = static_cast<uint8_t>((u >> 8) & 0xFFU);
                p[2] = static_cast<uint8_t>((u >> 16) & 0xFFU);
            }
            return;
        case PhysicalFormatKind::Int16:
            for (size_t i = 0; i < sampleCount; ++i) {
                const double scaled = static_cast<double>(sanitizeUnitFloat(src[i])) * 32768.0;
                const int16_t v = static_cast<int16_t>(std::clamp(
                    std::llround(scaled),
                    static_cast<long long>(-32768LL),
                    static_cast<long long>(32767LL)));
                std::memcpy(dst + i * 2, &v, 2);
            }
            return;
    }
}

AudioStreamBasicDescription makeStreamFormat(Float64 sampleRate,
                                             uint32_t channels,
                                             PhysicalFormatKind kind = PhysicalFormatKind::Float32) noexcept {
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = sampleRate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFramesPerPacket = 1;
    asbd.mChannelsPerFrame = channels;

    UInt32 bytesPerSample = 4;
    const auto nativePacked = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeEndian) |
                              static_cast<AudioFormatFlags>(kAudioFormatFlagIsPacked);
    switch (kind) {
        case PhysicalFormatKind::Float32:
            asbd.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagIsFloat) | nativePacked;
            asbd.mBitsPerChannel = 32;
            bytesPerSample = 4;
            break;
        case PhysicalFormatKind::Int32:
            asbd.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagIsSignedInteger) | nativePacked;
            asbd.mBitsPerChannel = 32;
            bytesPerSample = 4;
            break;
        case PhysicalFormatKind::Int24:
            asbd.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagIsSignedInteger) | nativePacked;
            asbd.mBitsPerChannel = 24;
            bytesPerSample = 3;
            break;
        case PhysicalFormatKind::Int16:
            asbd.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagIsSignedInteger) | nativePacked;
            asbd.mBitsPerChannel = 16;
            bytesPerSample = 2;
            break;
    }

    asbd.mBytesPerFrame = bytesPerSample * channels;
    asbd.mBytesPerPacket = asbd.mBytesPerFrame;
    return asbd;
}

bool matchStreamFormat(const AudioStreamBasicDescription& req,
                       uint32_t expectedChannels,
                       bool allowIntegerPhysical,
                       PhysicalFormatKind* outKind,
                       Float64* outCanonicalRate) noexcept {
    Float64 canonicalRate = 0.0;
    if (!isSupportedSampleRate(req.mSampleRate, &canonicalRate)) {
        return false;
    }

    const size_t limit = allowIntegerPhysical ? kSupportedPhysicalFormats.size() : 1;
    for (size_t i = 0; i < limit; ++i) {
        const PhysicalFormatKind kind = kSupportedPhysicalFormats[i];
        const AudioStreamBasicDescription candidate =
            makeStreamFormat(canonicalRate, expectedChannels, kind);
        if (req.mFormatID == candidate.mFormatID &&
            req.mFormatFlags == candidate.mFormatFlags &&
            req.mChannelsPerFrame == candidate.mChannelsPerFrame &&
            req.mBitsPerChannel == candidate.mBitsPerChannel &&
            req.mBytesPerFrame == candidate.mBytesPerFrame &&
            req.mFramesPerPacket == candidate.mFramesPerPacket &&
            req.mBytesPerPacket == candidate.mBytesPerPacket) {
            if (outKind != nullptr) {
                *outKind = kind;
            }
            if (outCanonicalRate != nullptr) {
                *outCanonicalRate = canonicalRate;
            }
            return true;
        }
    }
    return false;
}

void publishClockSnapshot(CableDevice& dev, Float64 sampleRate, bool incrementSeed) noexcept {
    const double ticksPerSecond = gState.hostTicksPerSecond.load(std::memory_order_acquire);
    const double ticksPerFrame = (sampleRate > 0.0) ? (ticksPerSecond / sampleRate) : 0.0;
    const UInt32 period = zeroTimeStampPeriodForRate(sampleRate);
    const uint64_t anchor = mach_absolute_time();

    dev.zeroTimeStampPeriod.store(period, std::memory_order_release);

    const uint64_t seq = dev.clockSeq.load(std::memory_order_relaxed);
    dev.clockSeq.store(seq + 1, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);

    dev.clockAnchorHostTime.store(anchor, std::memory_order_relaxed);
    dev.clockHostTicksPerFrame.store(ticksPerFrame, std::memory_order_relaxed);
    dev.clockZeroTimeStampPeriod.store(period, std::memory_order_relaxed);
    if (incrementSeed) {
        const uint64_t nextSeed = dev.clockSeed.load(std::memory_order_relaxed) + 1;
        dev.clockSeed.store(nextSeed, std::memory_order_relaxed);
    }

    dev.clockSeq.store(seq + 2, std::memory_order_release);
}

bool parsePositiveIntAfterKey(std::string_view text, std::string_view key, uint32_t& outValue) noexcept {
    size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string_view::npos) {
        const bool leftOk = (pos == 0) ||
                            (!std::isalnum(static_cast<unsigned char>(text[pos - 1])) &&
                             text[pos - 1] != '_');
        const size_t afterKey = pos + key.size();
        const bool rightOk = (afterKey == text.size()) ||
                             (!std::isalnum(static_cast<unsigned char>(text[afterKey])) &&
                              text[afterKey] != '_');
        if (!leftOk || !rightOk) {
            pos = afterKey;
            continue;
        }

        size_t i = afterKey;
        while (i < text.size() && (text[i] == '"' || text[i] == '\'' ||
                                   std::isspace(static_cast<unsigned char>(text[i])))) {
            ++i;
        }
        if (i >= text.size() || (text[i] != ':' && text[i] != '=')) {
            pos = afterKey;
            continue;
        }
        ++i;
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
        if (i >= text.size() || !std::isdigit(static_cast<unsigned char>(text[i]))) {
            pos = afterKey;
            continue;
        }
        uint32_t value = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
            const uint32_t digit = static_cast<uint32_t>(text[i] - '0');
            if (value > 100000) {
                break;
            }
            value = value * 10 + digit;
            ++i;
        }
        outValue = value;
        return true;
    }
    return false;
}

CableConfig loadCableConfig() noexcept {
    CableConfig cfg{};
    try {
        const char* envPath = std::getenv(kConfigPathEnvVar);
        const char* path = (envPath != nullptr && envPath[0] != '\0') ? envPath : kDefaultConfigPath;

        std::ifstream file(path, std::ios::in | std::ios::binary);
        if (!file.is_open()) {
            return cfg;
        }
        std::string content;
        content.resize(4096);
        file.read(content.data(), static_cast<std::streamsize>(content.size()));
        const std::streamsize bytesRead = file.gcount();
        if (bytesRead <= 0) {
            return cfg;
        }
        content.resize(static_cast<size_t>(bytesRead));

        uint32_t parsedCount = 0;
        if (parsePositiveIntAfterKey(content, "cableCount", parsedCount)) {
            cfg.cableCount = std::clamp(parsedCount, kMinCables, kMaxCables);
        }

        uint32_t parsedChannels = 0;
        if (parsePositiveIntAfterKey(content, "channelsPerCable", parsedChannels)) {
            cfg.channelsPerCable = (parsedChannels == 8) ? 8 : 2;
        }
    } catch (...) {
        return CableConfig{};
    }
    return cfg;
}

template <typename T>
OSStatus writeScalarProperty(const T& value, UInt32 inDataSize, UInt32* outDataSize, void* outData) noexcept {
    if (inDataSize < sizeof(T)) {
        return kAudioHardwareBadPropertySizeError;
    }
    std::memcpy(outData, &value, sizeof(T));
    *outDataSize = sizeof(T);
    return kAudioHardwareNoError;
}

OSStatus writeCFStringProperty(CFStringRef str, UInt32 inDataSize, UInt32* outDataSize, void* outData) noexcept {
    if (inDataSize < sizeof(CFStringRef)) {
        return kAudioHardwareBadPropertySizeError;
    }
    CFRetain(str);
    *static_cast<CFStringRef*>(outData) = str;
    *outDataSize = sizeof(CFStringRef);
    return kAudioHardwareNoError;
}

template <typename T>
OSStatus writeArrayProperty(const T* items, size_t count, UInt32 inDataSize, UInt32* outDataSize, void* outData) noexcept {
    const size_t maxItems = inDataSize / sizeof(T);
    const size_t toCopy = std::min(count, maxItems);
    if (toCopy > 0) {
        std::memcpy(outData, items, toCopy * sizeof(T));
    }
    *outDataSize = static_cast<UInt32>(toCopy * sizeof(T));
    return kAudioHardwareNoError;
}

void notifyPropertyChanged(AudioObjectID objectID,
                           AudioObjectPropertySelector selector,
                           AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                           AudioObjectPropertyElement element = kAudioObjectPropertyElementMain) noexcept {
    AudioServerPlugInHostRef host = gState.host.load(std::memory_order_acquire);
    if (host == nullptr || host->PropertiesChanged == nullptr) {
        return;
    }
    AudioObjectPropertyAddress addr{selector, scope, element};
    host->PropertiesChanged(host, objectID, 1, &addr);
}

// Forward declarations of COM / AudioServerPlugInDriverInterface callbacks.
HRESULT Driver_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
ULONG Driver_AddRef(void* inDriver);
ULONG Driver_Release(void* inDriver);
OSStatus Driver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
OSStatus Driver_CreateDevice(AudioServerPlugInDriverRef inDriver,
                             CFDictionaryRef inDescription,
                             const AudioServerPlugInClientInfo* inClientInfo,
                             AudioObjectID* outDeviceObjectID);
OSStatus Driver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
OSStatus Driver_AddDeviceClient(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inDeviceObjectID,
                                const AudioServerPlugInClientInfo* inClientInfo);
OSStatus Driver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver,
                                   AudioObjectID inDeviceObjectID,
                                   const AudioServerPlugInClientInfo* inClientInfo);
OSStatus Driver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                 AudioObjectID inDeviceObjectID,
                                                 UInt64 inChangeAction,
                                                 void* inChangeInfo);
OSStatus Driver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                               AudioObjectID inDeviceObjectID,
                                               UInt64 inChangeAction,
                                               void* inChangeInfo);
Boolean Driver_HasProperty(AudioServerPlugInDriverRef inDriver,
                           AudioObjectID inObjectID,
                           pid_t inClientProcessID,
                           const AudioObjectPropertyAddress* inAddress);
OSStatus Driver_IsPropertySettable(AudioServerPlugInDriverRef inDriver,
                                   AudioObjectID inObjectID,
                                   pid_t inClientProcessID,
                                   const AudioObjectPropertyAddress* inAddress,
                                   Boolean* outIsSettable);
OSStatus Driver_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver,
                                    AudioObjectID inObjectID,
                                    pid_t inClientProcessID,
                                    const AudioObjectPropertyAddress* inAddress,
                                    UInt32 inQualifierDataSize,
                                    const void* inQualifierData,
                                    UInt32* outDataSize);
OSStatus Driver_GetPropertyData(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress* inAddress,
                                UInt32 inQualifierDataSize,
                                const void* inQualifierData,
                                UInt32 inDataSize,
                                UInt32* outDataSize,
                                void* outData);
OSStatus Driver_SetPropertyData(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress* inAddress,
                                UInt32 inQualifierDataSize,
                                const void* inQualifierData,
                                UInt32 inDataSize,
                                const void* inData);
OSStatus Driver_StartIO(AudioServerPlugInDriverRef inDriver,
                        AudioObjectID inDeviceObjectID,
                        UInt32 inClientID);
OSStatus Driver_StopIO(AudioServerPlugInDriverRef inDriver,
                       AudioObjectID inDeviceObjectID,
                       UInt32 inClientID);
OSStatus Driver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inDeviceObjectID,
                                 UInt32 inClientID,
                                 Float64* outSampleTime,
                                 UInt64* outHostTime,
                                 UInt64* outSeed);
OSStatus Driver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver,
                                  AudioObjectID inDeviceObjectID,
                                  UInt32 inClientID,
                                  UInt32 inOperationID,
                                  Boolean* outWillDo,
                                  Boolean* outWillDoInPlace);
OSStatus Driver_BeginIOOperation(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inDeviceObjectID,
                                 UInt32 inClientID,
                                 UInt32 inOperationID,
                                 UInt32 inIOBufferFrameSize,
                                 const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
OSStatus Driver_DoIOOperation(AudioServerPlugInDriverRef inDriver,
                              AudioObjectID inDeviceObjectID,
                              AudioObjectID inStreamObjectID,
                              UInt32 inClientID,
                              UInt32 inOperationID,
                              UInt32 inIOBufferFrameSize,
                              const AudioServerPlugInIOCycleInfo* inIOCycleInfo,
                              void* ioMainBuffer,
                              void* ioSecondaryBuffer);
OSStatus Driver_EndIOOperation(AudioServerPlugInDriverRef inDriver,
                               AudioObjectID inDeviceObjectID,
                               UInt32 inClientID,
                               UInt32 inOperationID,
                               UInt32 inIOBufferFrameSize,
                               const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

AudioServerPlugInDriverInterface gDriverInterface = {
    nullptr,
    Driver_QueryInterface,
    Driver_AddRef,
    Driver_Release,
    Driver_Initialize,
    Driver_CreateDevice,
    Driver_DestroyDevice,
    Driver_AddDeviceClient,
    Driver_RemoveDeviceClient,
    Driver_PerformDeviceConfigurationChange,
    Driver_AbortDeviceConfigurationChange,
    Driver_HasProperty,
    Driver_IsPropertySettable,
    Driver_GetPropertyDataSize,
    Driver_GetPropertyData,
    Driver_SetPropertyData,
    Driver_StartIO,
    Driver_StopIO,
    Driver_GetZeroTimeStamp,
    Driver_WillDoIOOperation,
    Driver_BeginIOOperation,
    Driver_DoIOOperation,
    Driver_EndIOOperation
};

AudioServerPlugInDriverInterface* gDriverInterfacePtr = &gDriverInterface;
AudioServerPlugInDriverRef gDriverRef = &gDriverInterfacePtr;

// ============================================================================
// COM / Lifecycle
// ============================================================================

HRESULT Driver_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    if (outInterface == nullptr) {
        return E_POINTER;
    }
    *outInterface = nullptr;
    if (inDriver != gDriverRef) {
        return E_NOINTERFACE;
    }

    CFUUIDRef requestedUUID = CFUUIDCreateFromUUIDBytes(nullptr, inUUID);
    if (requestedUUID == nullptr) {
        return E_NOINTERFACE;
    }
    const bool matches =
        CFEqual(requestedUUID, IUnknownUUID) ||
        CFEqual(requestedUUID, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(requestedUUID);

    if (!matches) {
        return E_NOINTERFACE;
    }

    Driver_AddRef(inDriver);
    *outInterface = inDriver;
    return S_OK;
}

ULONG Driver_AddRef(void* inDriver) {
    if (inDriver != gDriverRef) {
        return 0;
    }
    return gState.refCount.fetch_add(1, std::memory_order_acq_rel) + 1;
}

ULONG Driver_Release(void* inDriver) {
    if (inDriver != gDriverRef) {
        return 0;
    }
    ULONG prev = gState.refCount.load(std::memory_order_acquire);
    while (prev > 0) {
        if (gState.refCount.compare_exchange_weak(
                prev, prev - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            const ULONG remaining = prev - 1;
            if (remaining == 0) {
                gState.host.store(nullptr, std::memory_order_release);
            }
            return remaining;
        }
    }
    return 0;
}

OSStatus Driver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    if (inDriver != gDriverRef || inHost == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }

    std::lock_guard<std::mutex> lock(gState.initMutex);

    mach_timebase_info_data_t tb{};
    mach_timebase_info(&tb);
    const double ticksPerSecond =
        (tb.numer > 0)
            ? (1000000000.0 * static_cast<double>(tb.denom) / static_cast<double>(tb.numer))
            : 1000000000.0;
    gState.hostTicksPerSecond.store(ticksPerSecond, std::memory_order_release);

    const CableConfig cfg = loadCableConfig();
    gState.cableCount.store(cfg.cableCount, std::memory_order_release);
    gState.channelsPerCable.store(cfg.channelsPerCable, std::memory_order_release);
    gState.host.store(inHost, std::memory_order_release);

    for (uint32_t i = 0; i < kMaxCables; ++i) {
        CableDevice& dev = gState.cables[i];
        std::lock_guard<std::mutex> devLock(dev.controlMutex);
        dev.index = i;
        dev.channels = cfg.channelsPerCable;
        dev.ioRefCount = 0;
        dev.ioRunning.store(false, std::memory_order_release);
        dev.sampleRate.store(kDefaultSampleRate, std::memory_order_release);
        dev.bufferFrameSize.store(kDefaultBufferFrameSize, std::memory_order_release);
        dev.inputStreamActive.store(true, std::memory_order_release);
        dev.outputStreamActive.store(true, std::memory_order_release);
        dev.inputPhysicalFormat.store(PhysicalFormatKind::Float32, std::memory_order_release);
        dev.outputPhysicalFormat.store(PhysicalFormatKind::Float32, std::memory_order_release);
        dev.outputVolume.store(1.0f, std::memory_order_release);
        dev.outputMuted.store(false, std::memory_order_release);
        dev.inputVolume.store(1.0f, std::memory_order_release);
        dev.inputMuted.store(false, std::memory_order_release);
        dev.ring.reset(1.0f, 1.0f);
        publishClockSnapshot(dev, kDefaultSampleRate, false);
    }

    return kAudioHardwareNoError;
}

OSStatus Driver_CreateDevice(AudioServerPlugInDriverRef inDriver,
                             CFDictionaryRef inDescription,
                             const AudioServerPlugInClientInfo* inClientInfo,
                             AudioObjectID* outDeviceObjectID) {
    (void)inDriver;
    (void)inDescription;
    (void)inClientInfo;
    (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

OSStatus Driver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID) {
    (void)inDriver;
    (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

OSStatus Driver_AddDeviceClient(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inDeviceObjectID,
                                const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inClientInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
}

OSStatus Driver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver,
                                   AudioObjectID inDeviceObjectID,
                                   const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inClientInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
}

OSStatus Driver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                 AudioObjectID inDeviceObjectID,
                                                 UInt64 inChangeAction,
                                                 void* inChangeInfo) {
    (void)inChangeInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    const UInt32 rateInt = static_cast<UInt32>(inChangeAction & 0xFFFFFFFFULL);
    Float64 canonicalRate = 0.0;
    if (!isSupportedSampleRate(static_cast<Float64>(rateInt), &canonicalRate)) {
        return kAudioDeviceUnsupportedFormatError;
    }

    const bool applyInputFmt = (inChangeAction & kConfigFlagApplyInputFormat) != 0;
    const bool applyOutputFmt = (inChangeAction & kConfigFlagApplyOutputFormat) != 0;
    const uint32_t fmtRaw =
        static_cast<uint32_t>((inChangeAction >> kConfigFormatShift) & kConfigFormatMask);
    if ((applyInputFmt || applyOutputFmt) && fmtRaw >= kSupportedPhysicalFormats.size()) {
        return kAudioDeviceUnsupportedFormatError;
    }

    CableDevice& dev = gState.cables[obj.cableIndex];
    {
        std::lock_guard<std::mutex> lock(dev.controlMutex);
        dev.sampleRate.store(canonicalRate, std::memory_order_release);
        if (applyInputFmt) {
            dev.inputPhysicalFormat.store(
                static_cast<PhysicalFormatKind>(fmtRaw), std::memory_order_release);
        }
        if (applyOutputFmt) {
            dev.outputPhysicalFormat.store(
                static_cast<PhysicalFormatKind>(fmtRaw), std::memory_order_release);
        }
        const float outG = dev.outputMuted.load(std::memory_order_relaxed)
                               ? 0.0f
                               : dev.outputVolume.load(std::memory_order_relaxed);
        const float inG = dev.inputMuted.load(std::memory_order_relaxed)
                              ? 0.0f
                              : dev.inputVolume.load(std::memory_order_relaxed);
        dev.ring.reset(outG, inG);
        publishClockSnapshot(dev, canonicalRate, true);
    }

    return kAudioHardwareNoError;
}

OSStatus Driver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                               AudioObjectID inDeviceObjectID,
                                               UInt64 inChangeAction,
                                               void* inChangeInfo) {
    (void)inChangeAction;
    (void)inChangeInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
}

// ============================================================================
// Property Helpers per Object Type
// ============================================================================

Boolean plugInHasProperty(const AudioObjectPropertyAddress* addr) noexcept {
    if (!isMainOrWildcardElement(addr->mElement) || !isGlobalOrWildcardScope(addr->mScope)) {
        return false;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            return true;
        default:
            return false;
    }
}

OSStatus plugInGetPropertyDataSize(const AudioObjectPropertyAddress* addr, UInt32* outDataSize) noexcept {
    if (!plugInHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    const uint32_t count = gState.cableCount.load(std::memory_order_acquire);
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
        case kAudioPlugInPropertyTranslateUIDToDevice:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
        case kAudioPlugInPropertyResourceBundle:
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
            *outDataSize = static_cast<UInt32>(count * sizeof(AudioObjectID));
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus plugInGetPropertyData(const AudioObjectPropertyAddress* addr,
                               UInt32 inQualifierDataSize,
                               const void* inQualifierData,
                               UInt32 inDataSize,
                               UInt32* outDataSize,
                               void* outData) noexcept {
    if (!plugInHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    const uint32_t count = gState.cableCount.load(std::memory_order_acquire);
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: {
            const AudioClassID cls = kAudioObjectClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyClass: {
            const AudioClassID cls = kAudioPlugInClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwner: {
            const AudioObjectID owner = kAudioObjectUnknown;
            return writeScalarProperty(owner, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyManufacturer:
            return writeCFStringProperty(manufacturerString(), inDataSize, outDataSize, outData);
        case kAudioPlugInPropertyResourceBundle:
            return writeCFStringProperty(CFSTR(""), inDataSize, outDataSize, outData);
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            std::array<AudioObjectID, kMaxCables> ids{};
            for (uint32_t i = 0; i < count; ++i) {
                ids[i] = makeObjectID(i, kSubKind_Device);
            }
            return writeArrayProperty(ids.data(), count, inDataSize, outDataSize, outData);
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            if (inQualifierDataSize < sizeof(CFStringRef) || inQualifierData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            AudioObjectID matched = kAudioObjectUnknown;
            CFStringRef uid = *static_cast<const CFStringRef*>(inQualifierData);
            if (uid != nullptr) {
                for (uint32_t i = 0; i < count; ++i) {
                    if (CFEqual(uid, deviceUIDForIndex(i))) {
                        matched = makeObjectID(i, kSubKind_Device);
                        break;
                    }
                }
            }
            return writeScalarProperty(matched, inDataSize, outDataSize, outData);
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

Boolean deviceHasProperty(const AudioObjectPropertyAddress* addr) noexcept {
    if (!isMainOrWildcardElement(addr->mElement) || !isAnyStandardScope(addr->mScope)) {
        return false;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyStreams:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyBufferFrameSize:
        case kAudioDevicePropertyBufferFrameSizeRange:
            return true;
        case kAudioDevicePropertyStreamConfiguration:
            return addr->mScope == kAudioObjectPropertyScopeInput ||
                   addr->mScope == kAudioObjectPropertyScopeOutput;
        default:
            return false;
    }
}

OSStatus deviceIsPropertySettable(const AudioObjectPropertyAddress* addr, Boolean* outIsSettable) noexcept {
    if (!deviceHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyBufferFrameSize:
            *outIsSettable = true;
            return kAudioHardwareNoError;
        default:
            *outIsSettable = false;
            return kAudioHardwareNoError;
    }
}

OSStatus deviceGetPropertyDataSize(const CableDevice& dev,
                                   const AudioObjectPropertyAddress* addr,
                                   UInt32* outDataSize) noexcept {
    if (!deviceHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            if (addr->mScope == kAudioObjectPropertyScopeInput ||
                addr->mScope == kAudioObjectPropertyScopeOutput) {
                *outDataSize = 3 * sizeof(AudioObjectID);
            } else {
                *outDataSize = 6 * sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioObjectPropertyControlList:
            if (addr->mScope == kAudioObjectPropertyScopeInput ||
                addr->mScope == kAudioObjectPropertyScopeOutput) {
                *outDataSize = 2 * sizeof(AudioObjectID);
            } else {
                *outDataSize = 4 * sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioDevicePropertyStreams:
            if (addr->mScope == kAudioObjectPropertyScopeInput ||
                addr->mScope == kAudioObjectPropertyScopeOutput) {
                *outDataSize = sizeof(AudioObjectID);
            } else {
                *outDataSize = 2 * sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioDevicePropertyRelatedDevices:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyBufferFrameSize:
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyNominalSampleRate:
            *outDataSize = sizeof(Float64);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyAvailableNominalSampleRates:
            *outDataSize = static_cast<UInt32>(kSupportedSampleRates.size() * sizeof(AudioValueRange));
            return kAudioHardwareNoError;
        case kAudioDevicePropertyBufferFrameSizeRange:
            *outDataSize = sizeof(AudioValueRange);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelsForStereo:
            *outDataSize = 2 * sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelLayout:
            *outDataSize = static_cast<UInt32>(
                offsetof(AudioChannelLayout, mChannelDescriptions) +
                dev.channels * sizeof(AudioChannelDescription));
            return kAudioHardwareNoError;
        case kAudioDevicePropertyStreamConfiguration:
            *outDataSize = static_cast<UInt32>(
                offsetof(AudioBufferList, mBuffers) + sizeof(AudioBuffer));
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus deviceGetPropertyData(const CableDevice& dev,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               UInt32* outDataSize,
                               void* outData) noexcept {
    if (!deviceHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    const uint32_t idx = dev.index;
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: {
            const AudioClassID cls = kAudioObjectClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyClass: {
            const AudioClassID cls = kAudioDeviceClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwner: {
            const AudioObjectID owner = kAudioObjectPlugInObject;
            return writeScalarProperty(owner, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyName:
            return writeCFStringProperty(deviceNameForIndex(idx), inDataSize, outDataSize, outData);
        case kAudioObjectPropertyManufacturer:
            return writeCFStringProperty(manufacturerString(), inDataSize, outDataSize, outData);
        case kAudioDevicePropertyDeviceUID:
            return writeCFStringProperty(deviceUIDForIndex(idx), inDataSize, outDataSize, outData);
        case kAudioDevicePropertyModelUID:
            return writeCFStringProperty(modelUIDString(), inDataSize, outDataSize, outData);
        case kAudioObjectPropertyOwnedObjects: {
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                const AudioObjectID ids[3] = {
                    makeObjectID(idx, kSubKind_InputStream),
                    makeObjectID(idx, kSubKind_InputVolume),
                    makeObjectID(idx, kSubKind_InputMute)
                };
                return writeArrayProperty(ids, 3, inDataSize, outDataSize, outData);
            }
            if (addr->mScope == kAudioObjectPropertyScopeOutput) {
                const AudioObjectID ids[3] = {
                    makeObjectID(idx, kSubKind_OutputStream),
                    makeObjectID(idx, kSubKind_OutputVolume),
                    makeObjectID(idx, kSubKind_OutputMute)
                };
                return writeArrayProperty(ids, 3, inDataSize, outDataSize, outData);
            }
            const AudioObjectID ids[6] = {
                makeObjectID(idx, kSubKind_InputStream),
                makeObjectID(idx, kSubKind_OutputStream),
                makeObjectID(idx, kSubKind_OutputVolume),
                makeObjectID(idx, kSubKind_OutputMute),
                makeObjectID(idx, kSubKind_InputVolume),
                makeObjectID(idx, kSubKind_InputMute)
            };
            return writeArrayProperty(ids, 6, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyControlList: {
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                const AudioObjectID ids[2] = {
                    makeObjectID(idx, kSubKind_InputVolume),
                    makeObjectID(idx, kSubKind_InputMute)
                };
                return writeArrayProperty(ids, 2, inDataSize, outDataSize, outData);
            }
            if (addr->mScope == kAudioObjectPropertyScopeOutput) {
                const AudioObjectID ids[2] = {
                    makeObjectID(idx, kSubKind_OutputVolume),
                    makeObjectID(idx, kSubKind_OutputMute)
                };
                return writeArrayProperty(ids, 2, inDataSize, outDataSize, outData);
            }
            const AudioObjectID ids[4] = {
                makeObjectID(idx, kSubKind_OutputVolume),
                makeObjectID(idx, kSubKind_OutputMute),
                makeObjectID(idx, kSubKind_InputVolume),
                makeObjectID(idx, kSubKind_InputMute)
            };
            return writeArrayProperty(ids, 4, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyStreams: {
            if (addr->mScope == kAudioObjectPropertyScopeInput) {
                const AudioObjectID id = makeObjectID(idx, kSubKind_InputStream);
                return writeArrayProperty(&id, 1, inDataSize, outDataSize, outData);
            }
            if (addr->mScope == kAudioObjectPropertyScopeOutput) {
                const AudioObjectID id = makeObjectID(idx, kSubKind_OutputStream);
                return writeArrayProperty(&id, 1, inDataSize, outDataSize, outData);
            }
            const AudioObjectID ids[2] = {
                makeObjectID(idx, kSubKind_InputStream),
                makeObjectID(idx, kSubKind_OutputStream)
            };
            return writeArrayProperty(ids, 2, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyRelatedDevices: {
            const AudioObjectID id = makeObjectID(idx, kSubKind_Device);
            return writeArrayProperty(&id, 1, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyTransportType: {
            const UInt32 val = kAudioDeviceTransportTypeVirtual;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyClockDomain: {
            const UInt32 val = kClockDomain;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: {
            const UInt32 val = 1;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyDeviceIsRunning: {
            const UInt32 val = dev.ioRunning.load(std::memory_order_acquire) ? 1 : 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyIsHidden: {
            const UInt32 val = 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyZeroTimeStampPeriod: {
            const UInt32 val = dev.zeroTimeStampPeriod.load(std::memory_order_acquire);
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyBufferFrameSize: {
            const UInt32 val = dev.bufferFrameSize.load(std::memory_order_acquire);
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyBufferFrameSizeRange: {
            const AudioValueRange range{
                static_cast<Float64>(kMinBufferFrameSize),
                static_cast<Float64>(kMaxBufferFrameSize)
            };
            return writeScalarProperty(range, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyNominalSampleRate: {
            const Float64 rate = dev.sampleRate.load(std::memory_order_acquire);
            return writeScalarProperty(rate, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            std::array<AudioValueRange, kSupportedSampleRates.size()> ranges{};
            for (size_t i = 0; i < kSupportedSampleRates.size(); ++i) {
                ranges[i] = AudioValueRange{kSupportedSampleRates[i], kSupportedSampleRates[i]};
            }
            return writeArrayProperty(ranges.data(), ranges.size(), inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            const UInt32 channels[2] = {1, 2};
            return writeArrayProperty(channels, 2, inDataSize, outDataSize, outData);
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 needed = static_cast<UInt32>(
                offsetof(AudioChannelLayout, mChannelDescriptions) +
                dev.channels * sizeof(AudioChannelDescription));
            if (inDataSize < needed) {
                return kAudioHardwareBadPropertySizeError;
            }
            std::memset(outData, 0, needed);
            auto* layout = static_cast<AudioChannelLayout*>(outData);
            layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            layout->mChannelBitmap = 0;
            layout->mNumberChannelDescriptions = dev.channels;
            for (uint32_t ch = 0; ch < dev.channels; ++ch) {
                if (dev.channels == 2) {
                    layout->mChannelDescriptions[ch].mChannelLabel =
                        (ch == 0) ? kAudioChannelLabel_Left : kAudioChannelLabel_Right;
                } else {
                    layout->mChannelDescriptions[ch].mChannelLabel =
                        kAudioChannelLabel_Discrete_0 | ch;
                }
            }
            *outDataSize = needed;
            return kAudioHardwareNoError;
        }
        case kAudioDevicePropertyStreamConfiguration: {
            const UInt32 needed = static_cast<UInt32>(
                offsetof(AudioBufferList, mBuffers) + sizeof(AudioBuffer));
            if (inDataSize < needed) {
                return kAudioHardwareBadPropertySizeError;
            }
            auto* abl = static_cast<AudioBufferList*>(outData);
            abl->mNumberBuffers = 1;
            abl->mBuffers[0].mNumberChannels = dev.channels;
            abl->mBuffers[0].mDataByteSize = 0;
            abl->mBuffers[0].mData = nullptr;
            *outDataSize = needed;
            return kAudioHardwareNoError;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus requestDeviceConfigChange(CableDevice& dev,
                                   Float64 requestedRate,
                                   bool applyPhysicalFormat = false,
                                   bool isInputStream = false,
                                   PhysicalFormatKind formatKind = PhysicalFormatKind::Float32) noexcept {
    Float64 canonicalRate = 0.0;
    if (!isSupportedSampleRate(requestedRate, &canonicalRate)) {
        return kAudioDeviceUnsupportedFormatError;
    }

    const Float64 currentRate = dev.sampleRate.load(std::memory_order_acquire);
    const bool rateChanged = (std::fabs(currentRate - canonicalRate) >= 0.5);

    if (!rateChanged && !applyPhysicalFormat) {
        return kAudioHardwareNoError;
    }

    AudioServerPlugInHostRef host = gState.host.load(std::memory_order_acquire);
    if (host == nullptr || host->RequestDeviceConfigurationChange == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }

    UInt64 changeAction = static_cast<UInt64>(std::llround(canonicalRate));
    if (applyPhysicalFormat) {
        changeAction |= isInputStream ? kConfigFlagApplyInputFormat : kConfigFlagApplyOutputFormat;
        changeAction |= (static_cast<UInt64>(formatKind) << kConfigFormatShift);
    }

    return host->RequestDeviceConfigurationChange(
        host, makeObjectID(dev.index, kSubKind_Device), changeAction, nullptr);
}

OSStatus deviceSetPropertyData(CableDevice& dev,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               const void* inData) noexcept {
    if (!deviceHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioDevicePropertyNominalSampleRate: {
            if (inDataSize != sizeof(Float64) || inData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            const Float64 requestedRate = *static_cast<const Float64*>(inData);
            return requestDeviceConfigChange(dev, requestedRate);
        }
        case kAudioDevicePropertyBufferFrameSize: {
            if (inDataSize != sizeof(UInt32) || inData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            const UInt32 requested = *static_cast<const UInt32*>(inData);
            const UInt32 clamped = std::clamp(requested, kMinBufferFrameSize, kMaxBufferFrameSize);
            dev.bufferFrameSize.store(clamped, std::memory_order_release);
            notifyPropertyChanged(
                makeObjectID(dev.index, kSubKind_Device),
                kAudioDevicePropertyBufferFrameSize,
                kAudioObjectPropertyScopeGlobal);
            return kAudioHardwareNoError;
        }
        default:
            return kAudioHardwareUnsupportedOperationError;
    }
}

Boolean streamHasProperty(const AudioObjectPropertyAddress* addr) noexcept {
    if (!isMainOrWildcardElement(addr->mElement) || !isAnyStandardScope(addr->mScope)) {
        return false;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
        default:
            return false;
    }
}

OSStatus streamIsPropertySettable(const AudioObjectPropertyAddress* addr, Boolean* outIsSettable) noexcept {
    if (!streamHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outIsSettable = true;
            return kAudioHardwareNoError;
        default:
            *outIsSettable = false;
            return kAudioHardwareNoError;
    }
}

OSStatus streamGetPropertyDataSize(const AudioObjectPropertyAddress* addr, UInt32* outDataSize) noexcept {
    if (!streamHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
            *outDataSize = static_cast<UInt32>(
                kSupportedSampleRates.size() * sizeof(AudioStreamRangedDescription));
            return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outDataSize = static_cast<UInt32>(
                kSupportedSampleRates.size() * kSupportedPhysicalFormats.size() *
                sizeof(AudioStreamRangedDescription));
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus streamGetPropertyData(const CableDevice& dev,
                               bool isInput,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               UInt32* outDataSize,
                               void* outData) noexcept {
    if (!streamHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: {
            const AudioClassID cls = kAudioObjectClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyClass: {
            const AudioClassID cls = kAudioStreamClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwner: {
            const AudioObjectID owner = makeObjectID(dev.index, kSubKind_Device);
            return writeScalarProperty(owner, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive: {
            const bool active = isInput
                                    ? dev.inputStreamActive.load(std::memory_order_acquire)
                                    : dev.outputStreamActive.load(std::memory_order_acquire);
            const UInt32 val = active ? 1 : 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyDirection: {
            // Core Audio: 1 = Input, 0 = Output.
            const UInt32 val = isInput ? 1 : 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyTerminalType: {
            const UInt32 val = kAudioStreamTerminalTypeLine;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyStartingChannel: {
            const UInt32 val = 1;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyLatency: {
            const UInt32 val = 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyVirtualFormat: {
            const Float64 rate = dev.sampleRate.load(std::memory_order_acquire);
            const AudioStreamBasicDescription asbd =
                makeStreamFormat(rate, dev.channels, PhysicalFormatKind::Float32);
            return writeScalarProperty(asbd, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyPhysicalFormat: {
            const Float64 rate = dev.sampleRate.load(std::memory_order_acquire);
            const PhysicalFormatKind kind =
                isInput ? dev.inputPhysicalFormat.load(std::memory_order_acquire)
                        : dev.outputPhysicalFormat.load(std::memory_order_acquire);
            const AudioStreamBasicDescription asbd = makeStreamFormat(rate, dev.channels, kind);
            return writeScalarProperty(asbd, inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyAvailableVirtualFormats: {
            std::array<AudioStreamRangedDescription, kSupportedSampleRates.size()> formats{};
            for (size_t i = 0; i < kSupportedSampleRates.size(); ++i) {
                formats[i].mFormat = makeStreamFormat(
                    kSupportedSampleRates[i], dev.channels, PhysicalFormatKind::Float32);
                formats[i].mSampleRateRange =
                    AudioValueRange{kSupportedSampleRates[i], kSupportedSampleRates[i]};
            }
            return writeArrayProperty(formats.data(), formats.size(), inDataSize, outDataSize, outData);
        }
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            constexpr size_t kTotalFormats =
                kSupportedSampleRates.size() * kSupportedPhysicalFormats.size();
            std::array<AudioStreamRangedDescription, kTotalFormats> formats{};
            size_t outIdx = 0;
            for (PhysicalFormatKind kind : kSupportedPhysicalFormats) {
                for (Float64 rate : kSupportedSampleRates) {
                    formats[outIdx].mFormat = makeStreamFormat(rate, dev.channels, kind);
                    formats[outIdx].mSampleRateRange = AudioValueRange{rate, rate};
                    ++outIdx;
                }
            }
            return writeArrayProperty(formats.data(), formats.size(), inDataSize, outDataSize, outData);
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus streamSetPropertyData(CableDevice& dev,
                               bool isInput,
                               AudioObjectID streamID,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               const void* inData) noexcept {
    if (!streamHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioStreamPropertyIsActive: {
            if (inDataSize != sizeof(UInt32) || inData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            const bool active = (*static_cast<const UInt32*>(inData) != 0);
            if (isInput) {
                dev.inputStreamActive.store(active, std::memory_order_release);
            } else {
                dev.outputStreamActive.store(active, std::memory_order_release);
            }
            notifyPropertyChanged(streamID, kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal);
            return kAudioHardwareNoError;
        }
        case kAudioStreamPropertyVirtualFormat: {
            if (inDataSize != sizeof(AudioStreamBasicDescription) || inData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            const auto* req = static_cast<const AudioStreamBasicDescription*>(inData);
            PhysicalFormatKind matchedKind = PhysicalFormatKind::Float32;
            Float64 canonicalRate = 0.0;
            if (!matchStreamFormat(*req, dev.channels, false, &matchedKind, &canonicalRate)) {
                return kAudioDeviceUnsupportedFormatError;
            }
            return requestDeviceConfigChange(dev, canonicalRate);
        }
        case kAudioStreamPropertyPhysicalFormat: {
            if (inDataSize != sizeof(AudioStreamBasicDescription) || inData == nullptr) {
                return kAudioHardwareBadPropertySizeError;
            }
            const auto* req = static_cast<const AudioStreamBasicDescription*>(inData);
            PhysicalFormatKind matchedKind = PhysicalFormatKind::Float32;
            Float64 canonicalRate = 0.0;
            if (!matchStreamFormat(*req, dev.channels, true, &matchedKind, &canonicalRate)) {
                return kAudioDeviceUnsupportedFormatError;
            }

            const Float64 currentRate = dev.sampleRate.load(std::memory_order_acquire);
            const PhysicalFormatKind currentKind =
                isInput ? dev.inputPhysicalFormat.load(std::memory_order_acquire)
                        : dev.outputPhysicalFormat.load(std::memory_order_acquire);
            if (std::fabs(currentRate - canonicalRate) < 0.5 && currentKind == matchedKind) {
                return kAudioHardwareNoError;
            }

            // Always route physical format changes through RequestDeviceConfigurationChange so
            // coreaudiod quiesces IO and reallocates physical IO buffers safely before switching.
            return requestDeviceConfigChange(dev, canonicalRate, true, isInput, matchedKind);
        }
        default:
            return kAudioHardwareUnsupportedOperationError;
    }
}

Boolean volumeHasProperty(const AudioObjectPropertyAddress* addr) noexcept {
    if (!isMainOrWildcardElement(addr->mElement) || !isGlobalOrWildcardScope(addr->mScope)) {
        return false;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyDecibelRange:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            return true;
        default:
            return false;
    }
}

OSStatus volumeIsPropertySettable(const AudioObjectPropertyAddress* addr, Boolean* outIsSettable) noexcept {
    if (!volumeHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
            *outIsSettable = true;
            return kAudioHardwareNoError;
        default:
            *outIsSettable = false;
            return kAudioHardwareNoError;
    }
}

OSStatus volumeGetPropertyDataSize(const AudioObjectPropertyAddress* addr, UInt32* outDataSize) noexcept {
    if (!volumeHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
            *outDataSize = sizeof(AudioObjectPropertyScope);
            return kAudioHardwareNoError;
        case kAudioControlPropertyElement:
            *outDataSize = sizeof(AudioObjectPropertyElement);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelRange:
            *outDataSize = sizeof(AudioValueRange);
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus volumeGetPropertyData(const CableDevice& dev,
                               bool isInput,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               UInt32* outDataSize,
                               void* outData) noexcept {
    if (!volumeHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: {
            const AudioClassID cls = kAudioLevelControlClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyClass: {
            const AudioClassID cls = kAudioVolumeControlClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwner: {
            const AudioObjectID owner = makeObjectID(dev.index, kSubKind_Device);
            return writeScalarProperty(owner, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope: {
            const AudioObjectPropertyScope scope =
                isInput ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
            return writeScalarProperty(scope, inDataSize, outDataSize, outData);
        }
        case kAudioControlPropertyElement: {
            const AudioObjectPropertyElement elem = kAudioObjectPropertyElementMain;
            return writeScalarProperty(elem, inDataSize, outDataSize, outData);
        }
        case kAudioLevelControlPropertyScalarValue: {
            const Float32 val = isInput
                                    ? dev.inputVolume.load(std::memory_order_acquire)
                                    : dev.outputVolume.load(std::memory_order_acquire);
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        case kAudioLevelControlPropertyDecibelValue: {
            const Float32 scalar = isInput
                                       ? dev.inputVolume.load(std::memory_order_acquire)
                                       : dev.outputVolume.load(std::memory_order_acquire);
            const Float32 db = scalarToDecibels(scalar);
            return writeScalarProperty(db, inDataSize, outDataSize, outData);
        }
        case kAudioLevelControlPropertyDecibelRange: {
            const AudioValueRange range{
                static_cast<Float64>(kMinVolumeDecibels),
                static_cast<Float64>(kMaxVolumeDecibels)
            };
            return writeScalarProperty(range, inDataSize, outDataSize, outData);
        }
        case kAudioLevelControlPropertyConvertScalarToDecibels: {
            if (inDataSize < sizeof(Float32)) {
                return kAudioHardwareBadPropertySizeError;
            }
            const Float32 input = *static_cast<const Float32*>(outData);
            const Float32 db = scalarToDecibels(input);
            return writeScalarProperty(db, inDataSize, outDataSize, outData);
        }
        case kAudioLevelControlPropertyConvertDecibelsToScalar: {
            if (inDataSize < sizeof(Float32)) {
                return kAudioHardwareBadPropertySizeError;
            }
            const Float32 input = *static_cast<const Float32*>(outData);
            const Float32 scalar = decibelsToScalar(input);
            return writeScalarProperty(scalar, inDataSize, outDataSize, outData);
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus volumeSetPropertyData(CableDevice& dev,
                               bool isInput,
                               AudioObjectID controlID,
                               const AudioObjectPropertyAddress* addr,
                               UInt32 inDataSize,
                               const void* inData) noexcept {
    if (!volumeHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    if (inDataSize != sizeof(Float32) || inData == nullptr) {
        return kAudioHardwareBadPropertySizeError;
    }
    Float32 newScalar = 1.0f;
    if (addr->mSelector == kAudioLevelControlPropertyScalarValue) {
        newScalar = std::clamp(*static_cast<const Float32*>(inData), 0.0f, 1.0f);
    } else if (addr->mSelector == kAudioLevelControlPropertyDecibelValue) {
        newScalar = decibelsToScalar(*static_cast<const Float32*>(inData));
    } else {
        return kAudioHardwareUnsupportedOperationError;
    }

    if (isInput) {
        dev.inputVolume.store(newScalar, std::memory_order_release);
    } else {
        dev.outputVolume.store(newScalar, std::memory_order_release);
    }

    AudioServerPlugInHostRef host = gState.host.load(std::memory_order_acquire);
    if (host != nullptr && host->PropertiesChanged != nullptr) {
        const AudioObjectPropertyAddress changed[2] = {
            {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}
        };
        host->PropertiesChanged(host, controlID, 2, changed);
    }
    return kAudioHardwareNoError;
}

Boolean muteHasProperty(const AudioObjectPropertyAddress* addr) noexcept {
    if (!isMainOrWildcardElement(addr->mElement) || !isGlobalOrWildcardScope(addr->mScope)) {
        return false;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioBooleanControlPropertyValue:
            return true;
        default:
            return false;
    }
}

OSStatus muteIsPropertySettable(const AudioObjectPropertyAddress* addr, Boolean* outIsSettable) noexcept {
    if (!muteHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    *outIsSettable = (addr->mSelector == kAudioBooleanControlPropertyValue);
    return kAudioHardwareNoError;
}

OSStatus muteGetPropertyDataSize(const AudioObjectPropertyAddress* addr, UInt32* outDataSize) noexcept {
    if (!muteHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
            *outDataSize = sizeof(AudioObjectPropertyScope);
            return kAudioHardwareNoError;
        case kAudioControlPropertyElement:
            *outDataSize = sizeof(AudioObjectPropertyElement);
            return kAudioHardwareNoError;
        case kAudioBooleanControlPropertyValue:
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus muteGetPropertyData(const CableDevice& dev,
                             bool isInput,
                             const AudioObjectPropertyAddress* addr,
                             UInt32 inDataSize,
                             UInt32* outDataSize,
                             void* outData) noexcept {
    if (!muteHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass: {
            const AudioClassID cls = kAudioBooleanControlClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyClass: {
            const AudioClassID cls = kAudioMuteControlClassID;
            return writeScalarProperty(cls, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwner: {
            const AudioObjectID owner = makeObjectID(dev.index, kSubKind_Device);
            return writeScalarProperty(owner, inDataSize, outDataSize, outData);
        }
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope: {
            const AudioObjectPropertyScope scope =
                isInput ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
            return writeScalarProperty(scope, inDataSize, outDataSize, outData);
        }
        case kAudioControlPropertyElement: {
            const AudioObjectPropertyElement elem = kAudioObjectPropertyElementMain;
            return writeScalarProperty(elem, inDataSize, outDataSize, outData);
        }
        case kAudioBooleanControlPropertyValue: {
            const bool muted = isInput
                                   ? dev.inputMuted.load(std::memory_order_acquire)
                                   : dev.outputMuted.load(std::memory_order_acquire);
            const UInt32 val = muted ? 1 : 0;
            return writeScalarProperty(val, inDataSize, outDataSize, outData);
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

OSStatus muteSetPropertyData(CableDevice& dev,
                             bool isInput,
                             AudioObjectID controlID,
                             const AudioObjectPropertyAddress* addr,
                             UInt32 inDataSize,
                             const void* inData) noexcept {
    if (!muteHasProperty(addr)) {
        return kAudioHardwareUnknownPropertyError;
    }
    if (addr->mSelector != kAudioBooleanControlPropertyValue) {
        return kAudioHardwareUnsupportedOperationError;
    }
    if (inDataSize != sizeof(UInt32) || inData == nullptr) {
        return kAudioHardwareBadPropertySizeError;
    }
    const bool muted = (*static_cast<const UInt32*>(inData) != 0);
    if (isInput) {
        dev.inputMuted.store(muted, std::memory_order_release);
    } else {
        dev.outputMuted.store(muted, std::memory_order_release);
    }
    notifyPropertyChanged(controlID, kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal);
    return kAudioHardwareNoError;
}

// ============================================================================
// Property Dispatch Entry Points
// ============================================================================

Boolean Driver_HasProperty(AudioServerPlugInDriverRef inDriver,
                           AudioObjectID inObjectID,
                           pid_t inClientProcessID,
                           const AudioObjectPropertyAddress* inAddress) {
    (void)inClientProcessID;
    if (inDriver != gDriverRef || inAddress == nullptr) {
        return false;
    }
    const DecodedObject obj = decodeObjectID(inObjectID);
    if (!obj.valid) {
        return false;
    }
    if (obj.isPlugIn) {
        return plugInHasProperty(inAddress);
    }
    switch (obj.kind) {
        case kSubKind_Device: return deviceHasProperty(inAddress);
        case kSubKind_InputStream:
        case kSubKind_OutputStream: return streamHasProperty(inAddress);
        case kSubKind_OutputVolume:
        case kSubKind_InputVolume: return volumeHasProperty(inAddress);
        case kSubKind_OutputMute:
        case kSubKind_InputMute: return muteHasProperty(inAddress);
        default: return false;
    }
}

OSStatus Driver_IsPropertySettable(AudioServerPlugInDriverRef inDriver,
                                   AudioObjectID inObjectID,
                                   pid_t inClientProcessID,
                                   const AudioObjectPropertyAddress* inAddress,
                                   Boolean* outIsSettable) {
    (void)inClientProcessID;
    if (inDriver != gDriverRef || inAddress == nullptr || outIsSettable == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inObjectID);
    if (!obj.valid) {
        return kAudioHardwareBadObjectError;
    }
    if (obj.isPlugIn) {
        if (!plugInHasProperty(inAddress)) {
            return kAudioHardwareUnknownPropertyError;
        }
        *outIsSettable = false;
        return kAudioHardwareNoError;
    }
    switch (obj.kind) {
        case kSubKind_Device: return deviceIsPropertySettable(inAddress, outIsSettable);
        case kSubKind_InputStream:
        case kSubKind_OutputStream: return streamIsPropertySettable(inAddress, outIsSettable);
        case kSubKind_OutputVolume:
        case kSubKind_InputVolume: return volumeIsPropertySettable(inAddress, outIsSettable);
        case kSubKind_OutputMute:
        case kSubKind_InputMute: return muteIsPropertySettable(inAddress, outIsSettable);
        default: return kAudioHardwareBadObjectError;
    }
}

OSStatus Driver_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver,
                                    AudioObjectID inObjectID,
                                    pid_t inClientProcessID,
                                    const AudioObjectPropertyAddress* inAddress,
                                    UInt32 inQualifierDataSize,
                                    const void* inQualifierData,
                                    UInt32* outDataSize) {
    (void)inClientProcessID;
    (void)inQualifierDataSize;
    (void)inQualifierData;
    if (inDriver != gDriverRef || inAddress == nullptr || outDataSize == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inObjectID);
    if (!obj.valid) {
        return kAudioHardwareBadObjectError;
    }
    if (obj.isPlugIn) {
        return plugInGetPropertyDataSize(inAddress, outDataSize);
    }
    const CableDevice& dev = gState.cables[obj.cableIndex];
    switch (obj.kind) {
        case kSubKind_Device: return deviceGetPropertyDataSize(dev, inAddress, outDataSize);
        case kSubKind_InputStream:
        case kSubKind_OutputStream: return streamGetPropertyDataSize(inAddress, outDataSize);
        case kSubKind_OutputVolume:
        case kSubKind_InputVolume: return volumeGetPropertyDataSize(inAddress, outDataSize);
        case kSubKind_OutputMute:
        case kSubKind_InputMute: return muteGetPropertyDataSize(inAddress, outDataSize);
        default: return kAudioHardwareBadObjectError;
    }
}

OSStatus Driver_GetPropertyData(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress* inAddress,
                                UInt32 inQualifierDataSize,
                                const void* inQualifierData,
                                UInt32 inDataSize,
                                UInt32* outDataSize,
                                void* outData) {
    (void)inClientProcessID;
    if (inDriver != gDriverRef || inAddress == nullptr || outDataSize == nullptr ||
        (inDataSize > 0 && outData == nullptr)) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inObjectID);
    if (!obj.valid) {
        return kAudioHardwareBadObjectError;
    }
    if (obj.isPlugIn) {
        return plugInGetPropertyData(
            inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
    }
    const CableDevice& dev = gState.cables[obj.cableIndex];
    switch (obj.kind) {
        case kSubKind_Device:
            return deviceGetPropertyData(dev, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_InputStream:
            return streamGetPropertyData(dev, true, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_OutputStream:
            return streamGetPropertyData(dev, false, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_OutputVolume:
            return volumeGetPropertyData(dev, false, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_InputVolume:
            return volumeGetPropertyData(dev, true, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_OutputMute:
            return muteGetPropertyData(dev, false, inAddress, inDataSize, outDataSize, outData);
        case kSubKind_InputMute:
            return muteGetPropertyData(dev, true, inAddress, inDataSize, outDataSize, outData);
        default:
            return kAudioHardwareBadObjectError;
    }
}

OSStatus Driver_SetPropertyData(AudioServerPlugInDriverRef inDriver,
                                AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress* inAddress,
                                UInt32 inQualifierDataSize,
                                const void* inQualifierData,
                                UInt32 inDataSize,
                                const void* inData) {
    (void)inClientProcessID;
    (void)inQualifierDataSize;
    (void)inQualifierData;
    if (inDriver != gDriverRef || inAddress == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inObjectID);
    if (!obj.valid) {
        return kAudioHardwareBadObjectError;
    }
    if (obj.isPlugIn) {
        return plugInHasProperty(inAddress)
                   ? kAudioHardwareUnsupportedOperationError
                   : kAudioHardwareUnknownPropertyError;
    }
    CableDevice& dev = gState.cables[obj.cableIndex];
    switch (obj.kind) {
        case kSubKind_Device:
            return deviceSetPropertyData(dev, inAddress, inDataSize, inData);
        case kSubKind_InputStream:
            return streamSetPropertyData(dev, true, inObjectID, inAddress, inDataSize, inData);
        case kSubKind_OutputStream:
            return streamSetPropertyData(dev, false, inObjectID, inAddress, inDataSize, inData);
        case kSubKind_OutputVolume:
            return volumeSetPropertyData(dev, false, inObjectID, inAddress, inDataSize, inData);
        case kSubKind_InputVolume:
            return volumeSetPropertyData(dev, true, inObjectID, inAddress, inDataSize, inData);
        case kSubKind_OutputMute:
            return muteSetPropertyData(dev, false, inObjectID, inAddress, inDataSize, inData);
        case kSubKind_InputMute:
            return muteSetPropertyData(dev, true, inObjectID, inAddress, inDataSize, inData);
        default:
            return kAudioHardwareBadObjectError;
    }
}

// ============================================================================
// IO Lifecycle & Real-Time Operations
// ============================================================================

OSStatus Driver_StartIO(AudioServerPlugInDriverRef inDriver,
                        AudioObjectID inDeviceObjectID,
                        UInt32 inClientID) {
    (void)inClientID;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    CableDevice& dev = gState.cables[obj.cableIndex];
    bool startedNow = false;
    {
        std::lock_guard<std::mutex> lock(dev.controlMutex);
        if (dev.ioRefCount == 0) {
            const float outG = dev.outputMuted.load(std::memory_order_relaxed)
                                   ? 0.0f
                                   : dev.outputVolume.load(std::memory_order_relaxed);
            const float inG = dev.inputMuted.load(std::memory_order_relaxed)
                                  ? 0.0f
                                  : dev.inputVolume.load(std::memory_order_relaxed);
            dev.ring.reset(outG, inG);
            publishClockSnapshot(dev, dev.sampleRate.load(std::memory_order_relaxed), true);
            startedNow = true;
        }
        ++dev.ioRefCount;
        dev.ioRunning.store(true, std::memory_order_release);
    }

    if (startedNow) {
        notifyPropertyChanged(
            inDeviceObjectID, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal);
    }
    return kAudioHardwareNoError;
}

OSStatus Driver_StopIO(AudioServerPlugInDriverRef inDriver,
                       AudioObjectID inDeviceObjectID,
                       UInt32 inClientID) {
    (void)inClientID;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    CableDevice& dev = gState.cables[obj.cableIndex];
    bool stoppedNow = false;
    {
        std::lock_guard<std::mutex> lock(dev.controlMutex);
        if (dev.ioRefCount > 0) {
            --dev.ioRefCount;
            if (dev.ioRefCount == 0) {
                dev.ioRunning.store(false, std::memory_order_release);
                const float outG = dev.outputMuted.load(std::memory_order_relaxed)
                                       ? 0.0f
                                       : dev.outputVolume.load(std::memory_order_relaxed);
                const float inG = dev.inputMuted.load(std::memory_order_relaxed)
                                      ? 0.0f
                                      : dev.inputVolume.load(std::memory_order_relaxed);
                dev.ring.reset(outG, inG);
                stoppedNow = true;
            }
        }
    }

    if (stoppedNow) {
        notifyPropertyChanged(
            inDeviceObjectID, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal);
    }
    return kAudioHardwareNoError;
}

// Real-time safe: zero locks, zero heap allocations.
OSStatus Driver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inDeviceObjectID,
                                 UInt32 inClientID,
                                 Float64* outSampleTime,
                                 UInt64* outHostTime,
                                 UInt64* outSeed) {
    (void)inClientID;
    if (inDriver != gDriverRef || outSampleTime == nullptr ||
        outHostTime == nullptr || outSeed == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    const CableDevice& dev = gState.cables[obj.cableIndex];

    // Lock-free seqlock read of the clock anchor snapshot.
    uint64_t anchorHostTime = 0;
    double hostTicksPerFrame = 0.0;
    UInt32 periodFrames = zeroTimeStampPeriodForRate(kDefaultSampleRate);
    uint64_t seed = 1;
    for (;;) {
        const uint64_t seq1 = dev.clockSeq.load(std::memory_order_acquire);
        if ((seq1 & 1u) != 0u) {
            continue;
        }
        anchorHostTime = dev.clockAnchorHostTime.load(std::memory_order_relaxed);
        hostTicksPerFrame = dev.clockHostTicksPerFrame.load(std::memory_order_relaxed);
        periodFrames = dev.clockZeroTimeStampPeriod.load(std::memory_order_relaxed);
        seed = dev.clockSeed.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t seq2 = dev.clockSeq.load(std::memory_order_acquire);
        if (seq1 == seq2) {
            break;
        }
    }

    const uint64_t currentHostTime = mach_absolute_time();
    const double hostTicksPerPeriod =
        hostTicksPerFrame * static_cast<double>(periodFrames);

    uint64_t periods = 0;
    if (currentHostTime >= anchorHostTime && hostTicksPerPeriod > 0.0) {
        const double elapsedTicks = static_cast<double>(currentHostTime - anchorHostTime);
        periods = static_cast<uint64_t>(elapsedTicks / hostTicksPerPeriod);
    }

    const Float64 sampleTime =
        static_cast<Float64>(periods) * static_cast<Float64>(periodFrames);
    uint64_t hostTime =
        anchorHostTime +
        static_cast<uint64_t>(std::floor(static_cast<double>(periods) * hostTicksPerPeriod));
    if (hostTime > currentHostTime) {
        hostTime = currentHostTime;
    }

    *outSampleTime = sampleTime;
    *outHostTime = hostTime;
    *outSeed = seed;
    return kAudioHardwareNoError;
}

// Real-time safe: zero locks, zero heap allocations.
OSStatus Driver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver,
                                  AudioObjectID inDeviceObjectID,
                                  UInt32 inClientID,
                                  UInt32 inOperationID,
                                  Boolean* outWillDo,
                                  Boolean* outWillDoInPlace) {
    (void)inClientID;
    if (inDriver != gDriverRef || outWillDo == nullptr || outWillDoInPlace == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    switch (inOperationID) {
        case kAudioServerPlugInIOOperationReadInput:
        case kAudioServerPlugInIOOperationWriteMix:
            *outWillDo = true;
            *outWillDoInPlace = true;
            break;
        default:
            *outWillDo = false;
            *outWillDoInPlace = true;
            break;
    }
    return kAudioHardwareNoError;
}

// Real-time safe: zero locks, zero heap allocations.
OSStatus Driver_BeginIOOperation(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inDeviceObjectID,
                                 UInt32 inClientID,
                                 UInt32 inOperationID,
                                 UInt32 inIOBufferFrameSize,
                                 const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inClientID;
    (void)inOperationID;
    (void)inIOBufferFrameSize;
    (void)inIOCycleInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
}

// Real-time safe: zero locks, zero heap allocations.
OSStatus Driver_DoIOOperation(AudioServerPlugInDriverRef inDriver,
                              AudioObjectID inDeviceObjectID,
                              AudioObjectID inStreamObjectID,
                              UInt32 inClientID,
                              UInt32 inOperationID,
                              UInt32 inIOBufferFrameSize,
                              const AudioServerPlugInIOCycleInfo* inIOCycleInfo,
                              void* ioMainBuffer,
                              void* ioSecondaryBuffer) {
    (void)inStreamObjectID;
    (void)inClientID;
    (void)ioSecondaryBuffer;
    if (inDriver != gDriverRef || inIOCycleInfo == nullptr) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }

    CableDevice& dev = gState.cables[obj.cableIndex];
    const uint32_t channels = dev.channels;
    if (inOperationID == kAudioServerPlugInIOOperationWriteMix) {
        if (ioMainBuffer == nullptr) {
            return kAudioHardwareIllegalOperationError;
        }
        const bool muted =
            dev.outputMuted.load(std::memory_order_relaxed) ||
            !dev.outputStreamActive.load(std::memory_order_relaxed);
        const float vol = dev.outputVolume.load(std::memory_order_relaxed);
        const PhysicalFormatKind physKind =
            dev.outputPhysicalFormat.load(std::memory_order_relaxed);
        const double baseSampleTime = inIOCycleInfo->mOutputTime.mSampleTime;

        if (physKind == PhysicalFormatKind::Float32) {
            dev.ring.writeAt(
                baseSampleTime,
                static_cast<const float*>(ioMainBuffer),
                inIOBufferFrameSize,
                channels,
                vol,
                muted);
        } else {
            const uint8_t* srcBytes = static_cast<const uint8_t*>(ioMainBuffer);
            const size_t bytesPerFrame = static_cast<size_t>(bytesPerSampleForKind(physKind)) * channels;
            float scratch[kConvertChunkFrames * LoopbackRingBuffer::kMaxChannels];
            uint32_t offset = 0;
            while (offset < inIOBufferFrameSize) {
                const uint32_t chunk = std::min(inIOBufferFrameSize - offset, kConvertChunkFrames);
                if (!muted) {
                    decodePhysicalToFloat(
                        physKind,
                        srcBytes + static_cast<size_t>(offset) * bytesPerFrame,
                        scratch,
                        static_cast<size_t>(chunk) * channels);
                }
                dev.ring.writeAt(
                    baseSampleTime + static_cast<double>(offset),
                    scratch,
                    chunk,
                    channels,
                    vol,
                    muted);
                offset += chunk;
            }
        }
        return kAudioHardwareNoError;
    }

    if (inOperationID == kAudioServerPlugInIOOperationReadInput) {
        if (ioMainBuffer == nullptr) {
            return kAudioHardwareIllegalOperationError;
        }
        const bool muted =
            dev.inputMuted.load(std::memory_order_relaxed) ||
            !dev.inputStreamActive.load(std::memory_order_relaxed);
        const float vol = dev.inputVolume.load(std::memory_order_relaxed);
        const PhysicalFormatKind physKind =
            dev.inputPhysicalFormat.load(std::memory_order_relaxed);
        const double baseSampleTime = inIOCycleInfo->mInputTime.mSampleTime;

        if (physKind == PhysicalFormatKind::Float32) {
            dev.ring.readAt(
                baseSampleTime,
                static_cast<float*>(ioMainBuffer),
                inIOBufferFrameSize,
                channels,
                vol,
                muted);
        } else {
            uint8_t* dstBytes = static_cast<uint8_t*>(ioMainBuffer);
            const size_t bytesPerFrame = static_cast<size_t>(bytesPerSampleForKind(physKind)) * channels;
            float scratch[kConvertChunkFrames * LoopbackRingBuffer::kMaxChannels];
            uint32_t offset = 0;
            while (offset < inIOBufferFrameSize) {
                const uint32_t chunk = std::min(inIOBufferFrameSize - offset, kConvertChunkFrames);
                dev.ring.readAt(
                    baseSampleTime + static_cast<double>(offset),
                    scratch,
                    chunk,
                    channels,
                    vol,
                    muted);
                encodeFloatToPhysical(
                    physKind,
                    scratch,
                    dstBytes + static_cast<size_t>(offset) * bytesPerFrame,
                    static_cast<size_t>(chunk) * channels);
                offset += chunk;
            }
        }
        return kAudioHardwareNoError;
    }

    return kAudioHardwareNoError;
}

// Real-time safe: zero locks, zero heap allocations.
OSStatus Driver_EndIOOperation(AudioServerPlugInDriverRef inDriver,
                               AudioObjectID inDeviceObjectID,
                               UInt32 inClientID,
                               UInt32 inOperationID,
                               UInt32 inIOBufferFrameSize,
                               const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inClientID;
    (void)inOperationID;
    (void)inIOBufferFrameSize;
    (void)inIOCycleInfo;
    if (inDriver != gDriverRef) {
        return kAudioHardwareIllegalOperationError;
    }
    const DecodedObject obj = decodeObjectID(inDeviceObjectID);
    if (!obj.valid || obj.isPlugIn || obj.kind != kSubKind_Device) {
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareNoError;
}

} // namespace

extern "C" __attribute__((visibility("default")))
void* PatchRibbonCableMain(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID) {
    (void)inAllocator;
    if (inRequestedTypeUUID == nullptr ||
        !CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return nullptr;
    }
    Driver_AddRef(gDriverRef);
    return gDriverRef;
}
