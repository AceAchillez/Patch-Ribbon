#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

extern "C" void* PatchRibbonCableMain(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);

namespace {

int gFailures = 0;

void checkImpl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

struct MockHostState {
    uint32_t propertiesChangedCalls = 0;
    uint32_t configChangeRequests = 0;
    AudioObjectID lastConfigDevice = kAudioObjectUnknown;
    UInt64 lastConfigAction = 0;
    void* lastConfigInfo = nullptr;
};

MockHostState gMockHostState;

OSStatus Mock_PropertiesChanged(AudioServerPlugInHostRef inHost,
                                AudioObjectID inObjectID,
                                UInt32 inNumberAddresses,
                                const AudioObjectPropertyAddress inAddresses[]) {
    (void)inHost;
    (void)inObjectID;
    (void)inNumberAddresses;
    (void)inAddresses;
    ++gMockHostState.propertiesChangedCalls;
    return kAudioHardwareNoError;
}

OSStatus Mock_CopyFromStorage(AudioServerPlugInHostRef inHost,
                              CFStringRef inKey,
                              CFPropertyListRef* outData) {
    (void)inHost;
    (void)inKey;
    if (outData != nullptr) {
        *outData = nullptr;
    }
    return kAudioHardwareUnknownPropertyError;
}

OSStatus Mock_WriteToStorage(AudioServerPlugInHostRef inHost,
                             CFStringRef inKey,
                             CFPropertyListRef inData) {
    (void)inHost;
    (void)inKey;
    (void)inData;
    return kAudioHardwareNoError;
}

OSStatus Mock_DeleteFromStorage(AudioServerPlugInHostRef inHost, CFStringRef inKey) {
    (void)inHost;
    (void)inKey;
    return kAudioHardwareNoError;
}

OSStatus Mock_RequestDeviceConfigurationChange(AudioServerPlugInHostRef inHost,
                                               AudioObjectID inDeviceObjectID,
                                               UInt64 inChangeAction,
                                               void* inChangeInfo) {
    (void)inHost;
    ++gMockHostState.configChangeRequests;
    gMockHostState.lastConfigDevice = inDeviceObjectID;
    gMockHostState.lastConfigAction = inChangeAction;
    gMockHostState.lastConfigInfo = inChangeInfo;
    return kAudioHardwareNoError;
}

const AudioServerPlugInHostInterface gMockHost = {
    Mock_PropertiesChanged,
    Mock_CopyFromStorage,
    Mock_WriteToStorage,
    Mock_DeleteFromStorage,
    Mock_RequestDeviceConfigurationChange
};

std::string cfStringToStdString(CFStringRef str) {
    if (str == nullptr) {
        return {};
    }
    const CFIndex length = CFStringGetLength(str);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string result(static_cast<size_t>(maxSize), '\0');
    if (!CFStringGetCString(str, result.data(), maxSize, kCFStringEncodingUTF8)) {
        return {};
    }
    result.resize(std::strlen(result.c_str()));
    return result;
}

std::string getStringProp(AudioServerPlugInDriverRef driver,
                          AudioObjectID obj,
                          AudioObjectPropertySelector selector) {
    AudioObjectPropertyAddress addr{
        selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    CFStringRef str = nullptr;
    UInt32 outSize = 0;
    const OSStatus st = (*driver)->GetPropertyData(
        driver, obj, 0, &addr, 0, nullptr, sizeof(str), &outSize, &str);
    CHECK(st == kAudioHardwareNoError);
    CHECK(outSize == sizeof(CFStringRef));
    CHECK(str != nullptr);
    std::string out = cfStringToStdString(str);
    if (str != nullptr) {
        CFRelease(str);
    }
    return out;
}

template <typename T>
T getScalarProp(AudioServerPlugInDriverRef driver,
                AudioObjectID obj,
                AudioObjectPropertySelector selector,
                AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    AudioObjectPropertyAddress addr{selector, scope, kAudioObjectPropertyElementMain};
    T value{};
    UInt32 outSize = 0;
    const OSStatus st = (*driver)->GetPropertyData(
        driver, obj, 0, &addr, 0, nullptr, sizeof(T), &outSize, &value);
    CHECK(st == kAudioHardwareNoError);
    CHECK(outSize == sizeof(T));
    return value;
}

template <typename T>
std::vector<T> getArrayProp(AudioServerPlugInDriverRef driver,
                            AudioObjectID obj,
                            AudioObjectPropertySelector selector,
                            AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    AudioObjectPropertyAddress addr{selector, scope, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    OSStatus st = (*driver)->GetPropertyDataSize(driver, obj, 0, &addr, 0, nullptr, &size);
    CHECK(st == kAudioHardwareNoError);
    std::vector<T> out(size / sizeof(T));
    UInt32 outSize = 0;
    st = (*driver)->GetPropertyData(
        driver, obj, 0, &addr, 0, nullptr, size, &outSize, out.data());
    CHECK(st == kAudioHardwareNoError);
    out.resize(outSize / sizeof(T));
    return out;
}

AudioServerPlugInIOCycleInfo makeCycleInfo(Float64 sampleTime, UInt32 blockFrames = 512) {
    AudioServerPlugInIOCycleInfo info{};
    info.mIOCycleCounter = 1;
    info.mNominalIOBufferFrameSize = blockFrames;
    info.mCurrentTime.mSampleTime = sampleTime;
    info.mCurrentTime.mFlags = kAudioTimeStampSampleTimeValid;
    info.mInputTime.mSampleTime = sampleTime;
    info.mInputTime.mFlags = kAudioTimeStampSampleTimeValid;
    info.mOutputTime.mSampleTime = sampleTime;
    info.mOutputTime.mFlags = kAudioTimeStampSampleTimeValid;
    return info;
}

void verifySilence(const std::vector<float>& buf) {
    for (float s : buf) {
        if (s != 0.0f) {
            CHECK(s == 0.0f);
            return;
        }
    }
}

AudioStreamBasicDescription makeExpectedFormat(Float64 rate,
                                               UInt32 channels,
                                               UInt32 bitsPerChannel,
                                               bool isFloat) {
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = rate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = static_cast<AudioFormatFlags>(isFloat ? kAudioFormatFlagIsFloat : kAudioFormatFlagIsSignedInteger) |
                        static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeEndian) |
                        static_cast<AudioFormatFlags>(kAudioFormatFlagIsPacked);
    asbd.mBitsPerChannel = bitsPerChannel;
    asbd.mBytesPerFrame = (bitsPerChannel / 8) * channels;
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerPacket = asbd.mBytesPerFrame;
    asbd.mChannelsPerFrame = channels;
    return asbd;
}

// Helper to switch a stream's physical format via RequestDeviceConfigurationChange +
// PerformDeviceConfigurationChange (matching real coreaudiod behavior).
void applyPhysicalFormatChange(AudioServerPlugInDriverRef driver,
                               AudioObjectID devID,
                               AudioObjectID streamID,
                               const AudioStreamBasicDescription& req) {
    AudioObjectPropertyAddress physAddr{
        kAudioStreamPropertyPhysicalFormat,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    const auto current = getScalarProp<AudioStreamBasicDescription>(
        driver, streamID, kAudioStreamPropertyPhysicalFormat);
    const bool expectChange = (std::memcmp(&current, &req, sizeof(req)) != 0);

    const uint32_t prevReqs = gMockHostState.configChangeRequests;
    CHECK((*driver)->SetPropertyData(
              driver, streamID, 0, &physAddr, 0, nullptr, sizeof(req), &req) ==
          kAudioHardwareNoError);
    if (expectChange) {
        CHECK(gMockHostState.configChangeRequests == prevReqs + 1);
        CHECK(gMockHostState.lastConfigDevice == devID);
        CHECK((*driver)->PerformDeviceConfigurationChange(
                  driver,
                  gMockHostState.lastConfigDevice,
                  gMockHostState.lastConfigAction,
                  gMockHostState.lastConfigInfo) == kAudioHardwareNoError);
    }
    const auto got = getScalarProp<AudioStreamBasicDescription>(
        driver, streamID, kAudioStreamPropertyPhysicalFormat);
    CHECK(std::memcmp(&got, &req, sizeof(req)) == 0);
}

void writeInt24Sample(uint8_t* p, int32_t v) {
    const uint32_t u = static_cast<uint32_t>(v);
    p[0] = static_cast<uint8_t>(u & 0xFFU);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((u >> 16) & 0xFFU);
}

int32_t readInt24Sample(const uint8_t* p) {
    const uint32_t u = static_cast<uint32_t>(p[0]) |
                       (static_cast<uint32_t>(p[1]) << 8) |
                       (static_cast<uint32_t>(p[2]) << 16);
    return (u & 0x00800000U) ? static_cast<int32_t>(u | 0xFF000000U) : static_cast<int32_t>(u);
}

void verifyTrailingGuardIntact(const std::vector<uint8_t>& buf, size_t payloadBytes) {
    for (size_t i = payloadBytes; i < buf.size(); ++i) {
        if (buf[i] != 0xA5) {
            CHECK(buf[i] == 0xA5);
            return;
        }
    }
}

void verifyChannelSeparation(AudioServerPlugInDriverRef driver,
                             AudioObjectID devID,
                             AudioObjectID inStreamID,
                             AudioObjectID outStreamID,
                             UInt32 channels,
                             Float64 sampleRate,
                             Float64 baseSampleTime) {
    constexpr UInt32 kBlockFrames = 512;
    std::vector<float> writeBuf(static_cast<size_t>(kBlockFrames) * channels, 0.0f);
    std::vector<float> readBuf(static_cast<size_t>(kBlockFrames) * channels, 0.0f);

    // Part A: Unique per-channel signals simultaneously -> verify bit-exact loopback on every channel.
    for (UInt32 f = 0; f < kBlockFrames; ++f) {
        for (UInt32 ch = 0; ch < channels; ++ch) {
            const float freq = 220.0f * static_cast<float>(ch + 1);
            const float phase =
                2.0f * 3.14159265358979323846f * freq * static_cast<float>(f) /
                static_cast<float>(sampleRate);
            const float amp = 0.25f + 0.08f * static_cast<float>(ch);
            writeBuf[f * channels + ch] = amp * std::sin(phase) + 0.01f * static_cast<float>(ch + 1);
        }
    }

    {
        auto cycle = makeCycleInfo(baseSampleTime, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devID,
                  outStreamID,
                  1,
                  kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames,
                  &cycle,
                  writeBuf.data(),
                  nullptr) == kAudioHardwareNoError);
        std::fill(readBuf.begin(), readBuf.end(), -99.0f);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devID,
                  inStreamID,
                  1,
                  kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames,
                  &cycle,
                  readBuf.data(),
                  nullptr) == kAudioHardwareNoError);
        CHECK(std::memcmp(writeBuf.data(), readBuf.data(), writeBuf.size() * sizeof(float)) == 0);
    }

