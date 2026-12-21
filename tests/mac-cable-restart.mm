// Runs the cable manager's restart hand-off without root. Only the announcement and
// pause from the script run. The file changes and the coreaudiod restart never do.
#import "../macos/CableManager.h"

#include <cstdio>
#include <cstdlib>

@interface PRCableManager (Script)
- (NSString *)runPrivilegedShellScript:(NSString *)shellScript wasCanceled:(BOOL *)outWasCanceled;
@end

@interface PRDryCableManager : PRCableManager
@property(atomic) BOOL cancel;
@property(atomic) double scriptEndedAt;
@property(atomic, copy) NSString *script;
@end

static double announcedAt, finishedAt;
static double now() { return NSProcessInfo.processInfo.systemUptime; }

static void require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
}

@implementation PRDryCableManager
- (NSString *)runPrivilegedShellScript:(NSString *)shellScript wasCanceled:(BOOL *)outWasCanceled {
    self.script = shellScript;
    if (outWasCanceled) *outWasCanceled = self.cancel;
    if (self.cancel) return nil;
    NSString *announce = nil;
    for (NSString *line in [shellScript componentsSeparatedByString:@"\n"])
        if ([line hasPrefix:@"(/usr/bin/notifyutil -p "]) announce = line;
    require(announce && ![announce containsString:@"launchctl"] && ![announce containsString:@"killall"], "find the announcement");
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
    task.arguments = @[@"-c", announce];
    require([task launchAndReturnError:nil], "run the announcement");
    [task waitUntilExit];
    self.scriptEndedAt = now();
    return nil;
}
@end

int main() {
    @autoreleasepool {
        PRDryCableManager *manager = [[PRDryCableManager alloc] initWithReadOnly:NO];
        __weak PRDryCableManager *weak = manager;
        manager.onStatusChange = ^{
            if (weak.restartingAudio) announcedAt = now();
            else if (!weak.busy && !finishedAt) finishedAt = now();
        };
        const auto run = [&](BOOL (^start)(void)) {
            announcedAt = finishedAt = 0;
            require(start(), "start the operation");
            for (double end = now() + 20; !finishedAt && now() < end;)
                [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
            require(finishedAt && !manager.busy && !manager.restartingAudio, "finish and clear the restart state");
        };
        manager.cancel = YES;
        run(^BOOL { return [manager configureWithCableCount:nil channelsPerCable:nil]; });
        if (!manager.script) {
            puts("SKIP: the cable restart hand-off test needs the installed cable driver");
            return 0;
        }
        require(!announcedAt, "a cancelled password prompt leaves audio alone");
        run(^BOOL { return [manager uninstall]; });
        require(!announcedAt && [manager.script hasPrefix:@"set -eu\nrm -rf "], "a cancelled removal leaves audio alone");
        for (NSString *command in @[@"notifyutil", @"launchctl kickstart -kp system/com.apple.audio.coreaudiod"])
            require([manager.script componentsSeparatedByString:command].count == 2, "every change announces one restart");
        const auto announced = [manager.script rangeOfString:@"notifyutil"].location;
        require(announced > [manager.script rangeOfString:@"rm -f"].location &&
            announced < [manager.script rangeOfString:@"launchctl"].location,
            "announce after the file changes and before the restart");
        manager.cancel = NO;
        run(^BOOL { return [manager configureWithCableCount:nil channelsPerCable:nil]; });
        require(announcedAt && manager.scriptEndedAt - announcedAt > 0.7, "the app gets time to close its devices");
        require(finishedAt >= manager.scriptEndedAt, "routes stay closed until the restart is over");
        printf("PASS: cable changes announce the restart %.0f ms ahead, cancelled ones never do\n",
               1000 * (manager.scriptEndedAt - announcedAt));
    }
    return 0;
}
