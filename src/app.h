
#include <memory>
#include <string>
extern "C" {
#include <libavdevice/avdevice.h>
#include <libavcodec/avcodec.h>
#include <libavutil/rational.h>
#include <libswscale/swscale.h>
#include <libavutil/opt.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
}

#ifndef app
#define app

class App {
public:
    App();
    ~App();

    void capture();
    void finish();

private:
    std::string ffmpeg_error_string(int errnum);

    struct impl;
    std::unique_ptr<impl> pimpl;
};

#endif