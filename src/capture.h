#pragma once

#ifdef __OBJC__
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface Capture : NSObject <SCStreamDelegate, SCStreamOutput>
-(void)run; 
@property (nonatomic, strong) SCStream *stream;
@end

#else

typedef struct objc_object Capture;
#endif

void run();