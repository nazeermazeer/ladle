#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
#include <Carbon/Carbon.h>

extern "C" {
#include <libavdevice/avdevice.h>
#include <libavcodec/avcodec.h>
#include <libavutil/rational.h>
#include <libswscale/swscale.h>
#include <libavutil/opt.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
}

#include "capture.h"
#include "app.h"

struct App::impl {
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

std::string App::ffmpeg_error_string(int errnum) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(errnum, errbuf, sizeof(errbuf));
    return std::string(errbuf);
}


App::App(bool capture) {
    avdevice_register_all();
    bool quit = false;
    int ret;

    pimpl = std::make_unique<impl>();

    const AVInputFormat* in_format = av_find_input_format("avfoundation");
    if (!in_format) {
        throw std::runtime_error("avfoundation unavaliable");
    }

    AVDictionary* options = nullptr;

    ret = av_dict_set(&options, "framerate", "60", 0);
    if (ret < 0) {
        av_dict_free(&options);
        throw std::runtime_error("framerate configuration failed; " + ffmpeg_error_string(ret));
    }

    ret = av_dict_set(&options, "pixel_format", "uyvy422", 0);
    if (ret < 0) {
        av_dict_free(&options);
        throw std::runtime_error("pixel format configuration failed; " + ffmpeg_error_string(ret));
    }

    ret = av_dict_set(&options, "capture_cursor", "1", 0); 
    if (ret < 0) {
        av_dict_free(&options);
        throw std::runtime_error("mouse cursor capture configuration failed; " + ffmpeg_error_string(ret));
    }

    
    // get your own url by running "ffmpeg -f avfoundation -list_devices true -i """
    pimpl->format_in_context = nullptr;
    ret = avformat_open_input(&pimpl->format_in_context, "4", in_format, &options);
    if (ret < 0) {
        av_dict_free(&options);
        avformat_free_context(pimpl->format_in_context);
        throw std::runtime_error("opening in device failed; " + ffmpeg_error_string(ret));
    }
    av_dict_free(&options);

    ret = avformat_find_stream_info(pimpl->format_in_context, &options);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        throw std::runtime_error("could not read stream info");
    }
    av_dump_format(pimpl->format_in_context, 0, "4", 0);

    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd))) {
        std::cout << "writing video to directory; " << cwd << "\n";
    }

    pimpl->format_out_context = nullptr;    
    ret = avformat_alloc_output_context2(&pimpl->format_out_context, NULL, NULL, "out.mp4");
    if (ret < 0) {
        av_dict_free(&options);
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("opening out device failed; " + ffmpeg_error_string(ret));
    }

    pimpl->in_video_stream_idx = av_find_best_stream(pimpl->format_in_context, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (pimpl->in_video_stream_idx < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("screen capture video stream could not be found; " + ffmpeg_error_string(pimpl->in_video_stream_idx));
    }

    pimpl->in_video_stream = pimpl->format_in_context->streams[pimpl->in_video_stream_idx];
    if (!pimpl->in_video_stream) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("in screen capture video stream could not be opened");
    }

    pimpl->out_video_stream = avformat_new_stream(pimpl->format_out_context, nullptr);
    if (!pimpl->out_video_stream) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("out screen capture stream could not be opened");
    }


    pimpl->in_codec = avcodec_find_decoder(pimpl->in_video_stream->codecpar->codec_id);
    if (!pimpl->in_codec) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("could not find in decoder");
    }

    pimpl->out_codec = avcodec_find_encoder_by_name("libx264");
    if (!pimpl->out_codec) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("could not find out decoder");
    }

    pimpl->in_codec_context = avcodec_alloc_context3(pimpl->in_codec);
    if (!pimpl->in_codec_context) {
        avformat_free_context(pimpl->format_in_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("in codec retrieval failed");
    }

    pimpl->out_codec_context = avcodec_alloc_context3(pimpl->out_codec);
    if (!pimpl->out_codec_context) {
        avformat_free_context(pimpl->format_in_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("out codec retrival failed");
    }

    pimpl->in_codec_context->width = 1920;
    pimpl->in_codec_context->height = 1080;
    pimpl->in_codec_context->bit_rate = 4000000;
    pimpl->in_codec_context->time_base = AVRational{1, 60};
    pimpl->in_codec_context->framerate = AVRational{60, 1};
    pimpl->in_codec_context->pix_fmt = AV_PIX_FMT_YUV420P;  
    pimpl->in_codec_context->gop_size = 12;
    pimpl->in_codec_context->max_b_frames = 2;
    pimpl->in_codec_context->pkt_timebase = pimpl->in_video_stream->time_base;

    pimpl->out_codec_context->width = pimpl->in_video_stream->codecpar->width;
    pimpl->out_codec_context->height = pimpl->in_video_stream->codecpar->height;
    pimpl->out_codec_context->pix_fmt = AV_PIX_FMT_YUV420P;
    pimpl->out_codec_context->time_base = AVRational{1, 60};
    pimpl->out_codec_context->framerate = AVRational{60, 1};
    pimpl->out_codec_context->bit_rate = 4'000'000;
    pimpl->out_codec_context->gop_size = 12;

    ret = av_opt_set(pimpl->out_codec_context->priv_data, "preset", "medium", 0);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("medium preset configuration failed" + ffmpeg_error_string(ret));
    }

    ret = av_opt_set(pimpl->out_codec_context->priv_data, "crf", "18", 0);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("crf configuration failed; " + ffmpeg_error_string(ret));
    }

    // produce global headers if required
    if (pimpl->format_out_context->oformat->flags & AVFMT_GLOBALHEADER) {
        pimpl->out_codec_context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    ret = avcodec_parameters_to_context(pimpl->in_codec_context, pimpl->in_video_stream->codecpar);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("in parameters failed; " + ffmpeg_error_string(ret));
    }

    ret = avcodec_open2(pimpl->in_codec_context, pimpl->in_codec, &options);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("in context opening failed; " + ffmpeg_error_string(ret));
    }

    ret = avcodec_open2(pimpl->out_codec_context, pimpl->out_codec, &options);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("out context opening failed; " + ffmpeg_error_string(ret));
    }

    ret = avcodec_parameters_from_context(pimpl->out_video_stream->codecpar, pimpl->out_codec_context);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("could not set out codec parameters" + ffmpeg_error_string(ret));
    }

    ret = avio_open(&pimpl->format_out_context->pb, "output.mp4", AVIO_FLAG_WRITE);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("out file open failed; " + ffmpeg_error_string(ret));
    }

    pimpl->out_video_stream->time_base = pimpl->out_codec_context->time_base;
    ret = avformat_write_header(pimpl->format_out_context, &options);
    if (ret < 0) {
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        avcodec_free_context(&pimpl->in_codec_context);
        avcodec_free_context(&pimpl->out_codec_context);
        throw std::runtime_error("header write failed; " + ffmpeg_error_string(ret));
    }

    std::cout << "header write succeeded\n";


    pimpl->in_packet = av_packet_alloc();
    if (!pimpl->in_packet) {
        av_packet_free(&pimpl->in_packet);
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("in packet allocation failed");
    }

    pimpl->out_packet = av_packet_alloc();
    if (!pimpl->out_codec_context) {
        av_packet_free(&pimpl->in_packet);
        av_packet_free(&pimpl->out_packet);
        avformat_free_context(pimpl->format_in_context);
        avformat_free_context(pimpl->format_out_context);
        throw std::runtime_error("out packet allocation failed");
    }

    pimpl->in_frame = av_frame_alloc();
    pimpl->out_frame = av_frame_alloc();
    pimpl->out_frame->format = pimpl->out_codec_context->pix_fmt;
    pimpl->out_frame->width = pimpl->out_codec_context->width;
    pimpl->out_frame->height = pimpl->out_codec_context->height;
    av_frame_get_buffer(pimpl->out_frame, 32);

    std::cout << "Press C to clip, or Q to quit...\n";
}

