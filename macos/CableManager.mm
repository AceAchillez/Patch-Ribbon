#import "CableManager.h"

#import <CoreAudio/CoreAudio.h>
#import <Security/Security.h>

#include <cmath>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <notify.h>
#include <os/lock.h>
#include <vector>

namespace {

NSString *const kInstalledDriverPath = @"/Library/Audio/Plug-Ins/HAL/PatchRibbonCable.driver";
NSString *const kConfigDirPath = @"/Library/Application Support/PatchRibbon";
NSString *const kConfigFilePath = @"/Library/Application Support/PatchRibbon/cable.json";
NSString *const kDefaultVersion = @"0.5.0";

constexpr NSInteger kMinCableCount = 1;
constexpr NSInteger kMaxCableCount = 4;
constexpr NSInteger kDefaultCableCount = 2;
constexpr NSInteger kDefaultChannelsPerCable = 2;

BOOL directoryContainsBundlePlist(NSString *path) {
    if (!path.length) return NO;
    BOOL isDir = NO;
    NSFileManager *fm = NSFileManager.defaultManager;
    if (![fm fileExistsAtPath:path isDirectory:&isDir] || !isDir) return NO;
    return [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"Contents/Info.plist"]];
}

NSString *canonicalPath(NSString *path) {
    if (!path.length) return nil;
    char resolved[PATH_MAX]{};
    if (!realpath(path.fileSystemRepresentation, resolved)) return nil;
    return [NSFileManager.defaultManager stringWithFileSystemRepresentation:resolved length:std::strlen(resolved)];
}

NSString *discoverBundledDriverPath() {
    NSBundle *mainBundle = NSBundle.mainBundle;
    NSString *bundlePath = mainBundle.bundlePath ?: @"";
    NSString *execPath = mainBundle.executablePath ?: @"";
    BOOL insideAppBundle = [bundlePath.pathExtension.lowercaseString isEqualToString:@"app"] ||
        [execPath rangeOfString:@".app/Contents/"].location != NSNotFound;

    if (insideAppBundle) {
        if (!mainBundle.resourcePath.length) return @"";
        NSString *candidate = [mainBundle.resourcePath stringByAppendingPathComponent:@"Drivers/PatchRibbonCable.driver"];
        if (!directoryContainsBundlePlist(candidate)) return @"";
        NSString *resolvedBundle = canonicalPath(bundlePath);
        NSString *resolvedCandidate = canonicalPath(candidate);
        if (!resolvedBundle.length || !resolvedCandidate.length) return @"";
        NSString *bundlePrefix = [resolvedBundle hasSuffix:@"/"]
            ? resolvedBundle : [resolvedBundle stringByAppendingString:@"/"];
        if (![resolvedCandidate hasPrefix:bundlePrefix]) return @"";
        return resolvedCandidate;
    }

    NSMutableArray<NSString *> *candidates = [NSMutableArray array];
    if (mainBundle.resourcePath.length) {
        [candidates addObject:[mainBundle.resourcePath stringByAppendingPathComponent:@"Drivers/PatchRibbonCable.driver"]];
    }
    if (execPath.length) {
        NSString *execDir = execPath.stringByDeletingLastPathComponent;
        [candidates addObject:[execDir stringByAppendingPathComponent:@"Drivers/PatchRibbonCable.driver"]];
    }
    for (NSString *candidate in candidates) {
        if (directoryContainsBundlePlist(candidate)) {
            NSString *resolved = canonicalPath(candidate);
            if (resolved.length) return resolved;
        }
    }
    return @"";
}

NSString *readBundleShortVersion(NSString *bundlePath) {
    if (!bundlePath.length) return nil;
    NSString *plistPath = [bundlePath stringByAppendingPathComponent:@"Contents/Info.plist"];
    NSData *data = [NSData dataWithContentsOfFile:plistPath];
    if (!data.length) return nil;
    id plist = [NSPropertyListSerialization propertyListWithData:data options:NSPropertyListImmutable format:nullptr error:nil];
    if (![plist isKindOfClass:NSDictionary.class]) return nil;
    id version = ((NSDictionary *)plist)[@"CFBundleShortVersionString"];
    return ([version isKindOfClass:NSString.class] && [version length] > 0) ? version : nil;
}

void readClampedConfig(NSInteger *outCableCount, NSInteger *outChannelsPerCable) {
    NSInteger cableCount = kDefaultCableCount;
    NSInteger channels = kDefaultChannelsPerCable;
    NSData *data = [NSData dataWithContentsOfFile:kConfigFilePath];
    if (data.length) {
        id json = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
        if ([json isKindOfClass:NSDictionary.class]) {
            NSDictionary *dict = (NSDictionary *)json;
            id rawCount = dict[@"cableCount"];
            if ([rawCount isKindOfClass:NSNumber.class] &&
                CFGetTypeID((__bridge CFTypeRef)rawCount) != CFBooleanGetTypeID()) {
                NSInteger n = [rawCount integerValue];
                cableCount = n < kMinCableCount ? kMinCableCount : (n > kMaxCableCount ? kMaxCableCount : n);
            }
            id rawChannels = dict[@"channelsPerCable"];
            if ([rawChannels isKindOfClass:NSNumber.class] &&
                CFGetTypeID((__bridge CFTypeRef)rawChannels) != CFBooleanGetTypeID()) {
                NSInteger ch = [rawChannels integerValue];
                channels = (ch == 8) ? 8 : 2;
            }
        }
    }
    *outCableCount = cableCount;
    *outChannelsPerCable = channels;
}

