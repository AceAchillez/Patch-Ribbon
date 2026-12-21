#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/CoreAudio.h>

#import "AudioGraph.h"
#import "CableManager.h"
#import "RouteState.h"
#import "WorkspaceLock.h"

#include "dsp.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mach/mach_time.h>
#include <numbers>
#include <vector>

// Stands in for the installer. No driver change and no coreaudiod restart.
@interface PRFakeCables : NSObject <PRCableManaging>
@property(nonatomic, getter=isReadOnly) BOOL readOnly;
@property(nonatomic, getter=isBusy) BOOL busy;
@property(nonatomic, getter=isRestartingAudio) BOOL restartingAudio;
@property(nonatomic, copy, nullable) PRCableStatusHandler onStatusChange;
@end
@implementation PRFakeCables
- (NSDictionary *)statusDictionaryWithOutputs:(NSArray<NSDictionary *> *)outputs inputs:(NSArray<NSDictionary *> *)inputs {
    (void)outputs; (void)inputs;
    return @{};
}
- (void)refreshStatus {}
- (BOOL)installWithCableCount:(id)count channelsPerCable:(id)channels { (void)count; (void)channels; return NO; }
- (BOOL)configureWithCableCount:(id)count channelsPerCable:(id)channels { (void)count; (void)channels; return NO; }
- (BOOL)uninstall { return NO; }
@end

namespace {
using patch_ribbon::StereoFrame;
constexpr std::array<double, 4> frequencies{557, 911, 1427, 1889};

void require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
}

bool waitFor(double seconds, const std::function<bool()> &done) {
    const auto until = NSProcessInfo.processInfo.systemUptime + seconds;
    while (!done()) {
        if (NSProcessInfo.processInfo.systemUptime > until) return false;
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
    }
    return true;
}

// Fake endpoints on the unknown audio object. Every real open of them fails cleanly.
void stuckOpenTests() {
    NSDictionary *input = @{@"id": @"in", @"name": @"Test Input", @"object": @0, @"channels": @2, @"sampleRate": @48000};
    NSDictionary *output = @{@"id": @"out", @"name": @"Test Output", @"object": @0, @"channels": @2, @"sampleRate": @48000};
    NSDictionary *route = @{@"id": @"r", @"enabled": @YES, @"sourceKind": @"capture", @"sourceEndpointId": @"in",
        @"destEndpointId": @"out", @"srcChL": @0, @"srcChR": @1, @"destChL": @0, @"destChR": @1};
    PRAudioGraph *graph = [PRAudioGraph new];
    graph.asyncSetup = YES;
    const int opened = [PRAudioGraph verifyOpenCount], nodes = [PRAudioGraph verifyLiveNodes];
    const auto opens = [&] { return [PRAudioGraph verifyOpenCount] - opened; };
    const auto refresh = [&] {
        [graph rebuildWithRoutes:@[route] inputs:@[input] outputs:@[output]];
        return [graph statusForRoute:@"r"];
    };
    const auto stuck = [](NSDictionary *status) {
        return [status[@"state"] isEqual:@"error"] && [status[@"reason"] containsString:@"Test Output is not responding"];
    };
    [PRAudioGraph verifyHoldOpens:3];
    require([refresh()[@"state"] isEqual:@"retrying"], "a new open is reported as opening");
    require(waitFor(2, [&] { return opens() == 1; }), "the first open is blocked in Core Audio");
    [graph verifyAdvance:4.5];
    require([refresh()[@"state"] isEqual:@"retrying"], "a slow open is not a fault yet");
    [graph verifyAdvance:1];
    require(stuck(refresh()) && opens() == 1, "a stuck open names the device and is not retried at once");
    [graph verifyAdvance:5];
    require(stuck(refresh()) && waitFor(2, [&] { return opens() == 2; }), "a stuck open is retried after ten seconds");
    [graph verifyAdvance:500];
    require(stuck(refresh()) && !waitFor(0.3, [&] { return opens() > 2; }), "at most two opens wait on one device");
    [PRAudioGraph verifyReleaseOpen];
    require(waitFor(2, [&] { return refresh(), opens() == 3; }), "retries continue once a blocked open returns");
    [graph rebuildWithRoutes:@[] inputs:@[] outputs:@[]];
    [PRAudioGraph verifyReleaseOpen];
    [PRAudioGraph verifyReleaseOpen];
    require(waitFor(2, [&] { return [PRAudioGraph verifyLiveNodes] == nodes; }), "every late open is released");
    require([[graph statusForRoute:@"r"] count] == 0 && !graph.hasMeterSources, "late opens leave no state behind");

    // Switching a route off and on while its device hangs starts an open that
    // knows nothing of the first. It still counts towards the limit.
    const int before = [PRAudioGraph verifyOpenCount];
    [PRAudioGraph verifyHoldOpens:3];
    refresh();
    require(waitFor(2, [&] { return [PRAudioGraph verifyOpenCount] == before + 1; }), "the device hangs again");
    [graph rebuildWithRoutes:@[] inputs:@[] outputs:@[]];
    refresh();
    require(waitFor(2, [&] { return [PRAudioGraph verifyOpenCount] == before + 2; }), "a route switched back on opens its device");
    [graph verifyAdvance:500];
    refresh();
    require(!waitFor(0.3, [&] { return [PRAudioGraph verifyOpenCount] > before + 2; }),
            "opens started by an edit count towards the two per device");
    [graph rebuildWithRoutes:@[] inputs:@[] outputs:@[]];
    [PRAudioGraph verifyReleaseOpen];
    [PRAudioGraph verifyReleaseOpen];
    require(waitFor(2, [&] { return [PRAudioGraph verifyLiveNodes] == nodes; }), "those opens are released too");
    [PRAudioGraph verifyHoldOpens:0];
    puts("PASS: stuck device opens time out, name the device, back off, stay bounded, and clean up late returns");
}

