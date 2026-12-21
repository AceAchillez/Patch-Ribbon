#import "RouteState.h"
#import "AudioGraph.h"
#import "CableManager.h"

#include <cmath>

namespace {
NSDictionary *defaultRoute() {
    return @{
        @"id": @"", @"sourceKind": @"app", @"sourcePid": @0, @"sourceExe": @"",
        @"sourceIdentityKey": @"", @"sourceName": @"", @"sourceEndpointId": @"",
        @"destEndpointId": @"", @"destName": @"", @"gainDb": @0, @"muted": @NO,
        @"solo": @NO, @"swapLR": @NO, @"mono": @NO, @"enabled": @YES,
        @"srcChL": @0, @"srcChR": @1, @"inputMode": @"stereo",
        @"destChL": @0, @"destChR": @1, @"autoMutedForSafety": @NO,
    };
}

BOOL flag(id value, BOOL fallback) {
    return [value isKindOfClass:NSNumber.class] ? [value boolValue] : fallback;
}

NSString *string(id value) {
    return [value isKindOfClass:NSString.class] ? value : @"";
}

NSDictionary *normalize(NSDictionary *base, NSDictionary *patch, BOOL allowSource) {
    NSMutableDictionary *route = [base mutableCopy];
    for (NSString *key in @[@"muted", @"solo", @"swapLR", @"mono", @"enabled", @"autoMutedForSafety"]) {
        if ([patch[key] isKindOfClass:NSNumber.class]) route[key] = @([patch[key] boolValue]);
    }
    for (NSString *key in @[@"destEndpointId", @"destName"]) {
        if ([patch[key] isKindOfClass:NSString.class]) route[key] = patch[key];
    }
    if (allowSource) {
        for (NSString *key in @[@"sourceName", @"sourceExe", @"sourceIdentityKey", @"sourceEndpointId"]) {
            route[key] = string(patch[key]);
        }
        if ([@[@"app", @"capture", @"system"] containsObject:string(patch[@"sourceKind"])]) {
            route[@"sourceKind"] = patch[@"sourceKind"];
        }
        if ([patch[@"sourcePid"] isKindOfClass:NSNumber.class] && [patch[@"sourcePid"] intValue] > 0) {
            route[@"sourcePid"] = @([patch[@"sourcePid"] intValue]);
        }
        if (string(patch[@"id"]).length) route[@"id"] = patch[@"id"];
    }

    for (NSString *key in @[@"srcChL", @"srcChR", @"destChL", @"destChR"]) {
        if ([patch[key] isKindOfClass:NSNumber.class]) {
            auto n = [patch[key] integerValue];
            if (n >= 0 && n < 4096) route[key] = @(n);
        }
    }
    if ([@[@"stereo", @"mono_l", @"mono_r"] containsObject:string(patch[@"inputMode"])]) {
        route[@"inputMode"] = patch[@"inputMode"];
    }
    if ([patch[@"gainDb"] isKindOfClass:NSNumber.class]) {
        double gain = [patch[@"gainDb"] doubleValue];
        if (std::isfinite(gain)) route[@"gainDb"] = @(fmax(-90, fmin(18, gain)));
    }
    return route;
}

NSArray<NSDictionary *> *loadRoutes(id source) {
    NSMutableArray *result = [NSMutableArray array];
    NSMutableSet *identifiers = [NSMutableSet set];
    if (![source isKindOfClass:NSArray.class]) return result;
    for (id item in source) {
        if (![item isKindOfClass:NSDictionary.class] || result.count >= 128) continue;
        NSMutableDictionary *route = [normalize(defaultRoute(), item, YES) mutableCopy];
        if ([route[@"sourceKind"] isEqual:@"app"]) {
            NSString *identity = route[@"sourceIdentityKey"];
            if (!identity.length || [identity hasPrefix:@"pid:"] || [identity hasPrefix:@"live-pid:"]) {
                route[@"sourceIdentityKey"] = @"";
                route[@"sourcePid"] = @0;
            }
        }
        NSString *identifier = route[@"id"];
        if (!identifier.length || ![route[@"destEndpointId"] length] ||
            [identifiers containsObject:identifier]) continue;
        [identifiers addObject:identifier];
        [result addObject:route];
    }
    return result;
}

NSDictionary *readState(NSURL *url, BOOL *future = nullptr) {
    NSData *data = [NSData dataWithContentsOfURL:url];
    if (!data) return nil;
    id doc = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![doc isKindOfClass:NSDictionary.class] || ![doc[@"version"] isKindOfClass:NSNumber.class]) return nil;
    NSInteger version = [doc[@"version"] integerValue];
    if (future && version > 2) *future = YES;
    if ((version != 1 && version != 2) || ![doc[@"routes"] isKindOfClass:NSArray.class]) return nil;
    return doc;
}

