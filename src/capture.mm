#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include "capture.h"

void run() {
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
            }
        ];
    }
}