void audioRestartTests() {
    PRRouteState *state = [[PRRouteState alloc] initWithStateURL:nil asynchronousGraph:NO];
    PRFakeCables *cables = [PRFakeCables new];
    state.cables = cables;
    require([state handleCommand:@{@"cmd": @"addRoute", @"sourceKind": @"system", @"destEndpointId": @"missing"}], "add route");
    const auto current = [&] { return (NSDictionary *)[state.snapshot[@"routes"] firstObject]; };
    cables.busy = YES;
    cables.onStatusChange();
    require(!state.graph.suspended && [current()[@"state"] isEqual:@"waiting_output"], "routes stay live through the password prompt");
    cables.restartingAudio = YES;
    cables.onStatusChange();
    require(state.graph.suspended && [current()[@"state"] isEqual:@"retrying"] &&
        [current()[@"reason"] containsString:@"resumes by itself"], "routes wait while audio restarts");
    [state refreshInventory];
    require([state handleCommand:@{@"cmd": @"updateRoute", @"id": current()[@"id"], @"patch": @{@"destChL": @1}}] &&
        [current()[@"state"] isEqual:@"retrying"], "an edit during the restart does not reopen devices");
    cables.busy = cables.restartingAudio = NO;
    cables.onStatusChange();
    require(!state.graph.suspended && [current()[@"state"] isEqual:@"waiting_output"], "routes rebuild once audio is back");
    puts("PASS: routes close for a cable driver restart and rebuild afterwards");
}

void unitTests() {
    NSURL *root = [NSURL fileURLWithPath:[NSTemporaryDirectory()
        stringByAppendingPathComponent:NSUUID.UUID.UUIDString] isDirectory:YES];
    NSURL *url = [root URLByAppendingPathComponent:@"state.json"];
    PRRouteState *state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:NO];
    require([state.snapshot[@"panicMute"] boolValue], "launch must engage Safe Mute");
    require([state handleCommand:@{@"cmd": @"addRoute", @"sourceKind": @"system", @"destEndpointId": @"missing"}],
            "add a route to a missing output");
    NSDictionary *route = [state.snapshot[@"routes"] firstObject];
    require([route[@"autoMutedForSafety"] boolValue] && [route[@"state"] isEqual:@"waiting_output"],
            "system route is muted by default and keeps its offline diagnostic");
    require([state handleCommand:@{@"cmd": @"saveSnapshot", @"slot": @1, @"name": @"Test"}], "save scene");
    [state flush];
    require([state handleCommand:@{@"cmd": @"clearAllRoutes"}], "clear");
    require([state handleCommand:@{@"cmd": @"undo"}] && [state.snapshot[@"routes"] count] == 1, "undo clear");
    require([state handleCommand:@{@"cmd": @"clearAllRoutes"}], "clear again");
    [state flush];
    require([@"{" writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:nil], "corrupt test primary");
    state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:NO];
    require([state.snapshot[@"routes"] count] == 1, "recover backup routes");
    require([state.snapshot[@"panicMute"] boolValue], "recovered state also starts Safe Muted");
    require([state handleCommand:@{@"cmd": @"recallSnapshot", @"slot": @1}], "recover scene");
    require([state handleCommand:@{@"cmd": @"setRestoreOnLaunch", @"enabled": @NO}], "disable restore");
    [state flush];
    state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:NO];
    require([state.snapshot[@"routes"] count] == 0, "disabled restore starts empty");
    require([state handleCommand:@{@"cmd": @"setRestoreOnLaunch", @"enabled": @YES}], "re-enable restore");
    [state flush];
    state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:NO];
    require([state.snapshot[@"routes"] count] == 1, "settings-only edits preserve suspended routes");

    int lock = lockWorkspace(root);
    require(lock >= 0 && lockWorkspace(root) == -1 && errno == EWOULDBLOCK, "only one workspace writer");
    close(lock);
    lock = lockWorkspace(root);
    require(lock >= 0, "workspace lock is reusable");
    close(lock);

    [@"{\"version\":3,\"routes\":[]}" writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:nil];
    NSData *future = [NSData dataWithContentsOfURL:url];
    state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:NO];
    [state handleCommand:@{@"cmd": @"setRestoreOnLaunch", @"enabled": @NO}];
    [state flush];
    require([future isEqual:[NSData dataWithContentsOfURL:url]], "future schema remains intact");

    [NSFileManager.defaultManager removeItemAtURL:root error:nil];
    puts("PASS: Safe Mute, offline routes, engine Undo, scenes, atomic persistence, backup recovery");
    auto *guard = [[PRRouteState alloc] initWithStateURL:nil asynchronousGraph:NO];
    auto add = ^NSString *(NSString *from, NSString *to) {
        require([guard handleCommand:@{@"cmd": @"addRoute", @"sourceKind": @"capture",
            @"sourceEndpointId": from, @"destEndpointId": to}], "create mock route");
        return [[guard.snapshot[@"routes"] lastObject] objectForKey:@"id"];
    };
    auto edit = ^(NSString *identifier, NSDictionary *patch) {
        require([guard handleCommand:@{@"cmd": @"updateRoute", @"id": identifier, @"patch": patch}], "edit mock route");
    };
    auto blocked = ^bool(NSString *identifier) {
        for (NSDictionary *entry in guard.snapshot[@"routes"]) {
            if ([entry[@"id"] isEqual:identifier]) return [entry[@"feedbackBlocked"] boolValue];
        }
        return false;
    };
    NSString *back = add(@"mock-B", @"mock-A");
    edit(back, @{@"enabled": @NO, @"muted": @NO});
    NSString *forward = add(@"mock-A", @"mock-B");
    edit(forward, @{@"muted": @NO});
    edit(back, @{@"enabled": @YES});
    require(blocked(back) && !blocked(forward), "resuming a return cannot create a feedback loop");
    NSString *self = add(@"mock-C", @"mock-C");
    edit(self, @{@"muted": @NO});
    require(blocked(self), "unmuting a self-loop remains blocked");
    require([guard handleCommand:@{@"cmd": @"saveSnapshot", @"slot": @1}], "save protected scene");
    require([guard handleCommand:@{@"cmd": @"clearAllRoutes"}], "clear protected scene");
    require([guard handleCommand:@{@"cmd": @"undo"}] && blocked(self), "Undo reapplies feedback protection");
    require([guard handleCommand:@{@"cmd": @"recallSnapshot", @"slot": @1}] && blocked(self),
            "scene recall reapplies feedback protection");
    puts("PASS: feedback protection for paused returns, self-loops, Undo and scene recall");
    require([PRAudioGraph verifyCallbackMix], "Capture/render multichannel summing, splitting, and Safe Mute");
    puts("PASS: real-time callbacks, multichannel pairs, downsampling rejection, summing, splitting, gain ramp, and Safe Mute");
    NSString *failure = [PRAudioGraph verifySleepWake];
    require(!failure, failure.UTF8String ?: "");
    puts("PASS: sleep and wake keep healthy streams, and a stream that stays dead is rebuilt");
    stuckOpenTests();
    audioRestartTests();
}