NSString *canonicalCableId(NSString *uid) {
    NSString *lower = uid.lowercaseString;
    if (![lower hasPrefix:@"com.patchribbon.cable."]) return nil;
    NSString *rest = [lower substringFromIndex:@"com.patchribbon.cable.".length];
    NSRange dot = [rest rangeOfString:@"."];
    NSString *slot = dot.location == NSNotFound ? rest : [rest substringToIndex:dot.location];
    return slot.length ? [@"com.patchribbon.cable." stringByAppendingString:slot] : nil;
}

NSSet<NSString *> *devicePath(NSString *uid, NSDictionary<NSString *, NSArray *> *members) {
    NSMutableSet *path = [NSMutableSet set];
    if (!uid.length) return path;
    NSMutableArray *remaining = [NSMutableArray arrayWithObject:uid];
    while (remaining.count) {
        NSString *entry = remaining.lastObject;
        [remaining removeLastObject];
        if ([path containsObject:entry]) continue;
        [path addObject:entry];
        NSString *cableBase = canonicalCableId(entry);
        if (cableBase.length) [path addObject:cableBase];
        if (members[entry]) [remaining addObjectsFromArray:members[entry]];
    }
    return path;
}

NSDictionary *fallbackCableStatus(NSArray *outputs, NSArray *inputs) {
    NSMutableArray *patchCables = [NSMutableArray array];
    NSMutableArray *thirdParty = [NSMutableArray array];
    NSMutableSet *seenPatch = [NSMutableSet set];
    NSMutableSet *seenThird = [NSMutableSet set];
    for (NSDictionary *ep in [outputs arrayByAddingObjectsFromArray:inputs]) {
        NSString *uid = string(ep[@"id"]);
        if (!uid.length) continue;
        if ([ep[@"isPatchRibbonCable"] boolValue] || [uid hasPrefix:@"com.patchribbon.cable."]) {
            if ([seenPatch containsObject:uid]) continue;
            [seenPatch addObject:uid];
            [patchCables addObject:@{
                @"id": uid, @"name": string(ep[@"name"]),
                @"playbackId": uid, @"captureId": uid,
                @"channels": ep[@"channels"] ?: @2, @"sampleRate": ep[@"sampleRate"] ?: @48000,
                @"online": @YES,
            }];
        } else if ([ep[@"isVirtual"] boolValue] && ![seenThird containsObject:uid]) {
            [seenThird addObject:uid];
            [thirdParty addObject:@{
                @"name": string(ep[@"name"]), @"playbackId": uid, @"captureId": uid,
                @"channels": ep[@"channels"] ?: @2, @"healthy": @YES, @"warning": @"",
            }];
        }
    }
    return @{
        @"platform": @"macos", @"installed": @NO, @"active": @(patchCables.count > 0),
        @"bundledAvailable": @NO, @"signingStatus": @"not_bundled", @"version": @"0.5.0",
        @"cableCount": @2, @"maxCables": @4, @"channelsPerCable": @2,
        @"supportedSampleRates": @[@44100, @48000, @88200, @96000, @176400, @192000],
        @"supportedBitDepths": @[@16, @24, @32],
        @"patchRibbonCables": patchCables, @"thirdPartyCables": thirdParty,
        @"statusText": @"Virtual cable add-on unavailable in verify harness.",
        @"actionHint": @"", @"busy": @NO, @"lastError": @"",
    };
}