void verifyBundleCodeSignature(NSString *bundlePath, BOOL *outValid, BOOL *outDeveloperID) {
    if (outValid) *outValid = NO;
    if (outDeveloperID) *outDeveloperID = NO;
    if (!bundlePath.length) return;
    BOOL isDir = NO;
    if (![NSFileManager.defaultManager fileExistsAtPath:bundlePath isDirectory:&isDir] || !isDir) return;

    NSURL *bundleURL = [NSURL fileURLWithPath:bundlePath isDirectory:YES];
    SecStaticCodeRef staticCode = nullptr;
    if (SecStaticCodeCreateWithPath((__bridge CFURLRef)bundleURL, kSecCSDefaultFlags, &staticCode) != errSecSuccess ||
        !staticCode) {
        return;
    }

    SecCSFlags flags = static_cast<SecCSFlags>(kSecCSStrictValidate | kSecCSCheckAllArchitectures);
    BOOL isValid = (SecStaticCodeCheckValidity(staticCode, flags, nullptr) == errSecSuccess);
    BOOL isDeveloperID = NO;
    if (isValid) {
        // Exclusively verify Apple root CA + Developer ID intermediate + Developer ID Application leaf OID.
        SecRequirementRef devIdReq = nullptr;
        CFStringRef reqText = CFSTR("anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] and certificate leaf[field.1.2.840.113635.100.6.1.13]");
        if (SecRequirementCreateWithString(reqText, kSecCSDefaultFlags, &devIdReq) == errSecSuccess && devIdReq) {
            isDeveloperID = (SecStaticCodeCheckValidity(staticCode, flags, devIdReq) == errSecSuccess);
            CFRelease(devIdReq);
        }
    }

    CFRelease(staticCode);
    if (outValid) *outValid = isValid;
    if (outDeveloperID) *outDeveloperID = isDeveloperID;
}

NSString *inspectDriverSigningStatus(NSString *bundlePath) {
    if (!directoryContainsBundlePlist(bundlePath)) return @"not_bundled";
    BOOL valid = NO;
    BOOL isDeveloperID = NO;
    verifyBundleCodeSignature(bundlePath, &valid, &isDeveloperID);
    if (!valid) return @"not_bundled";
    return isDeveloperID ? @"signed_notarized" : @"signed_dev";
}

BOOL parseStrictInteger(id value, NSInteger *outInteger) {
    if (![value isKindOfClass:NSNumber.class]) return NO;
    if (CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID()) return NO;
    double d = [value doubleValue];
    if (!std::isfinite(d) || std::floor(d) != d || d < -1000000.0 || d > 1000000.0) return NO;
    *outInteger = static_cast<NSInteger>(d);
    return YES;
}

BOOL isValidPosixPath(NSString *path, NSString *requiredSuffix) {
    if (!path.length || ![path hasPrefix:@"/"]) return NO;
    if (requiredSuffix.length && ![path hasSuffix:requiredSuffix]) return NO;
    for (NSUInteger i = 0; i < path.length; ++i) {
        unichar c = [path characterAtIndex:i];
        if (c < 0x20 || c == 0x7f || c == '\n' || c == '\r') {
            return NO;
        }
    }
    return YES;
}

NSString *posixSingleQuote(NSString *value) {
    NSString *escaped = [value stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"];
    return [NSString stringWithFormat:@"'%@'", escaped];
}

BOOL isPatchRibbonEndpoint(NSDictionary *endpoint) {
    if ([endpoint[@"isPatchRibbonCable"] boolValue]) return YES;
    NSString *uid = [endpoint[@"id"] isKindOfClass:NSString.class] ? endpoint[@"id"] : @"";
    NSString *name = [endpoint[@"name"] isKindOfClass:NSString.class] ? endpoint[@"name"] : @"";
    return [uid hasPrefix:@"com.patchribbon.cable."] ||
        [name localizedCaseInsensitiveContainsString:@"Patch Ribbon Cable"];
}

NSString *slotKeyForPatchRibbonEndpoint(NSDictionary *endpoint) {
    NSString *uid = [endpoint[@"id"] isKindOfClass:NSString.class] ? endpoint[@"id"] : @"";
    NSString *lowerUid = uid.lowercaseString;
    if ([lowerUid hasPrefix:@"com.patchribbon.cable."]) {
        NSString *rest = [lowerUid substringFromIndex:@"com.patchribbon.cable.".length];
        NSRange dot = [rest rangeOfString:@"."];
        NSString *slot = dot.location == NSNotFound ? rest : [rest substringToIndex:dot.location];
        if (slot.length) return [@"com.patchribbon.cable." stringByAppendingString:slot];
    }
    NSString *name = [endpoint[@"name"] isKindOfClass:NSString.class] ? endpoint[@"name"] : @"";
    NSArray<NSString *> *letters = @[@"a", @"b", @"c", @"d"];
    for (NSString *letter in letters) {
        NSString *suffix = [@" " stringByAppendingString:letter.uppercaseString];
        if ([name.uppercaseString hasSuffix:suffix]) {
            return [@"com.patchribbon.cable." stringByAppendingString:letter];
        }
    }
    return uid.length ? uid : name;
}

NSString *defaultCableNameForId(NSString *cableId) {
    if ([cableId isEqualToString:@"com.patchribbon.cable.a"]) return @"Patch Ribbon Cable A";
    if ([cableId isEqualToString:@"com.patchribbon.cable.b"]) return @"Patch Ribbon Cable B";
    if ([cableId isEqualToString:@"com.patchribbon.cable.c"]) return @"Patch Ribbon Cable C";
    if ([cableId isEqualToString:@"com.patchribbon.cable.d"]) return @"Patch Ribbon Cable D";
    return @"Patch Ribbon Cable";
}

NSString *formatRateLabel(unsigned sampleRate) {
    if (!sampleRate) return @"";
    if (sampleRate % 1000 == 0) return [NSString stringWithFormat:@"%u kHz", sampleRate / 1000];
    return [NSString stringWithFormat:@"%.1f kHz", sampleRate / 1000.0];
}

BOOL coreAudioHasPatchRibbonCables(NSUInteger *outDeviceCount) {
    AudioObjectPropertyAddress addr{
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size) != noErr || !size) {
        if (outDeviceCount) *outDeviceCount = 0;
        return NO;
    }
    std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, devices.data()) != noErr) {
        if (outDeviceCount) *outDeviceCount = 0;
        return NO;
    }
    devices.resize(size / sizeof(AudioObjectID));
    NSUInteger matched = 0;
    AudioObjectPropertyAddress uidAddr{
        kAudioDevicePropertyDeviceUID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    for (AudioObjectID dev : devices) {
        CFStringRef uidRef = nullptr;
        UInt32 uidSize = sizeof(uidRef);
        if (AudioObjectGetPropertyData(dev, &uidAddr, 0, nullptr, &uidSize, &uidRef) == noErr && uidRef) {
            NSString *uid = CFBridgingRelease(uidRef);
            if ([uid hasPrefix:@"com.patchribbon.cable."]) ++matched;
        }
    }
    if (outDeviceCount) *outDeviceCount = matched;
    return matched > 0;
}