struct Tone {
    double phase = 0, rate = 0;
    unsigned pair = 0, played = 0;
    std::atomic<unsigned> burst{0};
};

OSStatus toneOutput(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *, const AudioTimeStamp *,
                    AudioBufferList *out, const AudioTimeStamp *, void *context) {
    auto &tone = *static_cast<Tone *>(context);
    if (!out || !out->mNumberBuffers) return noErr;
    const auto burst = tone.burst.load(std::memory_order_relaxed);
    if (burst != tone.played) {
        tone.phase = 0;
        tone.played = burst;
    }
    unsigned frames = 0, channel = 0;
    for (unsigned i = 0; i < out->mNumberBuffers; ++i) {
        auto &buffer = out->mBuffers[i];
        if (buffer.mData && buffer.mNumberChannels) {
            frames = static_cast<unsigned>(buffer.mDataByteSize / sizeof(float) / buffer.mNumberChannels);
            auto *samples = static_cast<float *>(buffer.mData);
            for (unsigned c = 0; c < buffer.mNumberChannels; ++c) {
                const unsigned ch = channel + c;
                for (unsigned n = 0; n < frames; ++n) {
                    samples[n * buffer.mNumberChannels + c] = ch < 2 && burst && tone.phase + n < 7 * tone.rate
                        ? 0.06f * static_cast<float>(std::sin((tone.phase + n) * 2 * std::numbers::pi *
                            frequencies[2 * tone.pair + ch] / tone.rate)) : 0;
                }
            }
        }
        channel += buffer.mNumberChannels;
    }
    tone.phase += frames;
    return noErr;
}

int playFixture(NSDictionary *endpoint, unsigned pair) {
    require(endpoint && pair < 2, "expected a valid donor device and fixture tag");
    AudioObjectID device = [endpoint[@"object"] unsignedIntValue];
    Tone tone{0, [endpoint[@"sampleRate"] doubleValue], pair};
    AudioDeviceIOProcID proc = nullptr;
    require(AudioDeviceCreateIOProcID(device, toneOutput, &tone, &proc) == noErr, "create donor IOProc");
    require(AudioDeviceStart(device, proc) == noErr, "start donor IOProc");
    puts("ready");
    fflush(stdout);
    // The parent starts a bounded burst after Core Audio finishes opening the route.
    for (int command = getchar(); command != EOF; command = getchar()) {
        if (command == 't') tone.burst.fetch_add(1, std::memory_order_relaxed);
    }
    AudioDeviceStop(device, proc);
    AudioDeviceDestroyIOProcID(device, proc);
    return 0;
}

NSDictionary *endpoint(NSArray<NSDictionary *> *devices, NSString *key) {
    for (NSDictionary *device in devices) {
        if ([device[@"id"] isEqual:key] || [device[@"name"] isEqual:key]) return device;
    }
    return nil;
}

float amplitude(const std::vector<StereoFrame> &samples, unsigned side, double rate, double frequency) {
    double re = 0, im = 0;
    for (size_t n = 0; n < samples.size(); ++n) {
        double window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * n / (samples.size() - 1));
        double theta = 2 * std::numbers::pi * frequency * n / rate;
        double value = window * (side ? samples[n].right : samples[n].left);
        re += value * std::cos(theta);
        im += value * std::sin(theta);
    }
    return static_cast<float>(4 * std::hypot(re, im) / samples.size());
}

NSDictionary *fixtureRoute(NSString *routeID, NSTask *child, NSDictionary *dest, BOOL byPID) {
    return @{
        @"id": routeID, @"sourceKind": @"app", @"sourceIdentityKey": byPID ? @"" :
            [@"com.aceachillez.patchribbon.fixture." stringByAppendingString:routeID],
        @"sourcePid": @(child.processIdentifier),
        @"destEndpointId": dest[@"id"], @"enabled": @YES, @"srcChL": @0, @"srcChR": @1, @"destChL": @0, @"destChR": @1
    };
}