NSArray<NSDictionary *> *safeRoutes(NSArray<NSDictionary *> *routes, NSArray<NSDictionary *> *previous,
                                    NSArray *inputs, NSArray *outputs) {
    NSMutableDictionary *members = [NSMutableDictionary dictionary];
    for (NSDictionary *device in [inputs arrayByAddingObjectsFromArray:outputs]) {
        if ([device[@"members"] count]) members[device[@"id"]] = device[@"members"];
    }
    NSMutableDictionary *old = [NSMutableDictionary dictionary];
    for (NSDictionary *route in previous) old[route[@"id"]] = route;
    NSMutableArray *ordered = [NSMutableArray array], *changed = [NSMutableArray array];
    for (NSDictionary *route in routes) {
        NSDictionary *prior = old[route[@"id"]];
        BOOL kept = [prior[@"enabled"] boolValue] && ![prior[@"muted"] boolValue] &&
            [prior[@"destEndpointId"] isEqual:route[@"destEndpointId"]] &&
            [prior[@"sourceEndpointId"] isEqual:route[@"sourceEndpointId"]];
        [(kept ? ordered : changed) addObject:route];
    }
    [ordered addObjectsFromArray:changed];
    NSMutableDictionary *blockedRoutes = [NSMutableDictionary dictionary];
    NSMutableArray<NSArray<NSSet *> *> *edges = [NSMutableArray array];
    for (NSDictionary *route in ordered) {
        if (![route[@"sourceKind"] isEqual:@"capture"] || ![route[@"enabled"] boolValue] ||
            [route[@"muted"] boolValue]) continue;
        NSSet *source = devicePath(route[@"sourceEndpointId"], members);
        NSSet *destination = devicePath(route[@"destEndpointId"], members);
        NSMutableSet *reachable = [destination mutableCopy];
        for (NSUInteger pass = 0; pass < edges.count; ++pass) {
            NSUInteger count = reachable.count;
            for (NSArray<NSSet *> *edge in edges) {
                if ([reachable intersectsSet:edge[0]]) [reachable unionSet:edge[1]];
            }
            if (count == reachable.count) break;
        }
        if ([reachable intersectsSet:source]) {
            NSMutableDictionary *blocked = [route mutableCopy];
            blocked[@"muted"] = @YES;
            blocked[@"feedbackBlocked"] = @YES;
            blocked[@"reason"] = [NSString stringWithFormat:@"Feedback protection blocked %@ → %@.",
                [route[@"sourceName"] length] ? route[@"sourceName"] : route[@"sourceEndpointId"],
                [route[@"destName"] length] ? route[@"destName"] : route[@"destEndpointId"]];
            blockedRoutes[route[@"id"]] = blocked;
        } else {
            [edges addObject:@[source, destination]];
        }
    }
    NSMutableArray *result = [NSMutableArray arrayWithCapacity:routes.count];
    for (NSDictionary *route in routes) [result addObject:blockedRoutes[route[@"id"]] ?: route];
    return result;
}

}

@implementation PRRouteState {
    NSURL *_url;
    NSArray<NSDictionary *> *_routes, *_effectiveRoutes, *_apps, *_inputs, *_outputs;
    NSMutableArray<NSDictionary *> *_undo;
    NSMutableDictionary<NSNumber *, NSDictionary *> *_scenes;
    NSString *_saveError;
    NSUInteger _revision;
    NSInteger _activeSlot;
    BOOL _sceneModified, _restore, _dirty;
    NSTimeInterval _lastEdit, _gainUndoAt;
    NSString *_gainUndoID;
    NSArray<NSDictionary *> *_suspendedRoutes;
    BOOL _safeMuted, _futureState;

}