BOOL coreAudioHasDefaultOutput() {
    AudioObjectPropertyAddress addr{kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, &device) == noErr &&
        device != kAudioObjectUnknown;
}

NSString *cleanPrivilegeError(NSString *stderrText, int exitStatus, BOOL *outWasCanceled) {
    NSString *text = [stderrText stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet] ?: @"";
    if ([text containsString:@"(-128)"] ||
        [text localizedCaseInsensitiveContainsString:@"user canceled"] ||
        [text localizedCaseInsensitiveContainsString:@"user cancelled"]) {
        if (outWasCanceled) *outWasCanceled = YES;
        return @"";
    }
    if (outWasCanceled) *outWasCanceled = NO;
    NSRange execErr = [text rangeOfString:@"execution error: " options:NSCaseInsensitiveSearch];
    if (execErr.location != NSNotFound) {
        text = [text substringFromIndex:NSMaxRange(execErr)];
    }
    if (!text.length) {
        text = [NSString stringWithFormat:@"Administrator operation failed (exit code %d).", exitStatus];
    }
    return text;
}

} // namespace

@implementation PRCableManager {
    os_unfair_lock _lock;
    dispatch_queue_t _workQueue;
    BOOL _readOnly;
    BOOL _installed;
    BOOL _bundledAvailable;
    NSString *_bundledPath;
    NSString *_signedBundledPath;
    NSDate *_signedBundledMtime;
    NSString *_signingStatus;
    NSString *_version;
    NSInteger _cableCount;
    NSInteger _channelsPerCable;
    BOOL _busy;
    BOOL _restartingAudio;
    NSString *_busyStatusText;
    NSString *_lastError;
    BOOL _hasObservedActive;
    BOOL _lastObservedActive;
    PRCableStatusHandler _onStatusChange;
}

- (instancetype)init {
    return [self initWithReadOnly:NO];
}

- (instancetype)initWithReadOnly:(BOOL)readOnly {
    if ((self = [super init])) {
        _lock = OS_UNFAIR_LOCK_INIT;
        _workQueue = dispatch_queue_create("com.aceachillez.patchribbon.cable-manager", DISPATCH_QUEUE_SERIAL);
        _readOnly = readOnly;
        _bundledPath = @"";
        _signedBundledPath = @"";
        _signingStatus = @"not_bundled";
        _version = kDefaultVersion;
        _cableCount = kDefaultCableCount;
        _channelsPerCable = kDefaultChannelsPerCable;
        _busyStatusText = @"";
        _lastError = @"";
        [self refreshCachedDiskState];
    }
    return self;
}

- (BOOL)isReadOnly {
    os_unfair_lock_lock(&_lock);
    BOOL value = _readOnly;
    os_unfair_lock_unlock(&_lock);
    return value;
}

- (void)setReadOnly:(BOOL)readOnly {
    os_unfair_lock_lock(&_lock);
    _readOnly = readOnly;
    os_unfair_lock_unlock(&_lock);
}

- (BOOL)isBusy {
    os_unfair_lock_lock(&_lock);
    BOOL value = _busy;
    os_unfair_lock_unlock(&_lock);
    return value;
}

- (BOOL)isRestartingAudio {
    os_unfair_lock_lock(&_lock);
    BOOL value = _restartingAudio;
    os_unfair_lock_unlock(&_lock);
    return value;
}

- (PRCableStatusHandler)onStatusChange {
    os_unfair_lock_lock(&_lock);
    PRCableStatusHandler handler = _onStatusChange;
    os_unfair_lock_unlock(&_lock);
    return handler;
}

- (void)setOnStatusChange:(PRCableStatusHandler)onStatusChange {
    PRCableStatusHandler copy = [onStatusChange copy];
    os_unfair_lock_lock(&_lock);
    _onStatusChange = copy;
    os_unfair_lock_unlock(&_lock);
}

- (void)refreshStatus {
    [self refreshCachedDiskState];
}

- (void)refreshLightweightInstallAndConfig {
    BOOL installed = directoryContainsBundlePlist(kInstalledDriverPath);
    NSInteger cableCount = kDefaultCableCount;
    NSInteger channels = kDefaultChannelsPerCable;
    readClampedConfig(&cableCount, &channels);
    NSString *installedVersion = installed ? readBundleShortVersion(kInstalledDriverPath) : nil;

    os_unfair_lock_lock(&_lock);
    _installed = installed;
    _cableCount = cableCount;
    _channelsPerCable = channels;
    if (installedVersion.length) _version = installedVersion;
    os_unfair_lock_unlock(&_lock);
}

- (void)refreshCachedDiskState {
    NSString *bundledPath = discoverBundledDriverPath();
    BOOL bundledAvailable = bundledPath.length > 0;
    BOOL installed = directoryContainsBundlePlist(kInstalledDriverPath);

    NSInteger cableCount = kDefaultCableCount;
    NSInteger channels = kDefaultChannelsPerCable;
    readClampedConfig(&cableCount, &channels);

    NSString *installedVersion = installed ? readBundleShortVersion(kInstalledDriverPath) : nil;
    NSString *bundledVersion = bundledAvailable ? readBundleShortVersion(bundledPath) : nil;
    NSString *version = installedVersion ?: (bundledVersion ?: kDefaultVersion);

    NSDate *mtime = nil;
    if (bundledAvailable) {
        NSString *binaryPath = [bundledPath stringByAppendingPathComponent:@"Contents/MacOS/PatchRibbonCable"];
        NSDictionary *attrs = [NSFileManager.defaultManager attributesOfItemAtPath:binaryPath error:nil];
        mtime = attrs[NSFileModificationDate];
    }

    os_unfair_lock_lock(&_lock);
    BOOL needSignatureRefresh = ![_signedBundledPath isEqualToString:bundledPath] ||
        ((_signedBundledMtime != nil || mtime != nil) && ![_signedBundledMtime isEqualToDate:mtime]);
    NSString *cachedSig = _signingStatus;
    os_unfair_lock_unlock(&_lock);

    NSString *signingStatus = bundledAvailable
        ? (needSignatureRefresh ? inspectDriverSigningStatus(bundledPath) : cachedSig)
        : @"not_bundled";
    if ([signingStatus isEqualToString:@"not_bundled"]) {
        bundledAvailable = NO;
    }

    os_unfair_lock_lock(&_lock);
    _installed = installed;
    _bundledAvailable = bundledAvailable;
    _bundledPath = bundledPath;
    _signedBundledPath = bundledPath;
    _signedBundledMtime = mtime;
    _signingStatus = signingStatus;
    _version = version;
    _cableCount = cableCount;
    _channelsPerCable = channels;
    os_unfair_lock_unlock(&_lock);
}