NSArray *startFixture(NSDictionary *donor, unsigned pair) {
    NSTask *task = [NSTask new];
    NSPipe *command = [NSPipe pipe], *response = [NSPipe pipe];
    NSString *name = pair == 0 ? @"Patch Ribbon Fixture Primary.app" : @"Patch Ribbon Fixture Decoy.app";
    NSURL *folder = NSBundle.mainBundle.bundleURL.URLByDeletingLastPathComponent;
    task.executableURL = [[[folder URLByAppendingPathComponent:name] URLByAppendingPathComponent:@"Contents/MacOS"]
        URLByAppendingPathComponent:@"Verify"];
    task.arguments = @[@"fixture", donor[@"id"], @(pair).stringValue];
    task.standardInput = command;
    task.standardOutput = response;
    NSError *error = nil;
    require([task launchAndReturnError:&error], error.localizedDescription.UTF8String ?: "launch fixture");
    NSData *ready = [response.fileHandleForReading readDataOfLength:6];
    require([ready isEqual:[@"ready\n" dataUsingEncoding:NSUTF8StringEncoding]], "fixture started");
    return @[task, command];
}

void measure(PRAudioGraph *graph, NSDictionary *dest, BOOL sum, NSArray *routeIDs) {
    NSString *uid = dest[@"id"];
    unsigned rate = [dest[@"sampleRate"] unsignedIntValue];
    std::vector<StereoFrame> samples;
    samples.reserve(rate);
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime, expire = now + 8;
    for (;;) {
        StereoFrame pair;
        while ([graph takeOutput:uid left:&pair.left right:&pair.right]) {
            if (now < expire - 6) continue;
            samples.push_back(pair);
            if (samples.size() >= rate) break;
        }
        if (samples.size() >= rate || now >= expire) break;
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
        now = NSProcessInfo.processInfo.systemUptime;
    }
    for (NSString *routeID in routeIDs) {
        printf("Route %s: %s\n", routeID.UTF8String, [graph statusForRoute:routeID].description.UTF8String);
    }
    require(samples.size() == rate, "received one second of real destination IOProc frames");
    for (unsigned side = 0; side < 2; ++side) {
        std::array<float, 4> a;
        for (unsigned i = 0; i < 4; ++i) a[i] = amplitude(samples, side, rate, frequencies[i]);
        printf("%s %s DFT: %.6f %.6f %.6f %.6f\n", sum ? "sum" : "isolation", side ? "R" : "L",
               a[0], a[1], a[2], a[3]);
        require(a[side] > 0.025f && a[side] < 0.09f, "primary stimulus on correct channel");
        require(a[side] > 31.63f * a[1 - side], "at least 30 dB stereo isolation");
        if (sum) {
            require(a[side + 2] > 0.025f && a[side + 2] < 0.09f, "second app sums on correct side");
            require(a[side + 2] > 31.63f * a[3 - side], "summed stimulus preserves stereo");
        } else {
            require(a[side] > 31.63f * std::max(a[2], a[3]), "at least 30 dB decoy isolation");
        }
    }
}

void verifyContinuousEdits(PRAudioGraph *graph, NSDictionary *dest, NSDictionary *first, NSDictionary *second) {
    NSString *uid = dest[@"id"];
    unsigned rate = [dest[@"sampleRate"] unsignedIntValue];
    StereoFrame sample;
    while ([graph takeOutput:uid left:&sample.left right:&sample.right]) {}
    const auto initial = [graph outputProbeInfo:uid];
    unsigned longFrames = 0, zeroRun = 0, maxZeroRun = 0;
    NSTimeInterval until = NSProcessInfo.processInfo.systemUptime + 3;
    [graph rebuildWithRoutes:@[first]];
    while (longFrames < rate / 2 && NSProcessInfo.processInfo.systemUptime < until) {
        while ([graph takeOutput:uid left:&sample.left right:&sample.right]) {
            if (std::max(std::abs(sample.left), std::abs(sample.right)) < 0.0001f) {
                maxZeroRun = std::max(maxZeroRun, ++zeroRun);
            } else zeroRun = 0;
            if (++longFrames == rate / 4) [graph rebuildWithRoutes:@[first, second]];
        }
        [NSThread sleepForTimeInterval:0.004];
    }
    auto ending = [graph outputProbeInfo:uid];
    require(longFrames >= rate / 2 && maxZeroRun <= 8, "a healthy live route is continuous through route remove and add");
    require([ending[@"frames"] unsignedIntValue] > [initial[@"frames"] unsignedIntValue] &&
        [ending[@"overruns"] isEqual:initial[@"overruns"]] &&
        [ending[@"clockGaps"] isEqual:initial[@"clockGaps"]], "the same output probe continued without dropped frames or clock gaps");
    printf("Continuous edit check: %u frames, longest near-zero run %u frames, probe drops and clock gaps unchanged\n",
           longFrames, maxZeroRun);

    while ([graph takeOutput:uid left:&sample.left right:&sample.right]) {}
    graph.safeMuted = YES;
    // Discard the in-flight buffer and the 15 ms fade, then require exact digital silence.
    const unsigned muteBudget = 2 * [dest[@"bufferFrames"] unsignedIntValue] + rate * 15 / 1000;
    unsigned frames = 0;
    until = NSProcessInfo.processInfo.systemUptime + 3;
    while (frames < muteBudget + rate / 4 && NSProcessInfo.processInfo.systemUptime < until) {
        while ([graph takeOutput:uid left:&sample.left right:&sample.right]) {
            if (++frames > muteBudget) require(sample.left == 0 && sample.right == 0, "live Safe Mute reaches exact silence");
        }
        [NSThread sleepForTimeInterval:0.004];
    }
    require(frames >= muteBudget + rate / 4, "live Safe Mute receives the expected number of frames");
    printf("Safe Mute: %u frames captured, silent after a %u-frame budget\n", frames, muteBudget);
}