- (instancetype)initWithStateURL:(NSURL *)url asynchronousGraph:(BOOL)asynchronous {
    if ((self = [super init])) {
        _url = url;
        _graph = [PRAudioGraph new];
        _safeMuted = YES;
        _graph.asyncSetup = asynchronous;
        _undo = [NSMutableArray array];
        _scenes = [NSMutableDictionary dictionary];
        _saveError = @"";
        _revision = 1;
        NSDictionary *doc = readState(url, &_futureState);
        if (!doc && !_futureState) doc = readState([url URLByAppendingPathExtension:@"bak"], &_futureState);
        _restore = flag(doc[@"restoreOnLaunch"], YES);
        _suspendedRoutes = _restore ? nil : loadRoutes(doc[@"routes"]);
        _routes = _restore ? loadRoutes(doc[@"routes"]) : @[];
        if (_futureState) _saveError = @"This workspace was saved by a newer version. Its files are protected.";
        id scenes = doc[@"scenes"];
        if ([scenes isKindOfClass:NSArray.class]) {
            for (NSDictionary *item in scenes) {
                if (![item isKindOfClass:NSDictionary.class] || ![item[@"slot"] isKindOfClass:NSNumber.class]) continue;
                NSInteger slot = [item[@"slot"] integerValue];
                if (slot >= 1 && slot <= 6) _scenes[@(slot)] = @{
                    @"slot": @(slot), @"name": string(item[@"name"]), @"routes": loadRoutes(item[@"routes"]),
                };
            }
        }
        [self refreshInventory];
#ifndef PATCH_RIBBON_VERIFY
        Class cableClass = NSClassFromString(@"PRCableManager");
        if (cableClass) {
            id<PRCableManaging> manager = [[cableClass alloc] init];
            manager.readOnly = !asynchronous;
            self.cables = manager;
        }
#endif
    }
    return self;
}

- (void)setCables:(id<PRCableManaging>)cables {
    _cables = cables;
    if (_cables) {
        __weak PRRouteState *weakSelf = self;
        _cables.onStatusChange = ^{
            [weakSelf noteCableStatusChanged];
        };
    }
}

- (void)noteCableStatusChanged {
    ++_revision;
    _graph.suspended = _cables.restartingAudio;
    if (_graph.suspended) [self rebuildGraph];
    else [self refreshInventory];
}

- (BOOL)isSafeMuted { return _safeMuted; }
- (BOOL)hasRoutes { return _routes.count > 0; }

- (void)rebuildGraph {
    [_graph rebuildWithRoutes:_effectiveRoutes];
}

- (void)refreshInventory {
    // Device queries block or come back empty while coreaudiod restarts.
    if (_graph.suspended) return;
    NSArray *apps = [_graph applications], *inputs = [_graph endpointsForInput:YES], *outputs = [_graph endpointsForInput:NO];
    BOOL inventoryChanged = ![_apps isEqual:apps] || ![_inputs isEqual:inputs] || ![_outputs isEqual:outputs];
    if (inventoryChanged) ++_revision;
    _apps = apps;
    _inputs = inputs;
    _outputs = outputs;
    _effectiveRoutes = safeRoutes(_routes, _effectiveRoutes, _inputs, _outputs);
    [_graph rebuildWithRoutes:_effectiveRoutes inputs:inputs outputs:outputs];
    if (_dirty && NSProcessInfo.processInfo.systemUptime - _lastEdit >= 0.4) [self flush];
}

- (void)flush {
    if (!_dirty || !_url || _futureState) return;
    NSError *error = nil;
    NSURL *backup = [_url URLByAppendingPathExtension:@"bak"];
    NSData *data = [NSJSONSerialization dataWithJSONObject:@{
        @"version": @2, @"restoreOnLaunch": @(_restore), @"routes": _suspendedRoutes ?: _routes, @"scenes": _scenes.allValues,
    } options:NSJSONWritingPrettyPrinted error:&error];
    NSFileManager *files = NSFileManager.defaultManager;
    if (data && [files createDirectoryAtURL:_url.URLByDeletingLastPathComponent
                withIntermediateDirectories:YES attributes:@{NSFilePosixPermissions: @0700} error:&error]) {
        NSData *previous = [NSData dataWithContentsOfURL:_url];
        BOOL mayWrite = YES, future = NO;
        NSDictionary *valid = readState(_url, &future);
        if (future) {
            _saveError = @"A newer workspace was written while Patch Ribbon was open. Its files are protected.";
            _futureState = YES;
            ++_revision;
            return;
        }
        if (previous && valid) {
            mayWrite = [previous writeToURL:backup options:NSDataWritingAtomic error:&error];
        } else if (previous) {
            NSURL *quarantine = [_url URLByAppendingPathExtension:[@"corrupt-" stringByAppendingString:NSUUID.UUID.UUIDString]];
            mayWrite = [previous writeToURL:quarantine options:NSDataWritingAtomic error:&error];
        }
        if (mayWrite && [data writeToURL:_url options:NSDataWritingAtomic error:&error]) {
            _dirty = NO;
        }
    }
    NSString *message = error.localizedDescription ?: @"";
    if (![_saveError isEqual:message]) ++_revision;
    _saveError = message;
    if (_dirty) _lastEdit = NSProcessInfo.processInfo.systemUptime + 4;
}

