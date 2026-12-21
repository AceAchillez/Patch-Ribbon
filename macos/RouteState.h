#import <Foundation/Foundation.h>

@class PRAudioGraph;
@protocol PRCableManaging;
@interface PRRouteState : NSObject
@property(nonatomic, readonly) PRAudioGraph *graph;
@property(nonatomic, strong) id<PRCableManaging> cables;
@property(nonatomic) BOOL hotkeyActive;
@property(nonatomic, readonly, getter=isSafeMuted) BOOL safeMuted;
- (instancetype)initWithStateURL:(NSURL *)url asynchronousGraph:(BOOL)asynchronous;
- (BOOL)handleCommand:(NSDictionary *)message;
- (void)refreshInventory;
- (void)noteCableStatusChanged;
- (BOOL)hasRoutes;
- (NSDictionary *)snapshot;
- (void)flush;
@end