void App::capture() {
    int ret;
    ret = av_read_frame(pimpl->format_in_context, pimpl->in_packet);
    if (ret == AVERROR(EAGAIN)) {
        usleep(1000);
        return;
    }
    if (ret == AVERROR_EOF) {
        std::cout << "reached end of file\n";
        return;
    }
    if (ret < 0) {
        std::cerr << "frame reading failed; " << ffmpeg_error_string(ret) << "\n";
        return;
    }

    // make sure we are copying the correct video stream and not something like captions
    if (pimpl->in_packet->stream_index == pimpl->in_video_stream_idx) {
        ret = avcodec_send_packet(pimpl->in_codec_context, pimpl->in_packet);
        av_packet_unref(pimpl->in_packet);
        if (ret < 0) {
            std::cerr << "frame sending failed; " << ffmpeg_error_string(ret) << "\n";
            return;
        }

        while (true) {
            ret = avcodec_receive_frame(pimpl->in_codec_context, pimpl->in_frame);
            if (ret == AVERROR(EAGAIN)) {
                break;
            }
            if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "frame recieve failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            ret = sws_scale(
                pimpl->sws_context, pimpl->in_frame->data, pimpl->in_frame->linesize, 0, 
                pimpl->in_frame->height, pimpl->out_frame->data, pimpl->out_frame->linesize
            );
            if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "frame conversion failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            static int64_t first_pts = AV_NOPTS_VALUE;
            if (pimpl->in_frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                if (first_pts == AV_NOPTS_VALUE) {
                    first_pts = pimpl->in_frame->best_effort_timestamp;
                }
                pimpl->out_frame->pts = av_rescale_q(pimpl->in_frame->best_effort_timestamp - first_pts, pimpl->in_video_stream->time_base, pimpl->out_codec_context->time_base);
            }

            ret = avcodec_send_frame(pimpl->out_codec_context, pimpl->out_frame);
            if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "frame send failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            ret = avcodec_receive_packet(pimpl->out_codec_context, pimpl->out_packet);
            if (ret == AVERROR(EAGAIN)) {
                av_packet_unref(pimpl->in_packet);
                break;
            } else if (ret == AVERROR_EOF) {
                break;
            } else if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "packet recieve failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            pimpl->out_packet->stream_index=pimpl->out_video_stream->index;
            av_packet_rescale_ts(pimpl->out_packet, pimpl->out_codec_context->time_base, pimpl->out_video_stream->time_base);

            ret = av_interleaved_write_frame(pimpl->format_out_context, pimpl->out_packet);
            if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "write frame failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            av_packet_unref(pimpl->in_packet);
        }
    }

    av_packet_unref(pimpl->in_packet);
    return;
}