- (NSDictionary *)statusDictionaryWithOutputs:(NSArray<NSDictionary *> *)outputs
                                       inputs:(NSArray<NSDictionary *> *)inputs {
    NSArray<NSDictionary *> *safeOutputs = [outputs isKindOfClass:NSArray.class] ? outputs : @[];
    NSArray<NSDictionary *> *safeInputs = [inputs isKindOfClass:NSArray.class] ? inputs : @[];

    NSMutableDictionary<NSString *, NSDictionary *> *prOutByKey = [NSMutableDictionary dictionary];
    NSMutableDictionary<NSString *, NSDictionary *> *prInByKey = [NSMutableDictionary dictionary];
    NSMutableArray<NSString *> *orderedKeys = [NSMutableArray arrayWithObjects:
        @"com.patchribbon.cable.a",
        @"com.patchribbon.cable.b",
        @"com.patchribbon.cable.c",
        @"com.patchribbon.cable.d",
        nil];

    for (NSDictionary *ep in safeOutputs) {
        if (![ep isKindOfClass:NSDictionary.class] || !isPatchRibbonEndpoint(ep)) continue;
        NSString *key = slotKeyForPatchRibbonEndpoint(ep);
        if (!prOutByKey[key]) prOutByKey[key] = ep;
        if (![orderedKeys containsObject:key]) [orderedKeys addObject:key];
    }
    for (NSDictionary *ep in safeInputs) {
        if (![ep isKindOfClass:NSDictionary.class] || !isPatchRibbonEndpoint(ep)) continue;
        NSString *key = slotKeyForPatchRibbonEndpoint(ep);
        if (!prInByKey[key]) prInByKey[key] = ep;
        if (![orderedKeys containsObject:key]) [orderedKeys addObject:key];
    }

    os_unfair_lock_lock(&_lock);
    NSInteger configuredChannels = _channelsPerCable;
    os_unfair_lock_unlock(&_lock);

    NSMutableArray<NSDictionary *> *patchRibbonCables = [NSMutableArray array];
    NSArray<NSNumber *> *defaultSupportedRates = @[@44100, @48000, @88200, @96000, @176400, @192000];
    NSArray<NSNumber *> *defaultSupportedBits = @[@16, @24, @32];
    NSArray<NSNumber *> *activeSupportedRates = defaultSupportedRates;
    NSArray<NSNumber *> *activeSupportedBits = defaultSupportedBits;
    unsigned uniformRate = 0;
    BOOL hasMultipleRates = NO;
    unsigned activeBitDepth = 32;
    NSString *activeSampleFormat = @"float";

    for (NSString *key in orderedKeys) {
        NSDictionary *outEp = prOutByKey[key];
        NSDictionary *inEp = prInByKey[key];
        if (!outEp && !inEp) continue;
        NSDictionary *primary = outEp ?: inEp;
        NSString *name = [primary[@"name"] isKindOfClass:NSString.class] && [primary[@"name"] length]
            ? primary[@"name"] : defaultCableNameForId(key);
        NSString *playbackId = [outEp[@"id"] isKindOfClass:NSString.class] ? outEp[@"id"] : @"";
        NSString *captureId = [inEp[@"id"] isKindOfClass:NSString.class] ? inEp[@"id"] : @"";
        NSNumber *channels = [primary[@"channels"] isKindOfClass:NSNumber.class]
            ? primary[@"channels"] : @(configuredChannels);
        NSNumber *sampleRate = [primary[@"sampleRate"] isKindOfClass:NSNumber.class]
            ? primary[@"sampleRate"] : @48000;
        NSNumber *bitDepth = [primary[@"bitDepth"] isKindOfClass:NSNumber.class]
            ? primary[@"bitDepth"] : @32;
        NSString *sampleFormat = [primary[@"sampleFormat"] isKindOfClass:NSString.class]
            ? primary[@"sampleFormat"] : @"float";
        BOOL isFloatSample = [primary[@"isFloat"] isKindOfClass:NSNumber.class]
            ? [primary[@"isFloat"] boolValue]
            : [sampleFormat isEqualToString:@"float"];
        NSString *formatLabel = isFloatSample
            ? [NSString stringWithFormat:@"%@-bit float", bitDepth]
            : [NSString stringWithFormat:@"%@-bit PCM", bitDepth];
        NSArray<NSNumber *> *supportedRates = [primary[@"supportedSampleRates"] isKindOfClass:NSArray.class]
            ? primary[@"supportedSampleRates"] : defaultSupportedRates;
        NSArray<NSNumber *> *supportedBits = [primary[@"supportedBitDepths"] isKindOfClass:NSArray.class]
            ? primary[@"supportedBitDepths"] : defaultSupportedBits;
        BOOL online = (outEp != nil && inEp != nil);

        unsigned rateVal = [sampleRate unsignedIntValue];
        if (rateVal > 0) {
            if (uniformRate == 0) uniformRate = rateVal;
            else if (uniformRate != rateVal) hasMultipleRates = YES;
        }
        if (patchRibbonCables.count == 0) {
            activeSupportedRates = supportedRates;
            activeSupportedBits = supportedBits;
            activeBitDepth = [bitDepth unsignedIntValue] ?: 32;
            activeSampleFormat = isFloatSample ? @"float" : @"int";
        }

        [patchRibbonCables addObject:@{
            @"id": key,
            @"name": name,
            @"playbackId": playbackId,
            @"captureId": captureId,
            @"channels": channels,
            @"sampleRate": sampleRate,
            @"bitDepth": bitDepth,
            @"isFloat": @(isFloatSample),
            @"format": formatLabel,
            @"sampleFormat": sampleFormat,
            @"supportedSampleRates": supportedRates,
            @"supportedBitDepths": supportedBits,
            @"online": @(online),
        }];
    }

    BOOL active = patchRibbonCables.count > 0;

    // Re-sync lightweight disk install/config flags whenever CoreAudio cable presence changes.
    BOOL shouldResyncDisk = NO;
    os_unfair_lock_lock(&_lock);
    if (!_hasObservedActive || _lastObservedActive != active) {
        _hasObservedActive = YES;
        _lastObservedActive = active;
        shouldResyncDisk = !_busy;
    }
    os_unfair_lock_unlock(&_lock);
    if (shouldResyncDisk) {
        [self refreshLightweightInstallAndConfig];
    }

    // Detect and pair third-party virtual audio endpoints (BlackHole, Loopback, Omnibus, VB-Cable, Aggregate).
    NSMutableArray<NSDictionary *> *thirdPartyInputs = [NSMutableArray array];
    for (NSDictionary *ep in safeInputs) {
        if (![ep isKindOfClass:NSDictionary.class]) continue;
        if ([ep[@"isVirtual"] boolValue] && !isPatchRibbonEndpoint(ep)) {
            [thirdPartyInputs addObject:ep];
        }
    }
    NSMutableSet<NSString *> *pairedInputIds = [NSMutableSet set];
    NSMutableArray<NSDictionary *> *thirdPartyCables = [NSMutableArray array];

    for (NSDictionary *outEp in safeOutputs) {
        if (![outEp isKindOfClass:NSDictionary.class]) continue;
        if (![outEp[@"isVirtual"] boolValue] || isPatchRibbonEndpoint(outEp)) continue;
        NSString *outId = [outEp[@"id"] isKindOfClass:NSString.class] ? outEp[@"id"] : @"";
        NSString *outName = [outEp[@"name"] isKindOfClass:NSString.class] ? outEp[@"name"] : outId;
        NSNumber *outChannels = [outEp[@"channels"] isKindOfClass:NSNumber.class] ? outEp[@"channels"] : @2;
        if (!outId.length) continue;

        NSDictionary *matchedInput = nil;
        for (NSDictionary *inEp in thirdPartyInputs) {
            NSString *inId = [inEp[@"id"] isKindOfClass:NSString.class] ? inEp[@"id"] : @"";
            if (inId.length && ![pairedInputIds containsObject:inId] && [inId isEqualToString:outId]) {
                matchedInput = inEp;
                break;
            }
        }
        if (!matchedInput && outName.length) {
            for (NSDictionary *inEp in thirdPartyInputs) {
                NSString *inId = [inEp[@"id"] isKindOfClass:NSString.class] ? inEp[@"id"] : @"";
                NSString *inName = [inEp[@"name"] isKindOfClass:NSString.class] ? inEp[@"name"] : @"";
                if (inId.length && ![pairedInputIds containsObject:inId] &&
                    [inName caseInsensitiveCompare:outName] == NSOrderedSame) {
                    matchedInput = inEp;
                    break;
                }
            }
        }

        NSString *captureId = @"";
        BOOL healthy = YES;
        NSString *warning = @"";
        NSNumber *outRate = [outEp[@"sampleRate"] isKindOfClass:NSNumber.class] ? outEp[@"sampleRate"] : @0;
        NSNumber *outBits = [outEp[@"bitDepth"] isKindOfClass:NSNumber.class] ? outEp[@"bitDepth"] : @32;
        BOOL outIsFloat = [outEp[@"isFloat"] isKindOfClass:NSNumber.class] ? [outEp[@"isFloat"] boolValue] : YES;
        if (matchedInput) {
            captureId = [matchedInput[@"id"] isKindOfClass:NSString.class] ? matchedInput[@"id"] : @"";
            if (captureId.length) [pairedInputIds addObject:captureId];
            unsigned rOut = [outRate unsignedIntValue];
            unsigned rIn = [matchedInput[@"sampleRate"] isKindOfClass:NSNumber.class]
                ? [matchedInput[@"sampleRate"] unsignedIntValue] : 0;
            if (rOut > 0 && rIn > 0 && rOut != rIn) {
                healthy = NO;
                warning = [NSString stringWithFormat:
                    @"Sample rate mismatch between playback (%u Hz) and capture (%u Hz). Match rates in Audio MIDI Setup.",
                    rOut, rIn];
            }
        }
        [thirdPartyCables addObject:@{
            @"name": outName,
            @"playbackId": outId,
            @"captureId": captureId,
            @"channels": outChannels,
            @"sampleRate": outRate,
            @"bitDepth": outBits,
            @"isFloat": @(outIsFloat),
            @"healthy": @(healthy),
            @"warning": warning,
        }];
    }

    for (NSDictionary *inEp in thirdPartyInputs) {
        NSString *inId = [inEp[@"id"] isKindOfClass:NSString.class] ? inEp[@"id"] : @"";
        if (!inId.length || [pairedInputIds containsObject:inId]) continue;
        NSString *inName = [inEp[@"name"] isKindOfClass:NSString.class] ? inEp[@"name"] : inId;
        NSNumber *inChannels = [inEp[@"channels"] isKindOfClass:NSNumber.class] ? inEp[@"channels"] : @2;
        NSNumber *inRate = [inEp[@"sampleRate"] isKindOfClass:NSNumber.class] ? inEp[@"sampleRate"] : @0;
        NSNumber *inBits = [inEp[@"bitDepth"] isKindOfClass:NSNumber.class] ? inEp[@"bitDepth"] : @32;
        BOOL inIsFloat = [inEp[@"isFloat"] isKindOfClass:NSNumber.class] ? [inEp[@"isFloat"] boolValue] : YES;
        [thirdPartyCables addObject:@{
            @"name": inName,
            @"playbackId": @"",
            @"captureId": inId,
            @"channels": inChannels,
            @"sampleRate": inRate,
            @"bitDepth": inBits,
            @"isFloat": @(inIsFloat),
            @"healthy": @YES,
            @"warning": @"",
        }];
    }

    [thirdPartyCables sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        return [a[@"name"] localizedStandardCompare:b[@"name"]];
    }];

    os_unfair_lock_lock(&_lock);
    BOOL installed = _installed;
    BOOL bundledAvailable = _bundledAvailable;
    NSString *signingStatus = _signingStatus ?: @"not_bundled";
    NSString *version = _version ?: kDefaultVersion;
    NSInteger cableCount = _cableCount;
    NSInteger channelsPerCable = _channelsPerCable;
    BOOL busy = _busy;
    NSString *busyText = _busyStatusText ?: @"";
    NSString *lastError = _lastError ?: @"";
    os_unfair_lock_unlock(&_lock);

    NSString *statusText = @"";
    NSString *actionHint = @"";
    if (busy) {
        statusText = busyText.length ? busyText : @"Updating Patch Ribbon Cable HAL driver…";
        actionHint = @"Approve the macOS administrator prompt if requested. Core Audio will reload automatically.";
    } else if (installed && active) {
        NSUInteger liveCount = patchRibbonCables.count;
        NSString *rateSummary = hasMultipleRates ? @"multi-rate"
            : (uniformRate ? formatRateLabel(uniformRate) : @"48 kHz");
        NSString *formatSummary = [NSString stringWithFormat:@"%u-bit %@",
            activeBitDepth, [activeSampleFormat isEqualToString:@"float"] ? @"float" : @"PCM"];
        if (static_cast<NSInteger>(liveCount) != cableCount) {
            statusText = [NSString stringWithFormat:
                @"Patch Ribbon Cable v%@ active (%lu live, %ld configured · %ld ch · %@ · %@).",
                version, (unsigned long)liveCount, (long)cableCount, (long)channelsPerCable, rateSummary, formatSummary];
            actionHint = @"Apply configuration to reload Core Audio with the updated cable count.";
        } else {
            statusText = [NSString stringWithFormat:
                @"Patch Ribbon Cable v%@ active — %lu virtual %@ (%ld ch · %@ · %@).",
                version, (unsigned long)liveCount, liveCount == 1 ? @"cable" : @"cables",
                (long)channelsPerCable, rateSummary, formatSummary];
            actionHint = @"Route any app or input to Patch Ribbon Cable A–D, then select that cable as an input in OBS, Zoom, Discord, or your DAW.";
        }
    } else if (installed && !active) {
        statusText = @"Patch Ribbon Cable is installed in /Library/Audio/Plug-Ins/HAL, waiting for Core Audio.";
        actionHint = @"Apply configuration or refresh status to restart coreaudiod and bring virtual cables online.";
    } else if (bundledAvailable) {
        statusText = @"Patch Ribbon Cable HAL add-on is bundled and ready to install.";
        actionHint = [signingStatus isEqualToString:@"signed_notarized"]
            ? @"Install 1–4 zero-latency Core Audio virtual cables (2 ch or 8 ch, requires macOS administrator approval)."
            : @"Local development build (ad-hoc signed). Install 1–4 Core Audio virtual cables with administrator approval.";
    } else {
        statusText = @"Patch Ribbon Cable HAL driver is not installed (driver bundle not found in app resources).";
        actionHint = thirdPartyCables.count > 0
            ? [NSString stringWithFormat:@"%lu third-party virtual audio %@ available for routing.",
                (unsigned long)thirdPartyCables.count, thirdPartyCables.count == 1 ? @"device is" : @"devices are"]
            : @"Build Patch Ribbon via macos/build.sh to embed PatchRibbonCable.driver, or use a third-party virtual audio device.";
    }

    return @{
        @"platform": @"macos",
        @"installed": @(installed),
        @"active": @(active),
        @"bundledAvailable": @(bundledAvailable),
        @"signingStatus": signingStatus,
        @"version": version,
        @"cableCount": @(cableCount),
        @"maxCables": @(kMaxCableCount),
        @"channelsPerCable": @(channelsPerCable),
        @"supportedSampleRates": activeSupportedRates,
        @"supportedBitDepths": activeSupportedBits,
        @"patchRibbonCables": patchRibbonCables,
        @"thirdPartyCables": thirdPartyCables,
        @"statusText": statusText,
        @"actionHint": actionHint,
        @"busy": @(busy),
        @"lastError": lastError,
    };
}