void live(NSString *donorName, NSString *destName, bool sharedOutput, BOOL byPID) {
    int lock = lockWorkspace(patchRibbonWorkspace());
    require(lock >= 0, "close Patch Ribbon before starting the live verifier");
    PRAudioGraph *graph = [PRAudioGraph new];
    auto endpoints = [graph endpointsForInput:NO];
    NSDictionary *donor = endpoint(endpoints, donorName), *dest = endpoint(endpoints, destName);
    require(donor && dest && (sharedOutput || ![donor[@"id"] isEqual:dest[@"id"]]),
            "select distinct Core Audio outputs or use live-shared for a destination-callback-only check");
    printf("Donor %s (%s) %s Hz %s frames; dest %s (%s) %s Hz %s frames\n",
           [donor[@"name"] UTF8String], [donor[@"id"] UTF8String], [donor[@"sampleRate"] stringValue].UTF8String,
           [donor[@"bufferFrames"] stringValue].UTF8String,
           [dest[@"name"] UTF8String], [dest[@"id"] UTF8String], [dest[@"sampleRate"] stringValue].UTF8String,
           [dest[@"bufferFrames"] stringValue].UTF8String);
    fflush(stdout);
    NSArray *primary = startFixture(donor, 0), *decoy = startFixture(donor, 1);
    printf("Source selector: %s\n", byPID ? "process ID control" : "distinct application bundle identities");
    NSDictionary *first = fixtureRoute(@"primary", primary[0], dest, byPID), *second = fixtureRoute(@"decoy", decoy[0], dest, byPID);
    auto burst = ^{
        for (NSArray *child in @[primary, decoy]) {
            [((NSPipe *)child[1]).fileHandleForWriting writeData:[@"t" dataUsingEncoding:NSUTF8StringEncoding]];
        }
    };
    graph.safeMuted = NO;
    [graph rebuildWithRoutes:@[first]];
    burst();
    measure(graph, dest, NO, @[@"primary"]);
    [graph rebuildWithRoutes:@[first, second]];
    burst();
    measure(graph, dest, YES, @[@"primary", @"decoy"]);
    verifyContinuousEdits(graph, dest, first, second);
    graph.safeMuted = YES;
    [graph rebuildWithRoutes:@[]];
    for (NSArray *child in @[primary, decoy]) {
        [((NSPipe *)child[1]).fileHandleForWriting closeFile];
        [(NSTask *)child[0] waitUntilExit];
    }
    close(lock);
    puts("PASS: live Core Audio process-tap isolation and output bus summing");
}

NSDictionary *hardwareRoute(NSDictionary *source, NSDictionary *dest) {
    return @{@"id": @"route", @"enabled": @YES, @"sourceKind": @"capture", @"sourceEndpointId": source[@"id"],
        @"destEndpointId": dest[@"id"], @"srcChL": @0, @"srcChR": @1, @"destChL": @0, @"destChR": @1};
}

UInt32 deviceValue(NSDictionary *endpoint, UInt32 selector, UInt32 scope = kAudioObjectPropertyScopeGlobal) {
    AudioObjectPropertyAddress key{selector, scope, kAudioObjectPropertyElementMain};
    UInt32 value = 0, size = sizeof(value);
    AudioObjectGetPropertyData([endpoint[@"object"] unsignedIntValue], &key, 0, nullptr, &size, &value);
    return value;
}

// Needs no capture permission. Without it macOS supplies silence at full rate.
void recover(NSString *sourceName, NSString *destName) {
    int lock = lockWorkspace(patchRibbonWorkspace());
    require(lock >= 0, "close Patch Ribbon before starting the live verifier");
    PRAudioGraph *graph = [PRAudioGraph new];
    graph.asyncSetup = YES;
    NSDictionary *source = endpoint([graph endpointsForInput:YES], sourceName);
    NSDictionary *dest = endpoint([graph endpointsForInput:NO], destName);
    require(source && dest && ![source[@"id"] isEqual:dest[@"id"]], "select two different devices");
    NSArray *routes = @[hardwareRoute(source, dest)];
    const auto live = [&] {
        [graph rebuildWithRoutes:routes];
        return [@[@"running", @"no_signal"] containsObject:[graph statusForRoute:@"route"][@"state"] ?: @""];
    };
    const auto idle = [&] {
        return !deviceValue(source, kAudioDevicePropertyDeviceIsRunning) &&
            !deviceValue(dest, kAudioDevicePropertyDeviceIsRunning) && [PRAudioGraph verifyLiveNodes] == 0;
    };
    const auto clock = [] { return NSProcessInfo.processInfo.systemUptime; };
    // Real callbacks refresh the running stream after the simulated time jump.
    const auto advance = [&](double seconds) {
        [graph verifyAdvance:seconds];
        waitFor(0.1, [] { return false; });
    };
    auto start = clock();
    if (!waitFor(7, live)) {
        NSDictionary *status = [graph statusForRoute:@"route"];
        const auto asked = clock();
        [graph endpointsForInput:YES];
        [graph endpointsForInput:NO];
        printf("After 7 s the route reports %s: %s\nThe device list still answers in %.0f ms\n",
               [status[@"state"] UTF8String], [status[@"reason"] UTF8String], 1000 * (clock() - asked));
        require(false, "the route starts");
    }
    printf("Route opened in %.0f ms\n", 1000 * (clock() - start));

    graph.suspended = YES;
    start = clock();
    [graph rebuildWithRoutes:routes];
    require(waitFor(5, idle), "suspending closes both devices");
    printf("Suspended: both devices closed in %.0f ms (the installer waits 1000 ms)\n", 1000 * (clock() - start));
    graph.suspended = NO;
    start = clock();
    require(waitFor(5, live), "the route resumes by itself");
    printf("Resumed in %.0f ms\n", 1000 * (clock() - start));

    [graph rebuildWithRoutes:@[]];
    require(waitFor(5, idle), "close before the stuck open check");
    const int opened = [PRAudioGraph verifyOpenCount];
    [PRAudioGraph verifyHoldOpens:1];
    [graph rebuildWithRoutes:routes];
    require(waitFor(2, [&] { return [PRAudioGraph verifyOpenCount] == opened + 1; }), "the first open hangs");
    advance(6);
    [graph rebuildWithRoutes:routes];
    printf("Hung open reports: %s\n", [[graph statusForRoute:@"route"][@"reason"] UTF8String]);
    require([[graph statusForRoute:@"route"][@"state"] isEqual:@"error"], "the hung open is reported");
    advance(5);
    require(waitFor(5, [&] { return live() && [PRAudioGraph verifyLiveNodes] == 3; }), "the retry goes live beside the hung open");
    const auto before = [graph outputProbeInfo:dest[@"id"]];
    [PRAudioGraph verifyReleaseOpen];
    require(waitFor(5, [&] { return [PRAudioGraph verifyLiveNodes] == 2; }), "the late open starts, then closes itself");
    require(!waitFor(1, [&] { return !live(); }), "the live route is unaffected by the late open");
    const auto after = [graph outputProbeInfo:dest[@"id"]];
    require([after[@"frames"] unsignedIntValue] > [before[@"frames"] unsignedIntValue] &&
        [after[@"clockGaps"] isEqual:before[@"clockGaps"]], "output frames continue without a clock gap");
    [graph rebuildWithRoutes:@[]];
    require(waitFor(5, idle), "no I/O is left running");
    close(lock);
    puts("PASS: live suspend and resume, and a late device open beside its replacement");
}