- (void)pushUndo:(NSString *)label {
    if (_undo.count == 64) [_undo removeObjectAtIndex:0];
    [_undo addObject:@{@"label": label, @"routes": _routes, @"slot": @(_activeSlot), @"modified": @(_sceneModified)}];
}

- (BOOL)handleCommand:(NSDictionary *)message {
    NSString *cmd = string(message[@"cmd"]);
    NSString *identifier = string(message[@"id"]);
    NSUInteger index = [_routes indexOfObjectPassingTest:^BOOL(NSDictionary *route, NSUInteger i, BOOL *stop) {
        (void)i; (void)stop;
        return [route[@"id"] isEqual:identifier];
    }];
    NSInteger slot = [message[@"slot"] isKindOfClass:NSNumber.class] ? [message[@"slot"] integerValue] : 0;
    BOOL rebuild = NO, persist = YES, mix = NO;
    if ([cmd isEqual:@"addRoute"]) {
        if (_routes.count >= 128) return NO;
        NSMutableDictionary *route = [normalize(defaultRoute(), message, YES) mutableCopy];
        if (![route[@"destEndpointId"] length] ||
            ([route[@"sourceKind"] isEqual:@"capture"] && ![route[@"sourceEndpointId"] length])) return NO;
        route[@"id"] = NSUUID.UUID.UUIDString;
        route[@"autoMutedForSafety"] = @([@[@"capture", @"system"] containsObject:route[@"sourceKind"]]);
        if ([route[@"autoMutedForSafety"] boolValue]) route[@"muted"] = @YES;
        NSArray *identityFields = @[@"sourceKind", @"sourcePid", @"sourceIdentityKey", @"sourceEndpointId",
            @"destEndpointId", @"srcChL", @"srcChR", @"inputMode", @"destChL", @"destChR"];
        for (NSDictionary *existing in _routes) {
            BOOL match = YES;
            for (NSString *key in identityFields) {
                if ([key isEqual:@"sourcePid"] && [route[@"sourceIdentityKey"] length]) continue;
                if (![existing[key] isEqual:route[key]]) { match = NO; break; }
            }
            if (match) return NO;
        }
        [self pushUndo:@"Add route"];
        _routes = [_routes arrayByAddingObject:route];
        rebuild = YES;
        _sceneModified = _activeSlot != 0;
    } else if ([cmd isEqual:@"updateRoute"] && index != NSNotFound) {
        id patch = message[@"patch"];
        if (![patch isKindOfClass:NSDictionary.class]) return NO;
        NSDictionary *old = _routes[index];
        NSMutableDictionary *route = [normalize(old, patch, NO) mutableCopy];
        if (![route[@"destEndpointId"] length] || [old isEqual:route]) return NO;
        for (NSString *key in @[@"destEndpointId", @"srcChL", @"srcChR", @"inputMode", @"destChL", @"destChR", @"enabled"]) {
            if (![old[key] isEqual:route[key]]) rebuild = YES;
        }
        if (![old[@"destEndpointId"] isEqual:route[@"destEndpointId"]]) {
            for (NSDictionary *output in _outputs) {
                if ([output[@"id"] isEqual:route[@"destEndpointId"]]) route[@"destName"] = output[@"name"];
            }

        }
        if (patch[@"muted"] && ![route[@"muted"] boolValue]) route[@"autoMutedForSafety"] = @NO;
        BOOL gain = [patch count] == 1 && patch[@"gainDb"];
        auto now = NSProcessInfo.processInfo.systemUptime;
        if (!gain || ![_gainUndoID isEqual:identifier] || now - _gainUndoAt > 0.35) {
            [self pushUndo:gain ? @"Adjust gain" : @"Edit route"];
        }
        _gainUndoID = gain ? identifier : nil;
        _gainUndoAt = now;
        NSMutableArray *list = [_routes mutableCopy];
        list[index] = route;
        _routes = list;
        _sceneModified = _activeSlot != 0;
        mix = YES;
    } else if (([cmd isEqual:@"removeRoute"] && index != NSNotFound) || [cmd isEqual:@"clearAllRoutes"]) {
        if (!_routes.count) return NO;
        [self pushUndo:index == NSNotFound ? @"Clear routes" : @"Remove route"];
        if ([cmd isEqual:@"clearAllRoutes"]) _routes = @[];
        else {
            NSMutableArray *list = [_routes mutableCopy];
            [list removeObjectAtIndex:index];
            _routes = list;
        }
        _sceneModified = _activeSlot != 0;
        rebuild = YES;
    } else if ([cmd isEqual:@"undo"] && _undo.count) {
        NSDictionary *frame = _undo.lastObject;
        _routes = frame[@"routes"];
        _activeSlot = [frame[@"slot"] integerValue];
        _sceneModified = [frame[@"modified"] boolValue];
        [_undo removeLastObject];
        rebuild = YES;
    } else if ([cmd isEqual:@"setPanicMute"]) {
        _safeMuted = flag(message[@"muted"], YES);
        _graph.safeMuted = _safeMuted;
        persist = NO;
    } else if ([cmd isEqual:@"clearClips"]) {
        [_graph clearClips];
        persist = NO;
    } else if ([cmd isEqual:@"setRestoreOnLaunch"]) {
        _restore = flag(message[@"enabled"], YES);
    } else if ([cmd isEqual:@"saveSnapshot"] && slot >= 1 && slot <= 6) {
        NSString *name = string(message[@"name"]);
        _scenes[@(slot)] = @{@"slot": @(slot), @"name": name.length ? name :
            [NSString stringWithFormat:@"Scene %ld", (long)slot], @"routes": _routes};
        _activeSlot = slot;
        _sceneModified = NO;
    } else if ([cmd isEqual:@"recallSnapshot"] && _scenes[@(slot)]) {
        [self pushUndo:@"Recall scene"];
        _routes = _scenes[@(slot)][@"routes"];
        _activeSlot = slot;
        _sceneModified = NO;
        rebuild = YES;
    } else if ([cmd isEqual:@"clearSnapshot"] && _scenes[@(slot)]) {
        [_scenes removeObjectForKey:@(slot)];
        if (_activeSlot == slot) {
            _activeSlot = 0;
            _sceneModified = NO;
        }
    } else if ([cmd isEqual:@"installCableAddon"]) {
        if (!_cables) return NO;
        BOOL started = [_cables installWithCableCount:message[@"cableCount"]
                                     channelsPerCable:message[@"channelsPerCable"]];
        ++_revision;
        return started;
    } else if ([cmd isEqual:@"configureCableAddon"]) {
        if (!_cables) return NO;
        BOOL started = [_cables configureWithCableCount:message[@"cableCount"]
                                       channelsPerCable:message[@"channelsPerCable"]];
        ++_revision;
        return started;
    } else if ([cmd isEqual:@"uninstallCableAddon"]) {
        if (!_cables) return NO;
        BOOL started = [_cables uninstall];
        ++_revision;
        return started;
    } else if ([cmd isEqual:@"refreshCableStatus"]) {
        [_cables refreshStatus];
        [self refreshInventory];
        ++_revision;
        return YES;
    } else {
        return NO;
    }
    if (![cmd isEqual:@"updateRoute"]) _gainUndoID = nil;
    if (rebuild || mix) {
        _suspendedRoutes = nil;
        _effectiveRoutes = safeRoutes(_routes, _effectiveRoutes, _inputs, _outputs);
        if (rebuild) [self rebuildGraph];
        else [_graph updateMixWithRoutes:_effectiveRoutes];
    }
    if (persist) {
        _dirty = YES;
        _lastEdit = NSProcessInfo.processInfo.systemUptime;
    }
    ++_revision;
    return YES;
}