- (void)notifyStatusChangedOnMainQueueWithFollowUp:(BOOL)followUp {
    PRCableStatusHandler handler = self.onStatusChange;
    if (!handler) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        handler();
    });
    if (followUp) {
        __weak PRCableManager *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(750 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            PRCableManager *strongSelf = weakSelf;
            if (!strongSelf) return;
            [strongSelf refreshLightweightInstallAndConfig];
            PRCableStatusHandler laterHandler = strongSelf.onStatusChange;
            if (laterHandler) laterHandler();
        });
    }
}

- (BOOL)validateCableCount:(nullable id)rawCount
          channelsPerCable:(nullable id)rawChannels
             outCableCount:(NSInteger *)outCableCount
               outChannels:(NSInteger *)outChannels
                  outError:(NSString **)outError {
    os_unfair_lock_lock(&_lock);
    NSInteger currentCount = _cableCount;
    NSInteger currentChannels = _channelsPerCable;
    os_unfair_lock_unlock(&_lock);

    NSInteger count = currentCount;
    if (rawCount && rawCount != NSNull.null) {
        if (!parseStrictInteger(rawCount, &count) || count < kMinCableCount || count > kMaxCableCount) {
            if (outError) *outError = @"Cable count must be an integer between 1 and 4.";
            return NO;
        }
    }

    NSInteger channels = currentChannels;
    if (rawChannels && rawChannels != NSNull.null) {
        if (!parseStrictInteger(rawChannels, &channels) || (channels != 2 && channels != 8)) {
            if (outError) *outError = @"Channels per cable must be 2 (Stereo) or 8 (7.1).";
            return NO;
        }
    }

    *outCableCount = count;
    *outChannels = channels;
    return YES;
}

