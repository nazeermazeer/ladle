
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

    AVPacket* in_packet;
    AVFormatContext* format_in_context;
    AVFormatContext* format_out_context;
    int in_video_stream_idx;
    AVStream* in_video_stream;
    AVStream* out_video_stream;
    const AVCodec* in_codec;
    const AVCodec* out_codec;
    AVCodecContext* in_codec_context;
    AVCodecContext* out_codec_context;
    AVPacket* out_packet;
    AVFrame* in_frame;
    AVFrame* out_frame;
    SwsContext* sws_context;
};

#endif