- (NSDictionary *)snapshot {
    NSMutableArray *routes = [NSMutableArray array], *scenes = [NSMutableArray array], *outputs = [NSMutableArray array];
    NSMutableSet *soloed = [NSMutableSet set];
    for (NSDictionary *route in _effectiveRoutes) {
        if ([route[@"solo"] boolValue] && [route[@"enabled"] boolValue] && ![route[@"muted"] boolValue]) {
            [soloed addObject:route[@"destEndpointId"]];
        }
    }
    NSDictionary *meters = [_graph meters][@"dests"];
    for (NSDictionary *endpoint in _outputs) {
        NSMutableDictionary *output = [endpoint mutableCopy];
        output[@"busClipped"] = @([meters[endpoint[@"id"]][4] boolValue]);
        output[@"anySolo"] = @([soloed containsObject:endpoint[@"id"]]);
        [outputs addObject:output];
    }
    for (NSDictionary *config in _effectiveRoutes) {
        NSMutableDictionary *route = [config mutableCopy];
        [route addEntriesFromDictionary:@{
            @"state": @"idle", @"sourceState": @"idle", @"destState": @"idle", @"reason": @"",
            @"sampleRate": @0, @"bufferFrames": @0, @"measuredFillFrames": @0, @"latencyMs": @0,
            @"underruns": @0, @"overruns": @0, @"hardResets": @0, @"discontinuities": @0,
            @"driftPpm": @0, @"clipped": @NO, @"doubleMonitoring": @NO,
            @"originalActive": @NO, @"originalMuted": @NO, @"originalEndpointId": @"", @"originalEndpointName": @"",
        }];
        [route addEntriesFromDictionary:[_graph statusForRoute:config[@"id"]]];
        if ([config[@"feedbackBlocked"] boolValue]) {
            route[@"state"] = @"muted";
            route[@"reason"] = config[@"reason"];
        }
        if ([route[@"sourceState"] isEqual:@"idle"]) route[@"sourceState"] = route[@"state"];
        if ([route[@"destState"] isEqual:@"idle"]) route[@"destState"] = route[@"state"];
        if ([@[@"running", @"no_signal"] containsObject:route[@"state"]] &&
            ([config[@"muted"] boolValue] || _safeMuted)) {
            route[@"state"] = @"muted";
        } else if ([route[@"soloSuppressed"] boolValue]) {
            route[@"state"] = @"solo_suppressed";
        }
        for (NSDictionary *app in _apps) {
            if (![config[@"sourceKind"] isEqual:@"app"] ||
                ![app[@"identityKey"] isEqual:config[@"sourceIdentityKey"]]) continue;
            route[@"sourcePid"] = app[@"pid"];
            route[@"originalActive"] = app[@"active"];
            if ([app[@"active"] boolValue] && [route[@"state"] isEqual:@"no_signal"]) {
                route[@"reason"] = @"If this app is playing audio, check Patch Ribbon’s System Audio Recording access in macOS.";
            }
            route[@"originalEndpointId"] = app[@"endpointId"];
            route[@"originalEndpointName"] = app[@"endpoint"];
            route[@"doubleMonitoring"] = @([app[@"active"] boolValue] &&
                [app[@"endpointId"] isEqual:config[@"destEndpointId"]] && [route[@"state"] isEqual:@"running"]);
            break;
        }
        [routes addObject:route];
    }
    for (NSInteger slot = 1; slot <= 6; ++slot) {
        NSDictionary *scene = _scenes[@(slot)];
        [scenes addObject:@{@"slot": @(slot), @"name": scene[@"name"] ?: @"",
            @"populated": @(scene != nil), @"routeCount": @([scene[@"routes"] count])}];
    }
    NSNumber *rate = @0;
    for (NSDictionary *output in outputs) if ([output[@"isDefault"] boolValue]) rate = output[@"sampleRate"];
    NSDictionary *cableAddon = [_cables statusDictionaryWithOutputs:_outputs ?: @[] inputs:_inputs ?: @[]]
        ?: fallbackCableStatus(_outputs ?: @[], _inputs ?: @[]);
    return @{
        @"revision": @(_revision), @"panicMute": @(_safeMuted), @"restoreOnLaunch": @(_restore),
        @"canUndo": @(_undo.count > 0), @"undoLabel": _undo.lastObject[@"label"] ?: @"",
        @"activeSceneSlot": @(_activeSlot), @"sceneModified": @(_sceneModified), @"mmcssActive": @NO,
        @"globalHotkeyActive": @(_hotkeyActive), @"engineSampleRate": rate, @"saveError": _saveError,
        @"apps": _apps ?: @[], @"inputs": _inputs ?: @[], @"outputs": outputs,
        @"routes": routes, @"snapshots": scenes, @"cableAddon": cableAddon,
    };
}
@end