- (BOOL)installWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable {
    return [self enqueueInstallOrConfigure:YES rawCableCount:cableCount rawChannels:channelsPerCable];
}

- (BOOL)configureWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable {
    return [self enqueueInstallOrConfigure:NO rawCableCount:cableCount rawChannels:channelsPerCable];
}

- (BOOL)enqueueInstallOrConfigure:(BOOL)forceCopyDriver
                    rawCableCount:(nullable id)rawCount
                      rawChannels:(nullable id)rawChannels {
    NSInteger count = kDefaultCableCount;
    NSInteger channels = kDefaultChannelsPerCable;
    NSString *validationError = nil;
    if (![self validateCableCount:rawCount channelsPerCable:rawChannels
                    outCableCount:&count outChannels:&channels outError:&validationError]) {
        os_unfair_lock_lock(&_lock);
        _lastError = validationError ?: @"Invalid virtual cable configuration.";
        os_unfair_lock_unlock(&_lock);
        [self notifyStatusChangedOnMainQueueWithFollowUp:NO];
        return NO;
    }

    os_unfair_lock_lock(&_lock);
    if (_readOnly) {
        _lastError = @"Virtual cable installation is disabled in read-only test mode.";
        os_unfair_lock_unlock(&_lock);
        return NO;
    }
    if (_busy) {
        os_unfair_lock_unlock(&_lock);
        return NO;
    }
    _busy = YES;
    _busyStatusText = forceCopyDriver
        ? @"Installing Patch Ribbon Cable HAL driver…"
        : @"Applying Patch Ribbon Cable configuration…";
    _lastError = @"";
    os_unfair_lock_unlock(&_lock);

    dispatch_async(_workQueue, ^{
        @autoreleasepool {
            [self performInstallOrConfigureOnWorkQueue:forceCopyDriver cableCount:count channelsPerCable:channels];
        }
    });
    return YES;
}

