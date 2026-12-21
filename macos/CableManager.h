#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef void (^PRCableStatusHandler)(void);

@protocol PRCableManaging <NSObject>
@property(nonatomic, getter=isReadOnly) BOOL readOnly;
@property(nonatomic, readonly, getter=isBusy) BOOL busy;
// Set from just before coreaudiod restarts until its devices are back.
@property(nonatomic, readonly, getter=isRestartingAudio) BOOL restartingAudio;
@property(nonatomic, copy, nullable) PRCableStatusHandler onStatusChange;
- (NSDictionary *)statusDictionaryWithOutputs:(NSArray<NSDictionary *> *)outputs
                                       inputs:(NSArray<NSDictionary *> *)inputs;
- (void)refreshStatus;
- (BOOL)installWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable;
- (BOOL)configureWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable;
- (BOOL)uninstall;
@end

@interface PRCableManager : NSObject <PRCableManaging>
@property(nonatomic, getter=isReadOnly) BOOL readOnly;
@property(nonatomic, readonly, getter=isBusy) BOOL busy;
// Set from just before coreaudiod restarts until its devices are back.
@property(nonatomic, readonly, getter=isRestartingAudio) BOOL restartingAudio;
@property(nonatomic, copy, nullable) PRCableStatusHandler onStatusChange;
- (instancetype)init;
- (instancetype)initWithReadOnly:(BOOL)readOnly NS_DESIGNATED_INITIALIZER;
- (NSDictionary *)statusDictionaryWithOutputs:(NSArray<NSDictionary *> *)outputs
                                       inputs:(NSArray<NSDictionary *> *)inputs;
- (void)refreshStatus;
- (BOOL)installWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable;
- (BOOL)configureWithCableCount:(nullable id)cableCount channelsPerCable:(nullable id)channelsPerCable;
- (BOOL)uninstall;
@end

NS_ASSUME_NONNULL_END
