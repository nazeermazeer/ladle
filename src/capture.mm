#import <Foundation/Foundation.h>
#include <cstddef>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <spdlog/spdlog.h>

#include "capture.h"
#include "app.h"

@interface Capture () {
    App *writer;
};
@end

@implementation Capture;

- (instancetype)initWithWriter:(App *)app {
    self = [super init];
    if (self) {
        writer = app;
    }

    self.queue = dispatch_queue_create(
        "com.example.ladle.capture",
        DISPATCH_QUEUE_SERIAL
    );
    return self;
}

-(void)run {
    self.quit = false;
    if (@available(macOS 12.3, *)) {
        [SCShareableContent 
            getShareableContentExcludingDesktopWindows:YES
            onScreenWindowsOnly:YES
            completionHandler:^(SCShareableContent * _Nullable content, NSError * _Nullable error) {
                if (error) {
                    spdlog::error("failed to get shareable content; {}", [error.localizedDescription UTF8String]);
                    return;
                }

                SCDisplay *display = content.displays.firstObject;
                SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];

                SCStreamConfiguration *config = [[SCStreamConfiguration alloc] init];

                config.width = display.width * 2;
                config.height = display.height * 2;
                config.pixelFormat = kCVPixelFormatType_32BGRA;
                config.showsCursor = YES;
                config.queueDepth = 5;
                config.capturesAudio = YES;
                config.captureMicrophone = NO;
                config.sampleRate = 48000;
                config.channelCount = 2;

                NSError *err = nil;
                self.stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:self];

                BOOL added = [self.stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:self.queue error:&err];
                if (!added) {
                    spdlog::error("failed to add video output; {}", [err.localizedDescription UTF8String]);
                    return;
                }

                added = [self.stream addStreamOutput:self type:SCStreamOutputTypeAudio sampleHandlerQueue:self.queue error:&err];
                if (!added) {
                    spdlog::error("failed to add audio output; {}", [err.localizedDescription UTF8String]);
                    return;
                }

                [self.stream startCaptureWithCompletionHandler:^(NSError * _Nullable startError) {
                    if (startError) {
                        spdlog::error("capture start failed; {}", [startError.localizedDescription UTF8String]);
                    } else {
                        spdlog::info("capture started");
                    }
                }];
            }
        ];
    }
}

- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer ofType:(SCStreamOutputType)type {
    if (self.quit) {
        return;
    }
    
    if (type != SCStreamOutputTypeScreen) 
        return;
    
    if (!CMSampleBufferDataIsReady(sampleBuffer)) 
        return;

    CVImageBufferRef imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!imageBuffer) 
        return;

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
    if (CMTIME_IS_INVALID(self.timestart)) {
        self.timestart = pts;
    }

    CMTime relativepts = CMTimeSubtract(pts, self.timestart);
    int64_t ptsMicroseconds = CMTimeConvertScale(
        relativepts, 1'000'000, kCMTimeRoundingMethod_RoundHalfAwayFromZero
    ).value;

    CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);

    uint8_t *baseAddress = (uint8_t *)CVPixelBufferGetBaseAddress(imageBuffer);
    int bytesPerRow = (int)CVPixelBufferGetBytesPerRow(imageBuffer);
    int width = (int)CVPixelBufferGetWidth(imageBuffer);
    int height = (int)CVPixelBufferGetHeight(imageBuffer);


    self->writer->encode(baseAddress, bytesPerRow, width, height, ptsMicroseconds);

    CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);

}

- (void)stop:(dispatch_block_t)completion {
    self.quit = true;
    [self.stream stopCaptureWithCompletionHandler:^(NSError * _Nullable error) {
    if (error) {
        spdlog::error("capture stop failed; {}", [error.localizedDescription UTF8String]);
    } else {
        spdlog::info("capture stopped");
    }
    
    self.stream = nil;
    dispatch_async(self.queue, ^{
        self->writer->finish();

        if (completion) {
            completion();
        }
    });
}];
}

@end

static Capture *capture = nil;

void run(App *writer) {
    capture = [[Capture alloc] initWithWriter:(writer)];
    [capture run];
}

void stop(App *writer) {
    dispatch_semaphore_t done = dispatch_semaphore_create(0);

    [capture stop:^{
        dispatch_semaphore_signal(done);
    }];

    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
}