- (void)performInstallOrConfigureOnWorkQueue:(BOOL)forceCopyDriver
                                  cableCount:(NSInteger)cableCount
                            channelsPerCable:(NSInteger)channelsPerCable {
    if (cableCount < kMinCableCount || cableCount > kMaxCableCount ||
        (channelsPerCable != 2 && channelsPerCable != 8)) {
        [self finishOperationWithError:@"Invalid virtual cable configuration." followUp:NO];
        return;
    }

    NSString *bundledCandidate = discoverBundledDriverPath();
    BOOL installedNow = directoryContainsBundlePlist(kInstalledDriverPath);
    BOOL copyDriver = forceCopyDriver || !installedNow;
    if (!forceCopyDriver && installedNow && bundledCandidate.length > 0) {
        NSString *installedVer = readBundleShortVersion(kInstalledDriverPath);
        NSString *bundledVer = readBundleShortVersion(bundledCandidate);
        if (bundledVer.length && ![bundledVer isEqualToString:installedVer]) {
            copyDriver = YES;
        }
    }

    NSString *resolvedDriverPath = nil;
    if (copyDriver) {
        resolvedDriverPath = canonicalPath(bundledCandidate);
        if (!resolvedDriverPath.length || !directoryContainsBundlePlist(resolvedDriverPath) ||
            !isValidPosixPath(resolvedDriverPath, @"/PatchRibbonCable.driver")) {
            [self finishOperationWithError:
                @"Bundled PatchRibbonCable.driver was not found inside the application bundle."
                                  followUp:NO];
            return;
        }
        BOOL driverSigValid = NO;
        BOOL driverDevID = NO;
        verifyBundleCodeSignature(resolvedDriverPath, &driverSigValid, &driverDevID);
        if (!driverSigValid) {
            [self finishOperationWithError:
                @"Bundled PatchRibbonCable.driver failed macOS code signature verification."
                                  followUp:NO];
            return;
        }
        NSString *hostBundlePath = NSBundle.mainBundle.bundlePath ?: @"";
        if ([hostBundlePath.pathExtension.lowercaseString isEqualToString:@"app"]) {
            BOOL hostSigValid = NO;
            BOOL hostDevID = NO;
            verifyBundleCodeSignature(hostBundlePath, &hostSigValid, &hostDevID);
            if (hostSigValid && hostDevID && !driverDevID) {
                [self finishOperationWithError:
                    @"Bundled PatchRibbonCable.driver is not signed with a matching Developer ID certificate."
                                      followUp:NO];
                return;
            }
        }
    } else if (!installedNow) {
        [self finishOperationWithError:@"Patch Ribbon Cable HAL driver is not installed." followUp:NO];
        return;
    }

    NSString *quotedConfigDir = posixSingleQuote(kConfigDirPath);
    NSString *quotedStagedConfig = posixSingleQuote([kConfigDirPath stringByAppendingPathComponent:@".cable.json.tmp"]);
    NSString *quotedFinalConfig = posixSingleQuote(kConfigFilePath);

    NSMutableString *script = [NSMutableString stringWithFormat:
        @"set -eu\n"
        @"mkdir -p %@\n"
        @"chown root:wheel %@\n"
        @"chmod 755 %@\n"
        @"rm -f %@\n"
        @"printf '{\\n  \"cableCount\": %ld,\\n  \"channelsPerCable\": %ld\\n}\\n' > %@\n"
        @"chown root:wheel %@\n"
        @"chmod 644 %@\n"
        @"mv -f %@ %@\n",
        quotedConfigDir,
        quotedConfigDir,
        quotedConfigDir,
        quotedStagedConfig,
        (long)cableCount, (long)channelsPerCable, quotedStagedConfig,
        quotedStagedConfig,
        quotedStagedConfig,
        quotedStagedConfig, quotedFinalConfig];

    if (copyDriver) {
        NSString *quotedSourceDriver = posixSingleQuote(resolvedDriverPath);
        NSString *quotedDestDriver = posixSingleQuote(kInstalledDriverPath);
        [script appendFormat:
            @"mkdir -p '/Library/Audio/Plug-Ins/HAL'\n"
            @"rm -rf %@\n"
            @"ditto %@ %@\n"
            @"chown -R root:wheel %@\n"
            @"chmod -R a+rX %@\n",
            quotedDestDriver,
            quotedSourceDriver, quotedDestDriver,
            quotedDestDriver,
            quotedDestDriver];
    }

    BOOL wasCanceled = NO;
    NSString *execError = [self runScriptAndRestartAudio:script wasCanceled:&wasCanceled];

    if (execError) {
        [self finishOperationWithError:execError followUp:NO];
        return;
    }
    if (wasCanceled) {
        [self finishOperationWithError:@"" followUp:NO];
        return;
    }

    // Give restarted coreaudiod up to ~5s on the background queue to publish the HAL endpoints.
    for (int attempt = 0; attempt < 33; ++attempt) {
        NSUInteger liveCount = 0;
        if (coreAudioHasPatchRibbonCables(&liveCount) && static_cast<NSInteger>(liveCount) == cableCount) {
            break;
        }
        [NSThread sleepForTimeInterval:0.15];
    }

    [self finishOperationWithError:@"" followUp:YES];
}

