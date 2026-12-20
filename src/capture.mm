#import <Foundation/Foundation.h>
#include <cstddef>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <spdlog/spdlog.h>
#import <AVFoundation/AVFoundation.h>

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

    self.video_queue = dispatch_queue_create(
        "com.example.ladle.capture.video",
        DISPATCH_QUEUE_SERIAL
    );

    self.audio_queue = dispatch_queue_create(
        "com.example.ladle.capture.audio",
        DISPATCH_QUEUE_SERIAL
    );

    self.mic_queue = dispatch_queue_create(
        "com.example.ladle.capture.mic",
        DISPATCH_QUEUE_SERIAL
    );

    return self;
}

-(void)run {
    spdlog::info("screen capture setup requested");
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

                if (!content || content.displays.count == 0) {
                    spdlog::error("no shareable displays available for capture");
                }

                SCDisplay *display = content.displays.firstObject;
                spdlog::info("display selected for capture: width={} height={}", display.width, display.height);
                SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];

                SCStreamConfiguration *config = [[SCStreamConfiguration alloc] init];

                config.width = display.width * 2;
                config.height = display.height * 2;
                config.pixelFormat = kCVPixelFormatType_32BGRA;
                config.showsCursor = YES;
                config.queueDepth = 5;
                config.capturesAudio = YES;
                config.sampleRate = 48000;
                config.channelCount = 2;

                AVAuthorizationStatus mic_perms = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
                if (mic_perms == AVAuthorizationStatusNotDetermined) {
                    spdlog::info("requesting microphone permissions...");
                    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
                        spdlog::info("microphone permissions granted");
                    }];
                }
                if (mic_perms != AVAuthorizationStatusAuthorized) {
                    spdlog::error("microphone permissions not authorized");
                    config.captureMicrophone = NO;
                } else if (@available(macos 15.0, *)) {
                    config.captureMicrophone = YES;
                    AVCaptureDevice *mic = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeAudio];;
                    config.microphoneCaptureDeviceID = mic.uniqueID;
                } else {
                    spdlog::error("microphone capture requires macOS 15.0 or later");
                    config.captureMicrophone = NO;
                }

                NSError *err = nil;
                self.stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:self];
                if (!self.stream) {
                    spdlog::error("failed to create screen capture stream");
                }

                BOOL added = [self.stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:self.video_queue error:&err];
                if (!added) {
                    spdlog::error("failed to add video output; {}", [err.localizedDescription UTF8String]);
                    return;
                }

                added = [self.stream addStreamOutput:self type:SCStreamOutputTypeAudio sampleHandlerQueue:self.audio_queue error:&err];
                if (!added) {
                    spdlog::error("failed to add audio output; {}", [err.localizedDescription UTF8String]);
                    return;
                }

                if (config.captureMicrophone) {
                    added = [self.stream addStreamOutput:self type:SCStreamOutputTypeMicrophone sampleHandlerQueue:self.mic_queue error:&err];
                    if (!added) {
                        spdlog::error("failed to add mic output; {}", [err.localizedDescription UTF8String]);
                        return;
                    }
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
    } else {
        spdlog::error("screen capture requires macOS 12.3 or newer");
    }
}

- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer ofType:(SCStreamOutputType)type {
    if (!CMSampleBufferDataIsReady(sampleBuffer)) 
        return;
    

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
    if (CMTIME_IS_INVALID(pts)) {
        spdlog::warn("screen sample buffer contained an invalid presentation timestamp");
    }
    if (CMTIME_IS_INVALID(self.timestart)) {
        self.timestart = pts;
    }

    CMTime relativepts = CMTimeSubtract(pts, self.timestart);
    int64_t ptsMicroseconds = CMTimeConvertScale(
        relativepts, 1'000'000, kCMTimeRoundingMethod_RoundHalfAwayFromZero
    ).value;
    
    if (type == SCStreamOutputTypeScreen) {
        CVImageBufferRef imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
        if (!imageBuffer) {
            // no image buffer exists (prob due to idle) - stop this frame to prevent errors
            return;
        }

        CVReturn lockStatus = CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
        if (lockStatus != kCVReturnSuccess) {
            spdlog::error("failed to lock captured pixel buffer: status={}", lockStatus);
        }

        uint8_t *baseAddress = (uint8_t *)CVPixelBufferGetBaseAddress(imageBuffer);
        int bytesPerRow = (int)CVPixelBufferGetBytesPerRow(imageBuffer);
        int width = (int)CVPixelBufferGetWidth(imageBuffer);
        int height = (int)CVPixelBufferGetHeight(imageBuffer);

        if (!baseAddress || bytesPerRow <= 0 || width <= 0 || height <= 0) {
            spdlog::error(
                "invalid captured pixel buffer: address={} stride={} width={} height={}",
                static_cast<void *>(baseAddress), bytesPerRow, width, height
            );
        }


        self->writer->encode_video(baseAddress, bytesPerRow, width, height, ptsMicroseconds);

        CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
    } else if (type == SCStreamOutputTypeAudio || type == SCStreamOutputTypeMicrophone) {
        CMBlockBufferRef audioBuffer = CMSampleBufferGetDataBuffer(sampleBuffer);
        size_t len = 0;
        char *datapointer = nullptr;

        CMBlockBufferRef blockBuffer = nullptr;
        AudioBufferList abl;
        size_t buffer_size = 0;
        OSStatus status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, &buffer_size, &abl, sizeof(abl), nullptr, nullptr,
            kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &blockBuffer
        );

        std::vector<uint8_t> audio(buffer_size);
        auto* audioBufferList = reinterpret_cast<AudioBufferList*>(audio.data());
        status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, nullptr, audioBufferList,
            buffer_size, kCFAllocatorDefault, kCFAllocatorDefault,
            kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &blockBuffer
        );

        if (status != noErr) {
            spdlog::error("audio encoding stopped due to error; os error code {}", status);
            return;
        }


        CMItemCount numSamples = CMSampleBufferGetNumSamples(sampleBuffer);
        if (type == SCStreamOutputTypeMicrophone) {
            self->writer->encode_mic(sampleBuffer, audioBufferList);
        } else {
            self->writer->encode_audio(sampleBuffer, audioBufferList);
        }

        CFRelease(blockBuffer);
    }
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    if (error) {
        spdlog::error("capture stream stopped unexpectedly; {}", [error.localizedDescription UTF8String]);
    } else {
        spdlog::info("capture stream stopped");
    }
}

- (void)stop:(dispatch_block_t)completion {
    spdlog::info("screen capture stop requested");
    self.quit = true;
    [self.stream stopCaptureWithCompletionHandler:^(NSError * _Nullable error) {
        if (error) {
            spdlog::error("capture stop failed; {}", [error.localizedDescription UTF8String]);
        } else {
            spdlog::info("capture stopped");
        }
    
        dispatch_group_t drained = dispatch_group_create();

        dispatch_group_enter(drained);
        dispatch_async(self.video_queue, ^{
            dispatch_group_leave(drained);
        });

        dispatch_group_enter(drained);
        dispatch_async(self.audio_queue, ^{
            dispatch_group_leave(drained);
        });

        dispatch_group_enter(drained);
        dispatch_async(self.mic_queue, ^{
            dispatch_group_leave(drained);
        });

        dispatch_group_notify(
            drained,
            dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
            ^{
                self->writer->finish();

                if (completion) {
                    completion();
                }
            }
        );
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