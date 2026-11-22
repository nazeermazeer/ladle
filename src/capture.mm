#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

@interface Capture : NSObject
@end

@implementation Capture

-(void)run {
    if (@available(macOS 12.3, *)) {
        [SCShareableContent 
            getShareableContentExcludingDesktopWindows:YES
            onScreenWindowsOnly:YES
            completionHandler:^(SCShareableContent * _Nullable shareableContent, NSError * _Nullable error) {
                if (error) {
                    NSLog(@"Failed to get shareable content: %@", error.localizedDescription);
                    return;
                }
                
                for (SCWindow *window in shareableContent.windows) {
                    NSLog(@"Window ID: %u | Title: %@ | App: %@ | Frame: %@",
                        window.windowID,
                        window.title,
                        window.owningApplication.applicationName,
                        NSStringFromRect(window.frame));
                }
            }
        ];
    }
};

@end