    // Part B: Single-channel excitation -> verify zero crosstalk on every other channel.
    for (UInt32 activeCh = 0; activeCh < channels; ++activeCh) {
        std::fill(writeBuf.begin(), writeBuf.end(), 0.0f);
        for (UInt32 f = 0; f < kBlockFrames; ++f) {
            writeBuf[f * channels + activeCh] =
                0.5f * std::cos(0.1f * static_cast<float>(f) + static_cast<float>(activeCh));
        }

        const Float64 t = baseSampleTime + static_cast<Float64>((activeCh + 1) * kBlockFrames);
        auto cycle = makeCycleInfo(t, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devID,
                  outStreamID,
                  1,
                  kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames,
                  &cycle,
                  writeBuf.data(),
                  nullptr) == kAudioHardwareNoError);
        std::fill(readBuf.begin(), readBuf.end(), 1.0f);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devID,
                  inStreamID,
                  1,
                  kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames,
                  &cycle,
                  readBuf.data(),
                  nullptr) == kAudioHardwareNoError);

        for (UInt32 f = 0; f < kBlockFrames; ++f) {
            for (UInt32 ch = 0; ch < channels; ++ch) {
                const float got = readBuf[f * channels + ch];
                if (ch == activeCh) {
                    if (got != writeBuf[f * channels + ch]) {
                        CHECK(got == writeBuf[f * channels + ch]);
                        return;
                    }
                } else {
                    if (got != 0.0f) {
                        CHECK(got == 0.0f);
                        return;
                    }
                }
            }
        }
    }
}

