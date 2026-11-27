#import <Foundation/Foundation.h>
#include <cstddef>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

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
    return self;
}

-(void)run {
    if (@available(macOS 12.3, *)) {
        [SCShareableContent 
            getShareableContentExcludingDesktopWindows:YES
            onScreenWindowsOnly:YES
            completionHandler:^(SCShareableContent * _Nullable content, NSError * _Nullable error) {
                if (error) {
                    NSLog(@"Failed to get shareable content: %@", error.localizedDescription);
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
                    NSLog(@"failed to add video output; %@", err.localizedDescription);
                    return;
                }

                added = [self.stream addStreamOutput:self type:SCStreamOutputTypeAudio sampleHandlerQueue:self.queue error:&err];
                if (!added) {
                    NSLog(@"failed to add audio output; %@", err.localizedDescription);
                    return;
                }

                [self.stream startCaptureWithCompletionHandler:^(NSError * _Nullable startError) {
                    if (startError) {
                        NSLog(@"capture start failed; %@", startError.localizedDescription);
                    } else {
                        NSLog(@"capture started");
                    }
                }];
            }
        ];
    }
}

- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer ofType:(SCStreamOutputType)type {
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

- (void)stop {
    NSError* err = nil;
    BOOL removed = [self.stream removeStreamOutput:self type:SCStreamOutputTypeScreen error:&err];
    if (!removed) {
        NSLog(@"failed to remove video output; %@", err.localizedDescription);
        return;
    }

    removed = [self.stream removeStreamOutput:self type:SCStreamOutputTypeAudio error:&err];
    if (!removed) {
        NSLog(@"failed to remove audio output; %@", err.localizedDescription);
        return;
    }

    [self.stream stopCaptureWithCompletionHandler:^(NSError * _Nullable error) {
    if (error) {
        NSLog(@"capture stop failed; %@", error.localizedDescription);
    } else {
        NSLog(@"capture stopped");
    }
    
    self.stream = nil;
}];
}

@end

Capture *capture = [[Capture alloc] init];

void run(App *writer) {
    Capture *capture = [[Capture alloc] initWithWriter:(writer)];
    [capture run];
}

void stop(App *writer) {
    Capture *capture = [[Capture alloc] initWithWriter:(writer)];
    [capture stop];
}