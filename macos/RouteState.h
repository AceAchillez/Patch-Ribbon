#import <Foundation/Foundation.h>

@class PRAudioGraph;
@interface PRRouteState : NSObject
@property(nonatomic, readonly) PRAudioGraph *graph;
@property(nonatomic) BOOL hotkeyActive;
@property(nonatomic, readonly, getter=isSafeMuted) BOOL safeMuted;
- (instancetype)initWithStateURL:(NSURL *)url asynchronousGraph:(BOOL)asynchronous;
- (BOOL)handleCommand:(NSDictionary *)message;
- (void)refreshInventory;
- (BOOL)hasRoutes;
- (NSDictionary *)snapshot;
- (void)flush;
@end
