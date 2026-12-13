#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface PRAudioGraph : NSObject
@property(nonatomic, getter=isSafeMuted) BOOL safeMuted;
@property(nonatomic) BOOL asyncSetup;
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
- (NSDictionary *)outputProbeInfo:(NSString *)uid;
- (BOOL)takeOutput:(NSString *)uid left:(float *)left right:(float *)right;
#endif
@end

NS_ASSUME_NONNULL_END
