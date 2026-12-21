#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface PRAudioGraph : NSObject
@property(nonatomic, getter=isSafeMuted) BOOL safeMuted;
@property(nonatomic) BOOL asyncSetup;
// While set, a rebuild closes every device and keeps routes waiting.
@property(nonatomic) BOOL suspended;
- (NSArray<NSDictionary *> *)endpointsForInput:(BOOL)input;
- (NSArray<NSDictionary *> *)applications;
- (void)rebuildWithRoutes:(NSArray<NSDictionary *> *)routes;
- (void)rebuildWithRoutes:(NSArray<NSDictionary *> *)routes inputs:(NSArray *)inputs outputs:(NSArray *)outputs;
- (BOOL)hasMeterSources;
- (BOOL)hasPendingDrains;
- (void)updateMixWithRoutes:(NSArray<NSDictionary *> *)routes;
- (NSDictionary *)statusForRoute:(NSString *)routeID;
- (NSDictionary *)meters;
- (void)clearClips;
#ifdef PATCH_RIBBON_VERIFY
+ (BOOL)verifyCallbackMix;
+ (NSDictionary *)verifyPlayback:(NSDictionary *)endpoint;
// Nil when sleep, wake and stall decisions are right, otherwise the failed step.
+ (nullable NSString *)verifySleepWake;
// The next output opens block as a hung Core Audio call would, until released.
+ (void)verifyHoldOpens:(int)count;
+ (void)verifyReleaseOpen;
+ (int)verifyOpenCount;
+ (int)verifyLiveNodes;
// Pretends the given number of awake seconds passed without a callback.
- (void)verifyAdvance:(double)seconds;
- (NSDictionary *)outputProbeInfo:(NSString *)uid;
- (BOOL)takeOutput:(NSString *)uid left:(float *)left right:(float *)right;
#endif
@end

NS_ASSUME_NONNULL_END
