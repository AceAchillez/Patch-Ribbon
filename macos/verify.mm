#import <AppKit/AppKit.h>
#import <CoreAudio/CoreAudio.h>

#import "AudioGraph.h"
#import "RouteState.h"
#import "WorkspaceLock.h"

#include "dsp.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <vector>

namespace {
using patch_ribbon::StereoFrame;
constexpr std::array<double, 4> frequencies{557, 911, 1427, 1889};

void require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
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
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 4 && (strcmp(argv[1], "live") == 0 || strcmp(argv[1], "live-shared") == 0 ||
                          strcmp(argv[1], "live-pid") == 0)) {
            live(@(argv[2]), @(argv[3]), strcmp(argv[1], "live-shared") == 0, strcmp(argv[1], "live-pid") == 0);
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
            require(argc == 1, "usage: Verify [live|live-shared|live-pid donor-output destination-output | output destination-output]");
            unitTests();
        }
    }
    return 0;
}
