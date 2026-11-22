#import <Foundation/Foundation.h>
#include <cstddef>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include "capture.h"

@implementation Capture;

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

                [self.stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:self.queue error:&err];
                [self.stream addStreamOutput:self type:SCStreamOutputTypeAudio sampleHandlerQueue:self.queue error:&err];
            }
        ];
    }
}

@end

void run() {
    Capture *capture = [[Capture alloc] init];
    [capture run];
}