double hostSeconds(uint64_t ticks) {
    static const double scale = [] {
        mach_timebase_info_data_t timebase{};
        mach_timebase_info(&timebase);
        return static_cast<double>(timebase.numer) / timebase.denom / 1e9;
    }();
    return static_cast<double>(ticks) * scale;
}

constexpr float pulseLevel = 0.1f;

// Writes single-sample pulses and keeps the device time each one is played at.
struct PulsePlayer {
    double rate = 0;
    std::vector<uint64_t> at;      // Frames since the first callback
    std::vector<double> playedAt;  // Seconds on the host clock
    std::size_t next = 0;
    uint64_t frame = 0;
    std::atomic<bool> done{false};
};

OSStatus playPulses(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *, const AudioTimeStamp *,
                    AudioBufferList *out, const AudioTimeStamp *time, void *context) {
    auto &player = *static_cast<PulsePlayer *>(context);
    if (!out || !(time->mFlags & kAudioTimeStampHostTimeValid)) return noErr;
    unsigned frames = 0;
    for (unsigned i = 0; i < out->mNumberBuffers; ++i) {
        auto &buffer = out->mBuffers[i];
        if (!buffer.mData || !buffer.mNumberChannels) continue;
        std::memset(buffer.mData, 0, buffer.mDataByteSize);
        frames = static_cast<unsigned>(buffer.mDataByteSize / sizeof(float) / buffer.mNumberChannels);
    }
    for (; player.next < player.at.size() && player.at[player.next] < player.frame + frames; ++player.next) {
        const auto offset = static_cast<unsigned>(player.at[player.next] - player.frame);
        for (unsigned i = 0; i < out->mNumberBuffers; ++i) {
            auto &buffer = out->mBuffers[i];
            if (!buffer.mData) continue;
            for (unsigned c = 0; c < buffer.mNumberChannels; ++c)
                static_cast<float *>(buffer.mData)[offset * buffer.mNumberChannels + c] = pulseLevel;
        }
        player.playedAt[player.next] = hostSeconds(time->mHostTime) + offset / player.rate;
    }
    player.frame += frames;
    if (player.next == player.at.size()) player.done.store(true, std::memory_order_release);
    return noErr;
}

// Stores the first channel with the device time of every buffer.
struct PulseRecorder {
    struct Slice { std::size_t first; unsigned count; double at; };
    std::vector<float> samples;
    std::vector<Slice> slices;
    std::size_t used = 0, sliceCount = 0;
};

OSStatus recordPulses(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *in, const AudioTimeStamp *time,
                      AudioBufferList *, const AudioTimeStamp *, void *context) {
    auto &recorder = *static_cast<PulseRecorder *>(context);
    if (!in || !in->mNumberBuffers || !in->mBuffers[0].mData || !in->mBuffers[0].mNumberChannels ||
        !(time->mFlags & kAudioTimeStampHostTimeValid)) return noErr;
    const auto &buffer = in->mBuffers[0];
    const auto frames = static_cast<unsigned>(buffer.mDataByteSize / sizeof(float) / buffer.mNumberChannels);
    if (recorder.used + frames > recorder.samples.size() || recorder.sliceCount == recorder.slices.size()) return noErr;
    for (unsigned n = 0; n < frames; ++n)
        recorder.samples[recorder.used + n] = static_cast<const float *>(buffer.mData)[n * buffer.mNumberChannels];
    recorder.slices[recorder.sliceCount++] = {recorder.used, frames, hostSeconds(time->mHostTime)};
    recorder.used += frames;
    return noErr;
}

// Returns the recording time to allow. Uneven spacing moves the pulses across the device buffers.
double preparePulses(PulsePlayer &player, PulseRecorder &recorder, double playRate, double recordRate, unsigned count) {
    player.rate = playRate;
    auto at = static_cast<uint64_t>(playRate / 4);
    for (unsigned i = 0; i < count; ++i) {
        player.at.push_back(at);
        at += static_cast<uint64_t>(playRate / 5) + i * 197 % 512;
    }
    player.playedAt.resize(count);
    const double seconds = static_cast<double>(at) / playRate + 3;
    recorder.samples.resize(static_cast<std::size_t>(seconds * recordRate));
    recorder.slices.resize(recorder.samples.size() / 16);
    return seconds;
}

