#pragma once

#include <memory>

#ifdef __OBJC__
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface Capture : NSObject <SCStreamDelegate, SCStreamOutput>
-(void)run; 
-(void)stop:(dispatch_block_t)completion;
@property (nonatomic, strong) SCStream *stream;
@property (nonatomic, strong) dispatch_queue_t video_queue;
@property (nonatomic, strong) dispatch_queue_t audio_queue;
@property (nonatomic, strong) dispatch_queue_t mic_queue;
@property (nonatomic, assign) CMTime timestart;
@property (nonatomic, assign) BOOL quit;
@end

#else

typedef struct objc_object Capture;
#endif

class App;
void run(App *writer);
void stop(App *writer);