// Verify physical Int24 packed (3 bytes/sample) multi-channel separation with trailing guard bytes.
void verifyInt24ChannelSeparation(AudioServerPlugInDriverRef driver,
                                  AudioObjectID devID,
                                  AudioObjectID inStreamID,
                                  AudioObjectID outStreamID,
                                  UInt32 channels,
                                  Float64 baseSampleTime) {
    constexpr UInt32 kBlockFrames = 512;
    constexpr size_t kGuardBytes = 64;
    const size_t payloadBytes = static_cast<size_t>(kBlockFrames) * channels * 3;
    std::vector<uint8_t> writeBytes(payloadBytes + kGuardBytes, 0xA5);
    std::vector<uint8_t> readBytes(payloadBytes + kGuardBytes, 0xA5);

    for (UInt32 activeCh = 0; activeCh < channels; ++activeCh) {
        std::memset(writeBytes.data(), 0, payloadBytes);
        for (UInt32 f = 0; f < kBlockFrames; ++f) {
            const int32_t sample =
                static_cast<int32_t>(4000000.0 * std::sin(0.07 * static_cast<double>(f + activeCh)));
            writeInt24Sample(writeBytes.data() + (static_cast<size_t>(f) * channels + activeCh) * 3, sample);
        }

        const Float64 t = baseSampleTime + static_cast<Float64>(activeCh * kBlockFrames);
        auto cycle = makeCycleInfo(t, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver, devID, outStreamID, 1, kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames, &cycle, writeBytes.data(), nullptr) == kAudioHardwareNoError);
        std::memset(readBytes.data(), 0x55, payloadBytes);
        CHECK((*driver)->DoIOOperation(
                  driver, devID, inStreamID, 1, kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames, &cycle, readBytes.data(), nullptr) == kAudioHardwareNoError);

        CHECK(std::memcmp(writeBytes.data(), readBytes.data(), payloadBytes) == 0);
        verifyTrailingGuardIntact(writeBytes, payloadBytes);
        verifyTrailingGuardIntact(readBytes, payloadBytes);
    }
}

void verifyZeroTimeStampMonotonic(AudioServerPlugInDriverRef driver,
                                  AudioObjectID devID,
                                  Float64 sampleRate) {
    const UInt32 period =
        getScalarProp<UInt32>(driver, devID, kAudioDevicePropertyZeroTimeStampPeriod);
    const UInt32 expectedPeriod = (sampleRate > 120000.0) ? 16384 : ((sampleRate > 60000.0) ? 8192 : 4096);
    CHECK(period == expectedPeriod);

    Float64 s1 = 0.0, s2 = 0.0, s3 = 0.0;
    UInt64 h1 = 0, h2 = 0, h3 = 0;
    UInt64 seed1 = 0, seed2 = 0, seed3 = 0;
    CHECK((*driver)->GetZeroTimeStamp(driver, devID, 1, &s1, &h1, &seed1) == kAudioHardwareNoError);
    CHECK((*driver)->GetZeroTimeStamp(driver, devID, 1, &s2, &h2, &seed2) == kAudioHardwareNoError);
    CHECK(s2 >= s1);
    CHECK(h2 >= h1);
    CHECK(seed2 == seed1);

    // Every supported rate has an 85.3-92.9 ms zero-timestamp period, so 115 ms advances >= 1 period.
    std::this_thread::sleep_for(std::chrono::milliseconds(115));
    CHECK((*driver)->GetZeroTimeStamp(driver, devID, 1, &s3, &h3, &seed3) == kAudioHardwareNoError);
    const uint64_t nowAfter = mach_absolute_time();
    CHECK(s3 > s1);
    CHECK(h3 > h1);
    CHECK(h3 <= nowAfter);
    CHECK(seed3 == seed1);
    CHECK(std::fmod(s3, static_cast<Float64>(period)) == 0.0);
}

void verifyChannelLayoutAndStreamConfig(AudioServerPlugInDriverRef driver,
                                        AudioObjectID devID,
                                        UInt32 expectedChannels) {
    // StreamConfiguration on Input and Output scopes.
    for (AudioObjectPropertyScope scope :
         {kAudioObjectPropertyScopeInput, kAudioObjectPropertyScopeOutput}) {
        AudioObjectPropertyAddress addr{
            kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain
        };
        UInt32 size = 0;
        CHECK((*driver)->GetPropertyDataSize(driver, devID, 0, &addr, 0, nullptr, &size) ==
              kAudioHardwareNoError);
        CHECK(size == sizeof(AudioBufferList));
        AudioBufferList abl{};
        UInt32 outSize = 0;
        CHECK((*driver)->GetPropertyData(driver, devID, 0, &addr, 0, nullptr, size, &outSize, &abl) ==
              kAudioHardwareNoError);
        CHECK(abl.mNumberBuffers == 1);
        CHECK(abl.mBuffers[0].mNumberChannels == expectedChannels);
    }

    // PreferredChannelLayout.
    AudioObjectPropertyAddress layoutAddr{
        kAudioDevicePropertyPreferredChannelLayout,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };
    UInt32 layoutSize = 0;
    CHECK((*driver)->GetPropertyDataSize(driver, devID, 0, &layoutAddr, 0, nullptr, &layoutSize) ==
          kAudioHardwareNoError);
    const UInt32 expectedSize = static_cast<UInt32>(
        offsetof(AudioChannelLayout, mChannelDescriptions) +
        expectedChannels * sizeof(AudioChannelDescription));
    CHECK(layoutSize == expectedSize);

    std::vector<uint8_t> layoutBytes(layoutSize, 0);
    UInt32 outSize = 0;
    CHECK((*driver)->GetPropertyData(
              driver, devID, 0, &layoutAddr, 0, nullptr, layoutSize, &outSize, layoutBytes.data()) ==
          kAudioHardwareNoError);
    const auto* layout = reinterpret_cast<const AudioChannelLayout*>(layoutBytes.data());
    CHECK(layout->mChannelLayoutTag == kAudioChannelLayoutTag_UseChannelDescriptions);
    CHECK(layout->mNumberChannelDescriptions == expectedChannels);
    if (expectedChannels == 2) {
        CHECK(layout->mChannelDescriptions[0].mChannelLabel == kAudioChannelLabel_Left);
        CHECK(layout->mChannelDescriptions[1].mChannelLabel == kAudioChannelLabel_Right);
    } else {
        for (UInt32 ch = 0; ch < expectedChannels; ++ch) {
            CHECK(layout->mChannelDescriptions[ch].mChannelLabel ==
                  (kAudioChannelLabel_Discrete_0 | ch));
        }
    }
}

} // namespace