std::vector<double> matchPulses(const PulsePlayer &player, const PulseRecorder &recorder, double rate) {
    std::vector<double> delays;
    for (double played : player.playedAt) {
        float peak = 0.3f * pulseLevel;
        double heard = -1;
        for (std::size_t s = 0; s < recorder.sliceCount; ++s) {
            const auto &slice = recorder.slices[s];
            if (slice.at + slice.count / rate < played - 0.01 || slice.at > played + 0.18) continue;
            for (unsigned n = 0; n < slice.count; ++n) {
                const double when = slice.at + n / rate;
                const float level = std::abs(recorder.samples[slice.first + n]);
                if (when < played - 0.01 || when > played + 0.18 || level <= peak) continue;
                peak = level;
                heard = when;
            }
        }
        if (heard >= 0) delays.push_back(heard - played);
    }
    std::sort(delays.begin(), delays.end());
    return delays;
}

// A synthetic 1,000-frame delay, played and recorded in buffers that never line up.
void pulseTimingTest() {
    constexpr unsigned playFrames = 512, recordFrames = 480, delay = 1000, count = 20;
    PulsePlayer player;
    PulseRecorder recorder;
    const auto frames = static_cast<std::size_t>(preparePulses(player, recorder, 48000, 48000, count) * 48000);
    std::vector<float> line(frames + delay + playFrames);
    std::array<float, 2 * playFrames> stereo;
    AudioBufferList buffer{1, {{2, 0, stereo.data()}}};
    const auto stamp = [](std::size_t frame) {
        AudioTimeStamp time{};
        time.mFlags = kAudioTimeStampHostTimeValid;
        time.mHostTime = static_cast<uint64_t>((1000 + frame / 48000.0) / hostSeconds(1));
        return time;
    };
    for (std::size_t at = 0; at + playFrames <= frames; at += playFrames) {
        buffer.mBuffers[0].mDataByteSize = playFrames * 2 * sizeof(float);
        const auto time = stamp(at);
        playPulses(0, nullptr, nullptr, nullptr, &buffer, &time, &player);
        for (unsigned n = 0; n < playFrames; ++n) line[at + delay + n] = stereo[2 * n];
    }
    for (std::size_t at = 0; at + recordFrames <= frames; at += recordFrames) {
        buffer.mBuffers[0].mDataByteSize = recordFrames * 2 * sizeof(float);
        for (unsigned n = 0; n < recordFrames; ++n) stereo[2 * n] = stereo[2 * n + 1] = line[at + n];
        const auto time = stamp(at);
        recordPulses(0, nullptr, &buffer, &time, nullptr, nullptr, &recorder);
    }
    const auto delays = matchPulses(player, recorder, 48000);
    require(player.done.load() && delays.size() == count && std::abs(delays.front() * 48000 - delay) < 0.1 &&
        std::abs(delays.back() * 48000 - delay) < 0.1, "the latency timer recovers a known delay to the sample");
    puts("PASS: latency timer recovers a known 1,000-frame delay to the sample across unaligned buffers");
}

std::vector<double> pulseDelays(NSDictionary *play, NSDictionary *record, unsigned count) {
    PulsePlayer player;
    PulseRecorder recorder;
    const double rate = [record[@"sampleRate"] doubleValue];
    const double seconds = preparePulses(player, recorder, [play[@"sampleRate"] doubleValue], rate, count);
    const AudioObjectID from = [play[@"object"] unsignedIntValue], to = [record[@"object"] unsignedIntValue];
    AudioDeviceIOProcID playing = nullptr, recording = nullptr;
    require(AudioDeviceCreateIOProcID(to, recordPulses, &recorder, &recording) == noErr &&
        AudioDeviceStart(to, recording) == noErr, "start the recorder");
    require(AudioDeviceCreateIOProcID(from, playPulses, &player, &playing) == noErr &&
        AudioDeviceStart(from, playing) == noErr, "start the pulse player");
    const bool finished = waitFor(seconds, [&] { return player.done.load(std::memory_order_acquire); });
    waitFor(0.4, [] { return false; });
    AudioDeviceStop(from, playing);
    AudioDeviceStop(to, recording);
    AudioDeviceDestroyIOProcID(from, playing);
    AudioDeviceDestroyIOProcID(to, recording);
    require(finished, "play every pulse");
    return matchPulses(player, recorder, rate);
}

NSDictionary *summary(const std::vector<double> &delays, unsigned sent, double rate) {
    NSMutableDictionary *result = [@{@"sent": @(sent), @"detected": @(delays.size())} mutableCopy];
    if (delays.empty()) return result;
    const auto n = delays.size();
    const std::pair<NSString *, double> rows[]{{@"min", delays.front()}, {@"median", (delays[(n - 1) / 2] + delays[n / 2]) / 2},
        {@"p95", delays[static_cast<std::size_t>(std::ceil(0.95 * n)) - 1]}, {@"max", delays.back()}};
    for (const auto &[name, seconds] : rows) {
        result[[name stringByAppendingString:@"Ms"]] = @(std::round(seconds * 1e6) / 1e3);
        result[[name stringByAppendingString:@"Frames"]] = @(std::round(seconds * rate * 10) / 10);
    }
    return result;
}

NSDictionary *deviceTiming(NSDictionary *device) {
    return @{@"name": device[@"name"], @"sampleRate": device[@"sampleRate"], @"bufferFrames": device[@"bufferFrames"],
        @"inputLatencyFrames": @(deviceValue(device, kAudioDevicePropertyLatency, kAudioDevicePropertyScopeInput)),
        @"outputLatencyFrames": @(deviceValue(device, kAudioDevicePropertyLatency, kAudioDevicePropertyScopeOutput)),
        @"inputSafetyFrames": @(deviceValue(device, kAudioDevicePropertySafetyOffset, kAudioDevicePropertyScopeInput)),
        @"outputSafetyFrames": @(deviceValue(device, kAudioDevicePropertySafetyOffset, kAudioDevicePropertyScopeOutput))};
}