- (BOOL)uninstall {
    os_unfair_lock_lock(&_lock);
    if (_readOnly) {
        _lastError = @"Virtual cable uninstallation is disabled in read-only test mode.";
        os_unfair_lock_unlock(&_lock);
        return NO;
    }
    if (_busy) {
        os_unfair_lock_unlock(&_lock);
        return NO;
    }
    _busy = YES;
    _busyStatusText = @"Removing Patch Ribbon Cable HAL driver…";
    _lastError = @"";
    os_unfair_lock_unlock(&_lock);

    dispatch_async(_workQueue, ^{
        @autoreleasepool {
            [self performUninstallOnWorkQueue];
        }
    });
    return YES;
}

- (void)performUninstallOnWorkQueue {
    NSFileManager *fm = NSFileManager.defaultManager;
    BOOL driverPresent = [fm fileExistsAtPath:kInstalledDriverPath];
    BOOL configPresent = [fm fileExistsAtPath:kConfigFilePath];
    if (!driverPresent && !configPresent && !coreAudioHasPatchRibbonCables(nullptr)) {
        [self finishOperationWithError:@"" followUp:NO];
        return;
    }

    NSString *script = [NSString stringWithFormat:
        @"set -eu\n"
        @"rm -rf %@\n"
        @"rm -f %@ %@\n",
        posixSingleQuote(kInstalledDriverPath),
        posixSingleQuote(kConfigFilePath),
        posixSingleQuote([kConfigDirPath stringByAppendingPathComponent:@".cable.json.tmp"])];

    BOOL wasCanceled = NO;
    NSString *execError = [self runScriptAndRestartAudio:script wasCanceled:&wasCanceled];
    if (execError) {
        [self finishOperationWithError:execError followUp:NO];
        return;
    }
    if (wasCanceled) {
        [self finishOperationWithError:@"" followUp:NO];
        return;
    }

    for (int attempt = 0; attempt < 33; ++attempt) {
        if (coreAudioHasDefaultOutput() && !coreAudioHasPatchRibbonCables(nullptr)) break;
        [NSThread sleepForTimeInterval:0.15];
    }

    [self finishOperationWithError:@"" followUp:YES];
}

// The script announces the restart after the password prompt and the file changes,
// then gives the app a second to close its devices. Audio keeps running through the
// prompt, and a cancelled or failed change never interrupts it.
- (nullable NSString *)runScriptAndRestartAudio:(NSString *)changes wasCanceled:(BOOL *)outWasCanceled {
    NSString *announcement = [@"com.aceachillez.patchribbon.audio-restart." stringByAppendingString:NSUUID.UUID.UUIDString];
    __weak PRCableManager *weakSelf = self;
    int token = NOTIFY_TOKEN_INVALID;
    notify_register_dispatch(announcement.UTF8String, &token, dispatch_get_main_queue(), ^(int) {
        [weakSelf audioWillRestart];
    });
    AudioObjectPropertyAddress restartedKey{kAudioHardwarePropertyServiceRestarted,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    dispatch_semaphore_t restarted = dispatch_semaphore_create(0);
    dispatch_queue_t listenerQueue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    AudioObjectPropertyListenerBlock listener = ^(UInt32, const AudioObjectPropertyAddress *) {
        dispatch_semaphore_signal(restarted);
    };
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &restartedKey, listenerQueue, listener);

    NSString *script = [changes stringByAppendingFormat:
        @"(/usr/bin/notifyutil -p %@ >/dev/null 2>&1 && /bin/sleep 1) || true\n"
        @"(/bin/launchctl kickstart -kp system/com.apple.audio.coreaudiod >/dev/null 2>&1 || /usr/bin/killall -9 coreaudiod >/dev/null 2>&1 || true)\n",
        announcement];
    BOOL canceled = NO;
    NSString *error = [self runPrivilegedShellScript:script wasCanceled:&canceled];
    // Until this arrives, device queries can still answer from before the restart.
    if (!error && !canceled) dispatch_semaphore_wait(restarted, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));

    AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &restartedKey, listenerQueue, listener);
    if (token != NOTIFY_TOKEN_INVALID) notify_cancel(token);
    if (outWasCanceled) *outWasCanceled = canceled;
    return error;
}

- (void)audioWillRestart {
    os_unfair_lock_lock(&_lock);
    const BOOL current = _busy;
    if (current) _restartingAudio = YES;
    os_unfair_lock_unlock(&_lock);
    PRCableStatusHandler handler = self.onStatusChange;
    if (current && handler) handler();
}

- (nullable NSString *)runPrivilegedShellScript:(NSString *)shellScript wasCanceled:(BOOL *)outWasCanceled {
    if (outWasCanceled) *outWasCanceled = NO;
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/osascript"];
    // Static AppleScript receives shellScript out-of-band via argv[1], avoiding AppleScript string interpolation.
    task.arguments = @[
        @"-e", @"on run argv",
        @"-e", @"do shell script (item 1 of argv) with administrator privileges",
        @"-e", @"end run",
        shellScript
    ];
    NSPipe *outPipe = [NSPipe pipe];
    NSPipe *errPipe = [NSPipe pipe];
    task.standardOutput = outPipe;
    task.standardError = errPipe;

    NSError *launchErr = nil;
    if (![task launchAndReturnError:&launchErr]) {
        return launchErr.localizedDescription ?: @"Could not launch macOS administrator prompt (/usr/bin/osascript).";
    }
    (void)[outPipe.fileHandleForReading readDataToEndOfFile];
    NSData *errData = [errPipe.fileHandleForReading readDataToEndOfFile];
    [task waitUntilExit];

    if (task.terminationStatus == 0) return nil;

    NSString *stderrText = [[NSString alloc] initWithData:errData encoding:NSUTF8StringEncoding] ?: @"";
    BOOL canceled = NO;
    NSString *message = cleanPrivilegeError(stderrText, task.terminationStatus, &canceled);
    if (outWasCanceled) *outWasCanceled = canceled;
    return canceled ? nil : message;
}

- (void)finishOperationWithError:(NSString *)error followUp:(BOOL)followUp {
    [self refreshCachedDiskState];
    os_unfair_lock_lock(&_lock);
    _busy = NO;
    _restartingAudio = NO;
    _busyStatusText = @"";
    _lastError = error ?: @"";
    os_unfair_lock_unlock(&_lock);
    [self notifyStatusChangedOnMainQueueWithFollowUp:followUp];
}

@end
