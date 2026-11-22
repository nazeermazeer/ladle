#pragma once

#ifdef __OBJC__
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface Capture : NSObject
-(void)run; 
@end

#else

typedef struct objc_object Capture;
#endif

void run();