int latency(NSString *sourceName, NSString *destName, unsigned count) {
    require(count >= 5 && count <= 1000, "use 5 to 1000 pulses");
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] == AVAuthorizationStatusNotDetermined) {
        puts("Waiting up to 60 s for the macOS microphone prompt. Reading a cable's input needs it.");
        fflush(stdout);
        auto answered = std::make_shared<std::atomic<bool>>(false);
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) { answered->store(true); }];
        waitFor(60, [&] { return answered->load(); });
    }
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] != AVAuthorizationStatusAuthorized) {
        fputs("BLOCKED: allow microphone access for this program in System Settings > Privacy & Security > Microphone.\n", stderr);
        return 2;
    }
    int lock = lockWorkspace(patchRibbonWorkspace());
    require(lock >= 0, "close Patch Ribbon before measuring");
    PRAudioGraph *graph = [PRAudioGraph new];
    NSDictionary *source = endpoint([graph endpointsForInput:YES], sourceName);
    NSDictionary *dest = endpoint([graph endpointsForInput:NO], destName);
    require(source && dest && ![source[@"id"] isEqual:dest[@"id"]] &&
        endpoint([graph endpointsForInput:NO], source[@"id"]) && endpoint([graph endpointsForInput:YES], dest[@"id"]),
        "select two different loopback devices");
    const double sourceRate = [source[@"sampleRate"] doubleValue], destRate = [dest[@"sampleRate"] doubleValue];

    const unsigned baselineCount = std::max(5u, count / 3);
    const auto baseline = pulseDelays(source, source, baselineCount);
    graph.safeMuted = NO;
    [graph rebuildWithRoutes:@[hardwareRoute(source, dest)]];
    waitFor(1, [] { return false; });
    const auto total = pulseDelays(source, dest, count);
    NSDictionary *status = [graph statusForRoute:@"route"];
    graph.safeMuted = YES;
    [graph rebuildWithRoutes:@[]];
    close(lock);

    printf("Route pulse delays, sorted, ms:");
    for (double delay : total) printf(" %.3f", 1000 * delay);
    puts("");
    NSDictionary *totals = summary(total, count, destRate), *baselines = summary(baseline, baselineCount, sourceRate);
    NSMutableDictionary *result = [@{@"mode": @"latency", @"source": deviceTiming(source), @"destination": deviceTiming(dest),
        @"total": totals, @"baseline": baselines,
        @"reportedLatencyMs": status[@"latencyMs"] ?: @0, @"underruns": status[@"underruns"] ?: @0,
        @"overruns": status[@"overruns"] ?: @0, @"hardResets": status[@"hardResets"] ?: @0} mutableCopy];
    if (!total.empty() && !baseline.empty()) {
        result[@"routeMedianMs"] = @(std::round(([totals[@"medianMs"] doubleValue] - [baselines[@"medianMs"] doubleValue]) * 1e3) / 1e3);
    }
    NSData *json = [NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingSortedKeys error:nil];
    printf("%.*s\n", static_cast<int>(json.length), static_cast<const char *>(json.bytes));
    if (total.size() < 0.8 * count || baseline.size() < 0.8 * baselineCount) {
        fputs("FAIL: fewer than 80 percent of the pulses were detected\n", stderr);
        return 1;
    }
    return 0;
}
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setvbuf(stdout, nullptr, _IOLBF, 0);
        if (argc == 4 && (strcmp(argv[1], "live") == 0 || strcmp(argv[1], "live-shared") == 0 ||
                          strcmp(argv[1], "live-pid") == 0)) {
            live(@(argv[2]), @(argv[3]), strcmp(argv[1], "live-shared") == 0, strcmp(argv[1], "live-pid") == 0);
        } else if (argc == 4 && strcmp(argv[1], "recover") == 0) {
            recover(@(argv[2]), @(argv[3]));
        } else if ((argc == 4 || argc == 5) && strcmp(argv[1], "latency") == 0) {
            return latency(@(argv[2]), @(argv[3]), argc == 5 ? static_cast<unsigned>(atoi(argv[4])) : 60);
        } else if (argc == 3 && strcmp(argv[1], "output") == 0) {
            PRAudioGraph *graph = [PRAudioGraph new];
            NSDictionary *dest = endpoint([graph endpointsForInput:NO], @(argv[2]));
            require(dest && [dest[@"channels"] unsignedIntValue] >= 2, "expected a stereo output");
            NSDictionary *result = [PRAudioGraph verifyPlayback:dest];
            printf("%s (%s), %s Hz, %s frames/buffer: %s\n", [dest[@"name"] UTF8String], [dest[@"id"] UTF8String],
                [dest[@"sampleRate"] stringValue].UTF8String, [dest[@"bufferFrames"] stringValue].UTF8String,
                result.description.UTF8String);
            require([result[@"frames"] unsignedIntValue] >= [dest[@"sampleRate"] unsignedIntValue] / 4,
                    "Core Audio did not render the expected Safe-Muted output frames");
            puts("PASS: live output-only Core Audio rendering with Safe Mute");
        } else if (argc == 4 && strcmp(argv[1], "fixture") == 0) {
            PRAudioGraph *graph = [PRAudioGraph new];
            return playFixture(endpoint([graph endpointsForInput:NO], @(argv[2])), static_cast<unsigned>(atoi(argv[3])));
        } else {
            require(argc == 1, "usage: Verify [live|live-shared|live-pid donor-output destination-output | "
                    "output destination-output | recover source destination | latency source-cable destination-cable [pulses]]");
            unitTests();
            pulseTimingTest();
        }
    }
    return 0;
}