int main() {
    // Isolate test from any machine-installed /Library/Application Support/PatchRibbon/cable.json
    // so Phase 1 tests the clean default fallback (2 cables x 2ch).
    setenv("PATCH_RIBBON_CABLE_CONFIG", "/tmp/patchribbon_nonexistent_test_config_0000.json", 1);

    // 1. Factory entry point validation.
    CFUUIDRef bogusUUID = CFUUIDCreate(kCFAllocatorDefault);
    CHECK(PatchRibbonCableMain(kCFAllocatorDefault, bogusUUID) == nullptr);
    CFRelease(bogusUUID);

    void* rawFactory = PatchRibbonCableMain(kCFAllocatorDefault, kAudioServerPlugInTypeUUID);
    CHECK(rawFactory != nullptr);
    if (rawFactory == nullptr) {
        return 1;
    }

    auto factoryRef = static_cast<AudioServerPlugInDriverRef>(rawFactory);
    void* queried = nullptr;
    const HRESULT qi = (*factoryRef)->QueryInterface(
        factoryRef, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID), &queried);
    CHECK(qi == S_OK);
    CHECK(queried != nullptr);
    auto driver = static_cast<AudioServerPlugInDriverRef>(queried);

    CHECK((*driver)->Initialize(driver, &gMockHost) == kAudioHardwareNoError);

    // 2. Default 2-cable x 2-channel enumeration & metadata verification.
    CHECK(getStringProp(driver, kAudioObjectPlugInObject, kAudioObjectPropertyManufacturer) ==
          "Patch Ribbon");

    const auto devices =
        getArrayProp<AudioObjectID>(driver, kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList);
    CHECK(devices.size() == 2);
    if (devices.size() < 2) {
        return 1;
    }

    const AudioObjectID devA = devices[0];
    const AudioObjectID devB = devices[1];

    CHECK(getStringProp(driver, devA, kAudioObjectPropertyName) == "Patch Ribbon Cable A");
    CHECK(getStringProp(driver, devB, kAudioObjectPropertyName) == "Patch Ribbon Cable B");
    CHECK(getStringProp(driver, devA, kAudioDevicePropertyDeviceUID) == "com.patchribbon.cable.a");
    CHECK(getStringProp(driver, devB, kAudioDevicePropertyDeviceUID) == "com.patchribbon.cable.b");
    CHECK(getStringProp(driver, devA, kAudioObjectPropertyManufacturer) == "Patch Ribbon");
    CHECK(getStringProp(driver, devA, kAudioDevicePropertyModelUID) == "com.patchribbon.cable.model");
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyTransportType) ==
          kAudioDeviceTransportTypeVirtual);
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyLatency) == 0);
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertySafetyOffset) == 0);
    CHECK(getScalarProp<Float64>(driver, devA, kAudioDevicePropertyNominalSampleRate) == 48000.0);

    verifyChannelLayoutAndStreamConfig(driver, devA, 2);

    // Available sample rates check (all 6 rates).
    constexpr std::array<Float64, 6> kAllRates = {
        44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0
    };
    {
        const auto rateRanges = getArrayProp<AudioValueRange>(
            driver, devA, kAudioDevicePropertyAvailableNominalSampleRates);
        CHECK(rateRanges.size() == kAllRates.size());
        for (size_t i = 0; i < std::min(rateRanges.size(), kAllRates.size()); ++i) {
            CHECK(rateRanges[i].mMinimum == kAllRates[i]);
            CHECK(rateRanges[i].mMaximum == kAllRates[i]);
        }
    }

    // UID translation check.
    {
        AudioObjectPropertyAddress addr{
            kAudioPlugInPropertyTranslateUIDToDevice,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        CFStringRef uidA = CFSTR("com.patchribbon.cable.a");
        AudioObjectID translated = kAudioObjectUnknown;
        UInt32 outSize = 0;
        CHECK((*driver)->GetPropertyData(
                  driver,
                  kAudioObjectPlugInObject,
                  0,
                  &addr,
                  sizeof(uidA),
                  &uidA,
                  sizeof(translated),
                  &outSize,
                  &translated) == kAudioHardwareNoError);
        CHECK(translated == devA);

        CFStringRef unknownUID = CFSTR("com.patchribbon.cable.nonexistent");
        CHECK((*driver)->GetPropertyData(
                  driver,
                  kAudioObjectPlugInObject,
                  0,
                  &addr,
                  sizeof(unknownUID),
                  &unknownUID,
                  sizeof(translated),
                  &outSize,
                  &translated) == kAudioHardwareNoError);
        CHECK(translated == kAudioObjectUnknown);
    }

    // Stream & format checks (virtual Float32 x 6 rates, physical 4 bit depths x 6 rates = 24).
    const auto inStreams = getArrayProp<AudioObjectID>(
        driver, devA, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
    const auto outStreams = getArrayProp<AudioObjectID>(
        driver, devA, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
    CHECK(inStreams.size() == 1);
    CHECK(outStreams.size() == 1);

    const AudioObjectID inStreamA = inStreams[0];
    const AudioObjectID outStreamA = outStreams[0];
    CHECK(getScalarProp<UInt32>(driver, inStreamA, kAudioStreamPropertyDirection) == 1);
    CHECK(getScalarProp<UInt32>(driver, outStreamA, kAudioStreamPropertyDirection) == 0);

    const auto availVirt = getArrayProp<AudioStreamRangedDescription>(
        driver, outStreamA, kAudioStreamPropertyAvailableVirtualFormats);
    const auto availPhys = getArrayProp<AudioStreamRangedDescription>(
        driver, outStreamA, kAudioStreamPropertyAvailablePhysicalFormats);
    CHECK(availVirt.size() == 6);
    CHECK(availPhys.size() == 24);

    const auto inFmt =
        getScalarProp<AudioStreamBasicDescription>(driver, inStreamA, kAudioStreamPropertyVirtualFormat);
    CHECK(inFmt.mSampleRate == 48000.0);
    CHECK(inFmt.mFormatID == kAudioFormatLinearPCM);
    CHECK((inFmt.mFormatFlags & kAudioFormatFlagIsFloat) != 0);
    CHECK((inFmt.mFormatFlags & kAudioFormatFlagIsPacked) != 0);
    CHECK((inFmt.mFormatFlags & kAudioFormatFlagIsNonInterleaved) == 0);
    CHECK(inFmt.mBitsPerChannel == 32);
    CHECK(inFmt.mChannelsPerFrame == 2);

    // Buffer frame size range check.
    const auto frameRange =
        getScalarProp<AudioValueRange>(driver, devA, kAudioDevicePropertyBufferFrameSizeRange);
    CHECK(frameRange.mMinimum == 16.0);
    CHECK(frameRange.mMaximum == 4096.0);

    // Control list check.
    const auto outControls = getArrayProp<AudioObjectID>(
        driver, devA, kAudioObjectPropertyControlList, kAudioObjectPropertyScopeOutput);
    const auto inControls = getArrayProp<AudioObjectID>(
        driver, devA, kAudioObjectPropertyControlList, kAudioObjectPropertyScopeInput);
    CHECK(outControls.size() == 2);
    CHECK(inControls.size() == 2);

    AudioObjectID outVolID = kAudioObjectUnknown;
    AudioObjectID outMuteID = kAudioObjectUnknown;
    for (AudioObjectID cid : outControls) {
        const AudioClassID cls = getScalarProp<AudioClassID>(driver, cid, kAudioObjectPropertyClass);
        if (cls == kAudioVolumeControlClassID) outVolID = cid;
        if (cls == kAudioMuteControlClassID) outMuteID = cid;
    }
    AudioObjectID inVolID = kAudioObjectUnknown;
    AudioObjectID inMuteID = kAudioObjectUnknown;
    for (AudioObjectID cid : inControls) {
        const AudioClassID cls = getScalarProp<AudioClassID>(driver, cid, kAudioObjectPropertyClass);
        if (cls == kAudioVolumeControlClassID) inVolID = cid;
        if (cls == kAudioMuteControlClassID) inMuteID = cid;
    }
    CHECK(outVolID != kAudioObjectUnknown);
    CHECK(outMuteID != kAudioObjectUnknown);
    CHECK(inVolID != kAudioObjectUnknown);
    CHECK(inMuteID != kAudioObjectUnknown);

    // 3. StartIO & IO operation capability checks.
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyDeviceIsRunning) == 0);
    CHECK((*driver)->StartIO(driver, devA, 1) == kAudioHardwareNoError);
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyDeviceIsRunning) == 1);

    Boolean willDo = false;
    Boolean inPlace = false;
    CHECK((*driver)->WillDoIOOperation(
              driver, devA, 1, kAudioServerPlugInIOOperationWriteMix, &willDo, &inPlace) ==
          kAudioHardwareNoError);
    CHECK(willDo && inPlace);
    CHECK((*driver)->WillDoIOOperation(
              driver, devA, 1, kAudioServerPlugInIOOperationReadInput, &willDo, &inPlace) ==
          kAudioHardwareNoError);
    CHECK(willDo && inPlace);
    CHECK((*driver)->WillDoIOOperation(
              driver, devA, 1, kAudioServerPlugInIOOperationProcessMix, &willDo, &inPlace) ==
          kAudioHardwareNoError);
    CHECK(!willDo);

    // 4. Reading with no writer yields exact silence 0.0f.
    constexpr UInt32 kBlockFrames = 512;
    std::vector<float> readBuf(static_cast<size_t>(kBlockFrames) * 2, 1.0f);
    {
        auto cycle = makeCycleInfo(0.0, kBlockFrames);
        CHECK((*driver)->BeginIOOperation(
                  driver, devA, 1, kAudioServerPlugInIOOperationReadInput, kBlockFrames, &cycle) ==
              kAudioHardwareNoError);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devA,
                  inStreamA,
                  1,
                  kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames,
                  &cycle,
                  readBuf.data(),
                  nullptr) == kAudioHardwareNoError);
        CHECK((*driver)->EndIOOperation(
                  driver, devA, 1, kAudioServerPlugInIOOperationReadInput, kBlockFrames, &cycle) ==
              kAudioHardwareNoError);
        verifySilence(readBuf);
    }

    // 5. 2-channel bit-exact loopback & channel separation + wrap-around across 32768 boundary.
    verifyChannelSeparation(driver, devA, inStreamA, outStreamA, 2, 48000.0, 0.0);
    verifyChannelSeparation(driver, devA, inStreamA, outStreamA, 2, 48000.0, 32512.0);

    // Backward sample-time discontinuity test: jumping backwards resets window cleanly without stale leakage.
    {
        verifyChannelSeparation(driver, devA, inStreamA, outStreamA, 2, 48000.0, 1024.0);
        // Old forward region (32512) must now be exact silence after backward jump.
        auto staleCycle = makeCycleInfo(32512.0, kBlockFrames);
        std::fill(readBuf.begin(), readBuf.end(), 1.0f);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames, &staleCycle, readBuf.data(), nullptr) == kAudioHardwareNoError);
        verifySilence(readBuf);
    }

    // Unwritten future region returns exact silence 0.0f.
    {
        auto futureCycle = makeCycleInfo(40000.0, kBlockFrames);
        std::fill(readBuf.begin(), readBuf.end(), 1.0f);
        CHECK((*driver)->DoIOOperation(
                  driver,
                  devA,
                  inStreamA,
                  1,
                  kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames,
                  &futureCycle,
                  readBuf.data(),
                  nullptr) == kAudioHardwareNoError);
        verifySilence(readBuf);
    }

    // 6. Physical format switching (Int16, Int24, Int32, Float32) AND mixed physical formats
    //    with REAL physical byte buffers sized to frames * physicalBytesPerFrame + guard canaries!
    {
        constexpr size_t kGuardBytes = 64;
        const auto f32Fmt = makeExpectedFormat(48000.0, 2, 32, true);
        const auto i32Fmt = makeExpectedFormat(48000.0, 2, 32, false);
        const auto i24Fmt = makeExpectedFormat(48000.0, 2, 24, false);
        const auto i16Fmt = makeExpectedFormat(48000.0, 2, 16, false);

        // 6a. Int16 -> Int16: bit-exact roundtrip (including -32768, +32767, 0) + zero OOB.
        applyPhysicalFormatChange(driver, devA, outStreamA, i16Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, i16Fmt);
        {
            const size_t payloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 2; // 2048 bytes
            std::vector<uint8_t> tx(payloadBytes + kGuardBytes, 0xA5);
            std::vector<uint8_t> rx(payloadBytes + kGuardBytes, 0xA5);
            for (UInt32 f = 0; f < kBlockFrames; ++f) {
                int16_t l = (f == 0) ? static_cast<int16_t>(-32768)
                          : (f == 1) ? static_cast<int16_t>(32767)
                          : (f == 2) ? static_cast<int16_t>(0)
                          : static_cast<int16_t>(std::llround(24000.0 * std::sin(0.05 * static_cast<double>(f))));
                int16_t r = static_cast<int16_t>(std::llround(-16000.0 * std::cos(0.03 * static_cast<double>(f))));
                std::memcpy(tx.data() + (f * 2 + 0) * 2, &l, 2);
                std::memcpy(tx.data() + (f * 2 + 1) * 2, &r, 2);
            }
            std::memset(rx.data(), 0x55, payloadBytes);
            auto cycle = makeCycleInfo(45056.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, tx.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rx.data(), nullptr) == kAudioHardwareNoError);
            CHECK(std::memcmp(tx.data(), rx.data(), payloadBytes) == 0);
            verifyTrailingGuardIntact(tx, payloadBytes);
            verifyTrailingGuardIntact(rx, payloadBytes);
        }

        // 6b. Int24 -> Int24 (3-byte packed): bit-exact roundtrip (including -8388608, +8388607, -1, 0) + zero OOB.
        applyPhysicalFormatChange(driver, devA, outStreamA, i24Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, i24Fmt);
        {
            const size_t payloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 3; // 3072 bytes
            std::vector<uint8_t> tx(payloadBytes + kGuardBytes, 0xA5);
            std::vector<uint8_t> rx(payloadBytes + kGuardBytes, 0xA5);
            for (UInt32 f = 0; f < kBlockFrames; ++f) {
                int32_t l = (f == 0) ? -8388608
                          : (f == 1) ? 8388607
                          : (f == 2) ? -1
                          : (f == 3) ? 0
                          : static_cast<int32_t>(std::llround(6000000.0 * std::sin(0.04 * static_cast<double>(f))));
                int32_t r = static_cast<int32_t>(std::llround(-4000000.0 * std::cos(0.06 * static_cast<double>(f))));
                writeInt24Sample(tx.data() + (f * 2 + 0) * 3, l);
                writeInt24Sample(tx.data() + (f * 2 + 1) * 3, r);
            }
            std::memset(rx.data(), 0x55, payloadBytes);
            auto cycle = makeCycleInfo(46080.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, tx.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rx.data(), nullptr) == kAudioHardwareNoError);
            CHECK(std::memcmp(tx.data(), rx.data(), payloadBytes) == 0);
            verifyTrailingGuardIntact(tx, payloadBytes);
            verifyTrailingGuardIntact(rx, payloadBytes);
        }

        // 6c. Int32 -> Int32: full-scale accuracy (INT32_MIN, INT32_MAX, sine) with zero sign wrap & zero OOB.
        applyPhysicalFormatChange(driver, devA, outStreamA, i32Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, i32Fmt);
        {
            const size_t payloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 4;
            std::vector<uint8_t> tx(payloadBytes + kGuardBytes, 0xA5);
            std::vector<uint8_t> rx(payloadBytes + kGuardBytes, 0xA5);
            for (UInt32 f = 0; f < kBlockFrames; ++f) {
                int32_t l = (f == 0) ? std::numeric_limits<int32_t>::min()
                          : (f == 1) ? std::numeric_limits<int32_t>::max()
                          : (f == 2) ? 0
                          : static_cast<int32_t>(std::llround(1500000000.0 * std::sin(0.03 * static_cast<double>(f))));
                int32_t r = static_cast<int32_t>(std::llround(-1200000000.0 * std::cos(0.05 * static_cast<double>(f))));
                std::memcpy(tx.data() + (f * 2 + 0) * 4, &l, 4);
                std::memcpy(tx.data() + (f * 2 + 1) * 4, &r, 4);
            }
            std::memset(rx.data(), 0x55, payloadBytes);
            auto cycle = makeCycleInfo(47104.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, tx.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rx.data(), nullptr) == kAudioHardwareNoError);
            for (size_t i = 0; i < static_cast<size_t>(kBlockFrames) * 2; ++i) {
                int32_t expected = 0, got = 0;
                std::memcpy(&expected, tx.data() + i * 4, 4);
                std::memcpy(&got, rx.data() + i * 4, 4);
                // Float32 has 24-bit mantissa -> max quantization error <= 256 LSBs of int32, and signs match.
                const long long diff = std::llabs(static_cast<long long>(got) - static_cast<long long>(expected));
                if (diff > 256) {
                    CHECK(diff <= 256);
                    break;
                }
            }
            verifyTrailingGuardIntact(tx, payloadBytes);
            verifyTrailingGuardIntact(rx, payloadBytes);
        }

        // 6d. Mixed physical formats: Output=Float32 -> Input=Int24 (clamping + NaN/Inf sanitization).
        applyPhysicalFormatChange(driver, devA, outStreamA, f32Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, i24Fmt);
        {
            std::vector<float> txF32(static_cast<size_t>(kBlockFrames) * 2, 0.0f);
            txF32[0] = 1.5f;                                      // clamps to +8388607
            txF32[1] = -1.5f;                                     // clamps to -8388608
            txF32[2] = std::numeric_limits<float>::quiet_NaN();   // sanitizes to 0
            txF32[3] = std::numeric_limits<float>::infinity();    // sanitizes to 0
            txF32[4] = -std::numeric_limits<float>::infinity();   // sanitizes to 0
            txF32[5] = 0.5f;                                      // +4194304

            const size_t rxPayloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 3;
            std::vector<uint8_t> rxI24(rxPayloadBytes + kGuardBytes, 0xA5);
            std::memset(rxI24.data(), 0x55, rxPayloadBytes);
            auto cycle = makeCycleInfo(48128.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, txF32.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rxI24.data(), nullptr) == kAudioHardwareNoError);

            CHECK(readInt24Sample(rxI24.data() + 0 * 3) == 8388607);
            CHECK(readInt24Sample(rxI24.data() + 1 * 3) == -8388608);
            CHECK(readInt24Sample(rxI24.data() + 2 * 3) == 0);
            CHECK(readInt24Sample(rxI24.data() + 3 * 3) == 0);
            CHECK(readInt24Sample(rxI24.data() + 4 * 3) == 0);
            CHECK(readInt24Sample(rxI24.data() + 5 * 3) == 4194304);
            verifyTrailingGuardIntact(rxI24, rxPayloadBytes);
        }

        // 6e. Mixed physical formats: Output=Float32 -> Input=Int16 (clamping + NaN/Inf + zero OOB).
        applyPhysicalFormatChange(driver, devA, inStreamA, i16Fmt);
        {
            std::vector<float> txF32(static_cast<size_t>(kBlockFrames) * 2, 0.0f);
            txF32[0] = 2.0f;                                    // clamps to +32767
            txF32[1] = -2.0f;                                   // clamps to -32768
            txF32[2] = std::numeric_limits<float>::quiet_NaN(); // sanitizes to 0
            txF32[3] = -0.25f;                                  // -8192

            const size_t rxPayloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 2;
            std::vector<uint8_t> rxI16(rxPayloadBytes + kGuardBytes, 0xA5);
            std::memset(rxI16.data(), 0x55, rxPayloadBytes);
            auto cycle = makeCycleInfo(49152.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, txF32.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rxI16.data(), nullptr) == kAudioHardwareNoError);

            int16_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
            std::memcpy(&s0, rxI16.data() + 0 * 2, 2);
            std::memcpy(&s1, rxI16.data() + 1 * 2, 2);
            std::memcpy(&s2, rxI16.data() + 2 * 2, 2);
            std::memcpy(&s3, rxI16.data() + 3 * 2, 2);
            CHECK(s0 == 32767);
            CHECK(s1 == -32768);
            CHECK(s2 == 0);
            CHECK(s3 == -8192);
            verifyTrailingGuardIntact(rxI16, rxPayloadBytes);
        }

        // 6f. Mixed physical formats: Output=Int16 -> Input=Float32.
        applyPhysicalFormatChange(driver, devA, outStreamA, i16Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, f32Fmt);
        {
            const size_t txPayloadBytes = static_cast<size_t>(kBlockFrames) * 2 * 2;
            std::vector<uint8_t> txI16(txPayloadBytes + kGuardBytes, 0xA5);
            std::memset(txI16.data(), 0, txPayloadBytes);
            const int16_t v0 = 16384;  // +0.5f
            const int16_t v1 = -32768; // -1.0f
            std::memcpy(txI16.data() + 0, &v0, 2);
            std::memcpy(txI16.data() + 2, &v1, 2);

            std::vector<float> rxF32(static_cast<size_t>(kBlockFrames) * 2, -99.0f);
            auto cycle = makeCycleInfo(50176.0, kBlockFrames);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                      kBlockFrames, &cycle, txI16.data(), nullptr) == kAudioHardwareNoError);
            CHECK((*driver)->DoIOOperation(
                      driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                      kBlockFrames, &cycle, rxF32.data(), nullptr) == kAudioHardwareNoError);
            CHECK(rxF32[0] == 0.5f);
            CHECK(rxF32[1] == -1.0f);
            verifyTrailingGuardIntact(txI16, txPayloadBytes);
        }

        // Unsupported physical format (e.g. 8-bit) must be rejected.
        AudioObjectPropertyAddress physAddr{
            kAudioStreamPropertyPhysicalFormat,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        const AudioStreamBasicDescription badFmt = makeExpectedFormat(48000.0, 2, 8, false);
        CHECK((*driver)->SetPropertyData(
                  driver, outStreamA, 0, &physAddr, 0, nullptr, sizeof(badFmt), &badFmt) ==
              kAudioDeviceUnsupportedFormatError);

        // Restore Float32 physical format on both streams.
        applyPhysicalFormatChange(driver, devA, outStreamA, f32Fmt);
        applyPhysicalFormatChange(driver, devA, inStreamA, f32Fmt);

        // Virtual format remains 32-bit Float32 throughout.
        const auto virtOut = getScalarProp<AudioStreamBasicDescription>(
            driver, outStreamA, kAudioStreamPropertyVirtualFormat);
        CHECK(virtOut.mBitsPerChannel == 32);
        CHECK((virtOut.mFormatFlags & kAudioFormatFlagIsFloat) != 0);
    }

    // 7. Mute & Volume controls.
    {
        std::vector<float> writeBuf(static_cast<size_t>(kBlockFrames) * 2, 0.5f);
        AudioObjectPropertyAddress muteAddr{
            kAudioBooleanControlPropertyValue,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        UInt32 muted = 1;
        CHECK((*driver)->SetPropertyData(
                  driver, outMuteID, 0, &muteAddr, 0, nullptr, sizeof(muted), &muted) ==
              kAudioHardwareNoError);

        auto cycle = makeCycleInfo(65536.0, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames, &cycle, writeBuf.data(), nullptr) == kAudioHardwareNoError);
        std::fill(readBuf.begin(), readBuf.end(), 1.0f);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames, &cycle, readBuf.data(), nullptr) == kAudioHardwareNoError);
        verifySilence(readBuf);

        muted = 0;
        CHECK((*driver)->SetPropertyData(
                  driver, outMuteID, 0, &muteAddr, 0, nullptr, sizeof(muted), &muted) ==
              kAudioHardwareNoError);
        muted = 1;
        CHECK((*driver)->SetPropertyData(
                  driver, inMuteID, 0, &muteAddr, 0, nullptr, sizeof(muted), &muted) ==
              kAudioHardwareNoError);

        auto cycle2 = makeCycleInfo(66048.0, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames, &cycle2, writeBuf.data(), nullptr) == kAudioHardwareNoError);
        std::fill(readBuf.begin(), readBuf.end(), 1.0f);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames, &cycle2, readBuf.data(), nullptr) == kAudioHardwareNoError);
        verifySilence(readBuf);

        muted = 0;
        CHECK((*driver)->SetPropertyData(
                  driver, inMuteID, 0, &muteAddr, 0, nullptr, sizeof(muted), &muted) ==
              kAudioHardwareNoError);

        AudioObjectPropertyAddress volAddr{
            kAudioLevelControlPropertyScalarValue,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        Float32 half = 0.5f;
        CHECK((*driver)->SetPropertyData(
                  driver, outVolID, 0, &volAddr, 0, nullptr, sizeof(half), &half) ==
              kAudioHardwareNoError);
        CHECK(std::fabs(getScalarProp<Float32>(driver, outVolID, kAudioLevelControlPropertyScalarValue) -
                        0.5f) < 1e-5f);

        auto cycle3 = makeCycleInfo(66560.0, kBlockFrames);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, outStreamA, 1, kAudioServerPlugInIOOperationWriteMix,
                  kBlockFrames, &cycle3, writeBuf.data(), nullptr) == kAudioHardwareNoError);
        CHECK((*driver)->DoIOOperation(
                  driver, devA, inStreamA, 1, kAudioServerPlugInIOOperationReadInput,
                  kBlockFrames, &cycle3, readBuf.data(), nullptr) == kAudioHardwareNoError);
        for (UInt32 f = 128; f < kBlockFrames; ++f) {
            if (std::fabs(readBuf[f * 2] - 0.25f) > 1e-5f) {
                CHECK(std::fabs(readBuf[f * 2] - 0.25f) <= 1e-5f);
                break;
            }
        }

        Float32 unity = 1.0f;
        CHECK((*driver)->SetPropertyData(
                  driver, outVolID, 0, &volAddr, 0, nullptr, sizeof(unity), &unity) ==
              kAudioHardwareNoError);
    }

    // 8. All 6 sample rates (44.1k, 48k, 88.2k, 96k, 176.4k, 192k):
    //    verify PerformDeviceConfigurationChange, bit-exact loopback, and monotonic GetZeroTimeStamp!
    {
        AudioObjectPropertyAddress rateAddr{
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };

        // Order starts from 48k -> switches through all 6 rates so every rate triggers a config change.
        constexpr std::array<Float64, 6> kSwitchOrder = {
            44100.0, 88200.0, 96000.0, 176400.0, 192000.0, 48000.0
        };

        for (Float64 targetRate : kSwitchOrder) {
            const uint32_t prevReqs = gMockHostState.configChangeRequests;
            CHECK((*driver)->SetPropertyData(
                      driver, devA, 0, &rateAddr, 0, nullptr, sizeof(targetRate), &targetRate) ==
                  kAudioHardwareNoError);
            CHECK(gMockHostState.configChangeRequests == prevReqs + 1);
            CHECK(gMockHostState.lastConfigDevice == devA);
            CHECK((*driver)->PerformDeviceConfigurationChange(
                      driver,
                      gMockHostState.lastConfigDevice,
                      gMockHostState.lastConfigAction,
                      gMockHostState.lastConfigInfo) == kAudioHardwareNoError);
            CHECK(getScalarProp<Float64>(driver, devA, kAudioDevicePropertyNominalSampleRate) ==
                  targetRate);
            CHECK(getScalarProp<AudioStreamBasicDescription>(
                      driver, inStreamA, kAudioStreamPropertyVirtualFormat)
                      .mSampleRate == targetRate);
            CHECK(getScalarProp<AudioStreamBasicDescription>(
                      driver, outStreamA, kAudioStreamPropertyVirtualFormat)
                      .mSampleRate == targetRate);
            CHECK(getScalarProp<AudioStreamBasicDescription>(
                      driver, outStreamA, kAudioStreamPropertyPhysicalFormat)
                      .mSampleRate == targetRate);

            verifyChannelSeparation(driver, devA, inStreamA, outStreamA, 2, targetRate, 0.0);
            verifyZeroTimeStampMonotonic(driver, devA, targetRate);
        }

        Float64 bogusRate = 12345.0;
        CHECK((*driver)->SetPropertyData(
                  driver, devA, 0, &rateAddr, 0, nullptr, sizeof(bogusRate), &bogusRate) ==
              kAudioDeviceUnsupportedFormatError);
    }

    // 9. Multi-client StartIO/StopIO refcounting.
    CHECK((*driver)->StartIO(driver, devA, 2) == kAudioHardwareNoError);
    CHECK((*driver)->StopIO(driver, devA, 1) == kAudioHardwareNoError);
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyDeviceIsRunning) == 1);
    CHECK((*driver)->StopIO(driver, devA, 2) == kAudioHardwareNoError);
    CHECK(getScalarProp<UInt32>(driver, devA, kAudioDevicePropertyDeviceIsRunning) == 0);

    // 10. Multi-channel 8ch x 4-cable configuration verification (zero crosstalk across all 8 channels).
    const std::string cfg8Path =
        "/tmp/patchribbon_test_cable_8ch_" + std::to_string(getpid()) + ".json";
    {
        std::ofstream cfgFile(cfg8Path, std::ios::out | std::ios::trunc);
        cfgFile << R"({"cableCount": 4, "channelsPerCable": 8})";
    }
    setenv("PATCH_RIBBON_CABLE_CONFIG", cfg8Path.c_str(), 1);
    CHECK((*driver)->Initialize(driver, &gMockHost) == kAudioHardwareNoError);

    const auto devices8 =
        getArrayProp<AudioObjectID>(driver, kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList);
    CHECK(devices8.size() == 4);
    if (devices8.size() == 4) {
        CHECK(getStringProp(driver, devices8[2], kAudioObjectPropertyName) == "Patch Ribbon Cable C");
        CHECK(getStringProp(driver, devices8[3], kAudioObjectPropertyName) == "Patch Ribbon Cable D");
        CHECK(getStringProp(driver, devices8[2], kAudioDevicePropertyDeviceUID) ==
              "com.patchribbon.cable.c");
        CHECK(getStringProp(driver, devices8[3], kAudioDevicePropertyDeviceUID) ==
              "com.patchribbon.cable.d");

        const AudioObjectID dev8 = devices8[0];
        verifyChannelLayoutAndStreamConfig(driver, dev8, 8);

        const auto inStreams8 = getArrayProp<AudioObjectID>(
            driver, dev8, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
        const auto outStreams8 = getArrayProp<AudioObjectID>(
            driver, dev8, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
        CHECK(inStreams8.size() == 1);
        CHECK(outStreams8.size() == 1);

        const auto fmt8 = getScalarProp<AudioStreamBasicDescription>(
            driver, outStreams8[0], kAudioStreamPropertyVirtualFormat);
        CHECK(fmt8.mChannelsPerFrame == 8);
        CHECK(fmt8.mBytesPerFrame == 32);

        // Switch 8ch cable to 192 kHz + 24-bit packed physical format on both streams
        // and verify 8ch bit-exact Int24 zero-crosstalk loopback + zero OOB!
        const AudioStreamBasicDescription phys24_192 = makeExpectedFormat(192000.0, 8, 24, false);
        applyPhysicalFormatChange(driver, dev8, outStreams8[0], phys24_192);
        applyPhysicalFormatChange(driver, dev8, inStreams8[0], phys24_192);

        const auto gotPhys24 = getScalarProp<AudioStreamBasicDescription>(
            driver, outStreams8[0], kAudioStreamPropertyPhysicalFormat);
        CHECK(gotPhys24.mBytesPerFrame == 24); // 8ch * 3 bytes

        CHECK((*driver)->StartIO(driver, dev8, 1) == kAudioHardwareNoError);
        verifyInt24ChannelSeparation(driver, dev8, inStreams8[0], outStreams8[0], 8, 0.0);
        verifyInt24ChannelSeparation(driver, dev8, inStreams8[0], outStreams8[0], 8, 32512.0);
        verifyZeroTimeStampMonotonic(driver, dev8, 192000.0);

        // Switch back to Float32 @ 192 kHz and verify 8ch Float32 zero-crosstalk loopback too.
        const AudioStreamBasicDescription physF32_192 = makeExpectedFormat(192000.0, 8, 32, true);
        applyPhysicalFormatChange(driver, dev8, outStreams8[0], physF32_192);
        applyPhysicalFormatChange(driver, dev8, inStreams8[0], physF32_192);
        verifyChannelSeparation(driver, dev8, inStreams8[0], outStreams8[0], 8, 192000.0, 0.0);
        CHECK((*driver)->StopIO(driver, dev8, 1) == kAudioHardwareNoError);
    }

    std::remove(cfg8Path.c_str());
    unsetenv("PATCH_RIBBON_CABLE_CONFIG");

    (*driver)->Release(driver);
    (*factoryRef)->Release(factoryRef);

    if (gFailures == 0) {
        std::printf("PASS: PatchRibbonCable HAL test suite passed all checks (6 rates, 4 physical bit depths, mixed formats, 2ch & 8ch).\n");
        return 0;
    }
    std::fprintf(stderr, "FAIL: %d check(s) failed.\n", gFailures);
    return 1;
}
