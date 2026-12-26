
#include <cstdint>
#include <memory>
#include <string>
#include <CoreMedia/CoreMedia.h>

#ifndef ladle
#define ladle

class App {
public:
    App(bool capture);
    ~App();

    void initialize_video(int width, int height);
    void initialize_audio(CMSampleBufferRef buffer, int samples, bool mic);
    void capture();
    void finish();
    void encode_video(uint8_t* address, int bytesPerRow, int width, int height, int64_t time);
    void encode_audio(CMSampleBufferRef buffer, AudioBufferList* abl);
    void encode_mic(CMSampleBufferRef buffer, AudioBufferList* abl);
    void mix_audio();

private:
    std::string ffmpeg_error_string(int errnum);

    struct impl;
    std::unique_ptr<impl> pimpl;
};

#endif