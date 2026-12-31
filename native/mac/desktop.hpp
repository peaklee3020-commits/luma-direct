#pragma once
#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#include "../shared/common.hpp"

@interface LDDesktop : NSObject
+ (BOOL)canCapture;
+ (BOOL)canControl;
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error;
- (void)start;
- (void)stop;
@end

@interface LDCanvas : NSView
@property (nonatomic) BOOL presentationPaused;
- (void)attach:(luma::Connection)link config:(LDConfig)cfg error:(luma::Error)error;
- (BOOL)displayReady;
- (void)releaseInput;
- (void)toggleRelative;
- (BOOL)relative;
- (void)toggleNativePixels;
- (BOOL)nativePixels;
- (void)detach;
@end