void App::finish() {
    std::cout << "Quitting...\n";

    int ret = avcodec_send_frame(pimpl->out_codec_context, nullptr);
    if (ret == AVERROR_EOF) {
        av_frame_free(&pimpl->in_frame);
        av_packet_unref(pimpl->in_packet);
        return;
    } else if (ret < 0) {
        av_frame_free(&pimpl->in_frame);
        av_packet_unref(pimpl->in_packet);
        std::cerr << "frame flush failed; " << ffmpeg_error_string(ret) << "\n";
        return;
    }

    while (true) {
        ret = avcodec_receive_packet(pimpl->out_codec_context, pimpl->out_packet);
        if (ret == AVERROR_EOF) {
            ret = avcodec_receive_packet(pimpl->out_codec_context, pimpl->out_packet);
            if (ret == AVERROR(EAGAIN)) {
                av_packet_unref(pimpl->in_packet);
                break;
            } else if (ret == AVERROR_EOF) {
                break;
            } else if (ret < 0) {
                av_frame_free(&pimpl->in_frame);
                av_packet_unref(pimpl->in_packet);
                std::cerr << "packet recieve failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }
        }

        ret = av_interleaved_write_frame(pimpl->format_out_context, pimpl->out_packet);
        if (ret < 0) {
            av_frame_free(&pimpl->in_frame);
            av_packet_unref(pimpl->in_packet);
            std::cerr << "write frame failed; " << ffmpeg_error_string(ret) << "\n";
            break;
        }

        av_packet_unref(pimpl->in_packet);

    }

    ret = av_interleaved_write_frame(pimpl->format_out_context, nullptr);
    if (ret < 0) {
        std::cerr << "flush write frame failed; " << ffmpeg_error_string(ret) << "\n";
    }

    ret = av_write_trailer(pimpl->format_out_context);
    if (ret < 0) {
        std::cerr << "trailer write failed; " << ffmpeg_error_string(ret) << "\n";
    }

}

void App::encode(uint8_t* address, int bytesPerRow, int width, int height, int64_t time) {
    if (!pimpl->sws_context) {
        pimpl->sws_context = sws_getContext(
            width, height, AV_PIX_FMT_BGRA,
            pimpl->out_codec_context->width, pimpl->out_codec_context->height, AV_PIX_FMT_YUV420P,
            SWS_BILINEAR, nullptr, nullptr, nullptr
        );
    }

    av_frame_make_writable(pimpl->out_frame);

    const uint8_t* slice[1] = { address };
    int srcStride[1] = { bytesPerRow };
    sws_scale(
        pimpl->sws_context, slice, srcStride, 0, height, pimpl->out_frame->data, pimpl->out_frame->linesize
    );

    int ret;
    // while (true) {
        AVRational timebase = { 1, 1'000'000 };
        pimpl->out_frame->pts = av_rescale_q(time, timebase, pimpl->out_codec_context->time_base);

        ret = avcodec_send_frame(pimpl->out_codec_context, pimpl->out_frame);
        if (ret < 0) {
            av_frame_free(&pimpl->out_frame);
            av_packet_unref(pimpl->out_packet);
            std::cerr << "frame send failed; " << ffmpeg_error_string(ret) << "\n";
            return;
        }

        while (true) {
            ret = avcodec_receive_packet(pimpl->out_codec_context, pimpl->out_packet);
            if (ret == AVERROR(EAGAIN)) {
                av_packet_unref(pimpl->out_packet);
                break;
            } else if (ret == AVERROR_EOF) {
                break;
            } else if (ret < 0) {
                av_frame_free(&pimpl->out_frame);
                av_packet_unref(pimpl->out_packet);
                std::cerr << "packet recieve failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            av_packet_rescale_ts(pimpl->out_packet, pimpl->out_codec_context->time_base, pimpl->out_video_stream->time_base);
            pimpl->out_packet->stream_index = pimpl->out_video_stream->index;

            ret = av_interleaved_write_frame(pimpl->format_out_context, pimpl->out_packet);
            if (ret < 0) {
                av_frame_free(&pimpl->out_frame);
                av_packet_unref(pimpl->out_packet);
                std::cerr << "write frame failed; " << ffmpeg_error_string(ret) << "\n";
                break;
            }

            av_packet_unref(pimpl->out_packet);
        }
    // }


    std::cout << "encode something";
}

App::~App() {
    avformat_close_input(&pimpl->format_in_context);
    avformat_free_context(pimpl->format_in_context);
    avformat_free_context(pimpl->format_out_context);
    avcodec_free_context(&pimpl->in_codec_context);
    avcodec_free_context(&pimpl->out_codec_context);
    av_packet_free(&pimpl->in_packet);
    av_packet_free(&pimpl->out_packet);
    av_frame_free(&pimpl->in_frame);
}


int main() {
    App main(true);
    run(&main);

    while (true) {
        // macOS Virtual Key Code 12 = Q
        if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, 12)) {
            stop(&main);
            // main.finish();
            break;
        } else {
            // main.capture();
        }
    }
    return 0;
}