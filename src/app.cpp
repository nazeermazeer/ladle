#include "spdlog/common.h"
#include "spdlog/logger.h"
#include "spdlog/sinks/basic_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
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
#include <libswresample/swresample.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/pixfmt.h>
#include <libavutil/samplefmt.h>
#include <CoreMedia/CoreMedia.h>
#include <libavutil/channel_layout.h>
}

#include "spdlog/spdlog.h"

#include "capture.h"
#include "app.h"

struct App::impl {
    AVFormatContext* format_video_context;
    AVStream* video_stream;
    const AVCodec* video_codec;
    AVCodecContext* video_codec_context;
    AVPacket* video_packet;
    AVFrame* video_frame;
    SwsContext* sws_context;

    AVStream* audio_stream;
    const AVCodec* audio_codec;
    AVCodecContext* audio_codec_context;
    AVPacket* audio_packet;
    int64_t audio_pts = 0;
    AVAudioFifo* audio_fifo = nullptr;
    SwrContext* audio_swr_context;

    AVStream* mic_stream;
    const AVCodec* mic_codec;
    AVCodecContext* mic_codec_context;
    AVPacket* mic_packet;
    int64_t mic_pts = 0;
    AVAudioFifo* mic_fifo = nullptr;
    SwrContext* mic_swr_context;

    std::mutex mux_mutex;

    bool video_initialized = false;
    bool audio_initialized = false;
    bool mic_initialized = false;
};

std::string App::ffmpeg_error_string(int errnum) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(errnum, errbuf, sizeof(errbuf));
    return std::string(errbuf);
}

void ffmpeg_callback(void* ptr, int level, const char* fmt, va_list vargs) {
    if (level > av_log_get_level()) {
        return;
    }

    char line[1024];
    static int print_prefix = 1;
    av_log_format_line(ptr, level, fmt, vargs, line, sizeof(line), &print_prefix);
    
    std::string msg(line);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) {
        msg.pop_back();
    }

    if (level <= AV_LOG_PANIC || level <= AV_LOG_FATAL) {
        spdlog::critical("(ffmpeg) {}", msg);
    } else if (level <= AV_LOG_ERROR) {
        spdlog::error("(ffmpeg) {}", msg);
    } else if (level <= AV_LOG_WARNING) {
        spdlog::warn("(ffmpeg) {}", msg);
    } else if (level <= AV_LOG_INFO) {
        spdlog::info("(ffmpeg) {}", msg);
    } else if (level <= AV_LOG_VERBOSE || level <= AV_LOG_DEBUG) {
        spdlog::debug("(ffmpeg) {}", msg);
    } else {
        spdlog::trace("(ffmpeg) {}", msg);
    }
}

App::App(bool capture) {
    spdlog::info("writing to output.mp4");
    avdevice_register_all();
    bool quit = false;
    int ret;

    pimpl = std::make_unique<impl>();

    pimpl->format_video_context = nullptr;    
    ret = avformat_alloc_output_context2(&pimpl->format_video_context, NULL, NULL, "output.mp4");
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        spdlog::critical("opening out device failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("opening out device failed; " + ffmpeg_error_string(ret));
    }

    pimpl->video_stream = avformat_new_stream(pimpl->format_video_context, nullptr);
    if (!pimpl->video_stream) {
        avformat_free_context(pimpl->format_video_context);
        spdlog::critical("out screen capture stream could not be opened");
        throw std::runtime_error("out screen capture stream could not be opened");
    }

    pimpl->video_codec = avcodec_find_encoder_by_name("h264_videotoolbox");
    if (!pimpl->video_codec) {
        avformat_free_context(pimpl->format_video_context);
        spdlog::critical("could not find out decoder");
        throw std::runtime_error("could not find out decoder");
    }

    pimpl->video_codec_context = avcodec_alloc_context3(pimpl->video_codec);
    if (!pimpl->video_codec_context) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("out codec retrival failed");
        throw std::runtime_error("out codec retrival failed");
    }

    pimpl->audio_codec_context = avcodec_alloc_context3(pimpl->audio_codec);
    if (!pimpl->audio_codec_context) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        avcodec_free_context(&pimpl->audio_codec_context);
        spdlog::critical("out codec retrival failed");
        throw std::runtime_error("out codec retrival failed");
    }

    pimpl->video_codec_context->pix_fmt = AV_PIX_FMT_YUV420P;
    pimpl->video_codec_context->time_base = AVRational{1, 60};
    pimpl->video_codec_context->framerate = AVRational{60, 1};
    pimpl->video_codec_context->gop_size = 12;
    pimpl->video_codec_context->color_range = AVCOL_RANGE_MPEG;
    pimpl->video_codec_context->colorspace  = AVCOL_SPC_BT709;

    pimpl->audio_codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    pimpl->audio_stream = avformat_new_stream(pimpl->format_video_context, pimpl->audio_codec);
    pimpl->audio_codec_context->sample_rate = 48000;
    pimpl->audio_codec_context->sample_fmt = AV_SAMPLE_FMT_FLTP;
    pimpl->audio_codec_context->bit_rate = 128000;
    pimpl->audio_codec_context->time_base = AVRational{1, 48000};
    pimpl->audio_stream->time_base = pimpl->audio_codec_context->time_base;

    pimpl->mic_codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    pimpl->mic_stream = avformat_new_stream(pimpl->format_video_context, pimpl->mic_codec);

    // produce global headers if required
    if (pimpl->format_video_context->oformat->flags & AVFMT_GLOBALHEADER) {
        pimpl->audio_codec_context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }


    pimpl->mic_codec_context = avcodec_alloc_context3(pimpl->mic_codec);
    if (!pimpl->mic_codec_context) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        avcodec_free_context(&pimpl->audio_codec_context);
        avcodec_free_context(&pimpl->mic_codec_context);
        spdlog::critical("mic codec retrival failed");
        throw std::runtime_error("mic codec retrival failed");
    }

    pimpl->mic_codec_context->sample_rate = 48000;
    pimpl->mic_codec_context->sample_fmt = AV_SAMPLE_FMT_FLTP;
    pimpl->mic_codec_context->bit_rate = 128000;
    pimpl->mic_codec_context->time_base = AVRational{1, 48000};
    pimpl->mic_stream->time_base = pimpl->mic_codec_context->time_base;

    if (pimpl->format_video_context->oformat->flags & AVFMT_GLOBALHEADER) {
        pimpl->mic_codec_context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    av_channel_layout_default(&pimpl->audio_codec_context->ch_layout, 2);
    av_channel_layout_default(&pimpl->mic_codec_context->ch_layout, 1);

    ret = av_opt_set(pimpl->video_codec_context->priv_data, "realtime", "1", 0);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("realtime option configuration failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("realtime option configuration failed; {}" + ffmpeg_error_string(ret));
    }

    ret = av_opt_set(pimpl->video_codec_context->priv_data, "spatial_aq","1", 0);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("spatial aq option configuration failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("spatial aq option configuration failed; {}" + ffmpeg_error_string(ret));
    }

    av_opt_set(pimpl->video_codec_context->priv_data, "prio_speed", "0", 0);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("prio speed option configuration failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("prio speed option configuration failed; {}" + ffmpeg_error_string(ret));
    }

    if (pimpl->format_video_context->oformat->flags & AVFMT_GLOBALHEADER) {
        pimpl->video_codec_context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    ret = avio_open(&pimpl->format_video_context->pb, "output.mp4", AVIO_FLAG_WRITE);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("out file open failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("out file open failed; " + ffmpeg_error_string(ret));
    }
    spdlog::info("output file opened");


    pimpl->video_packet = av_packet_alloc();
    if (!pimpl->video_packet) {
        spdlog::critical("out packet allocation returned null");
    }
    if (!pimpl->video_codec_context) {
        av_packet_free(&pimpl->video_packet);
        avformat_free_context(pimpl->format_video_context);
        spdlog::critical("out packet allocation failed");
        throw std::runtime_error("out packet allocation failed");
    }  
}

void App::initialize_video(int width, int height) {
    int ret;
    pimpl->video_codec_context->width = width;
    pimpl->video_codec_context->height = height;

    ret = avcodec_open2(pimpl->video_codec_context, pimpl->video_codec, NULL);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("out context opening failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("out context opening failed; " + ffmpeg_error_string(ret));
    }

    ret = avcodec_open2(pimpl->audio_codec_context, pimpl->audio_codec, nullptr);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("audio context opening failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("audio context opening failed; " + ffmpeg_error_string(ret));
    }

    ret = avcodec_open2(pimpl->mic_codec_context, pimpl->mic_codec, nullptr);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("mic context opening failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("mic context opening failed; " + ffmpeg_error_string(ret));
    }


    ret = avcodec_parameters_from_context(pimpl->video_stream->codecpar, pimpl->video_codec_context);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("could not set out codec parameters; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("could not set out codec parameters" + ffmpeg_error_string(ret));
    }

    ret = avcodec_parameters_from_context(pimpl->audio_stream->codecpar, pimpl->audio_codec_context); 
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("could not set out audio parameters; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("could not set out audio parameters" + ffmpeg_error_string(ret));
    }

    ret = avcodec_parameters_from_context(pimpl->mic_stream->codecpar, pimpl->mic_codec_context); 
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("could not set out mic parameters; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("could not set out mic parameters" + ffmpeg_error_string(ret));
    }


    pimpl->video_stream->time_base = pimpl->video_codec_context->time_base;
    ret = avformat_write_header(pimpl->format_video_context, NULL);
    if (ret < 0) {
        avformat_free_context(pimpl->format_video_context);
        avcodec_free_context(&pimpl->video_codec_context);
        spdlog::critical("header write failed; {}", ffmpeg_error_string(ret));
        throw std::runtime_error("header write failed; " + ffmpeg_error_string(ret));
    }

    spdlog::info("header write succeeded");

    pimpl->video_frame = av_frame_alloc();
    if (!pimpl->video_frame) {
        spdlog::critical("output frame allocation returned null: width={} height={}", width, height);
    }
    pimpl->video_frame->format = pimpl->video_codec_context->pix_fmt;
    pimpl->video_frame->width = pimpl->video_codec_context->width;
    pimpl->video_frame->height = pimpl->video_codec_context->height;
    ret = av_frame_get_buffer(pimpl->video_frame, 32);
    if (ret < 0) {
        spdlog::error("output frame buffer allocation failed: width={} height={} error={}",
            width, height, ffmpeg_error_string(ret));
    }

    pimpl->video_initialized = true;
    spdlog::info("encoder initialized: width={}, height={}", width, height);
}

void App::initialize_audio(CMSampleBufferRef buffer, int samples, bool mic) {
    AVChannelLayout ch_layout = AV_CHANNEL_LAYOUT_STEREO;

    if (mic) {
        pimpl->mic_swr_context = nullptr;
    } else {
        pimpl->audio_swr_context = nullptr;
    }

    CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(buffer);
    const AudioStreamBasicDescription* asbd = CMAudioFormatDescriptionGetStreamBasicDescription((CMAudioFormatDescriptionRef)format);
    int sample_rate = asbd->mSampleRate;
    int input_channels = asbd->mChannelsPerFrame;
    AVChannelLayout input_layout;
    av_channel_layout_default(&input_layout, input_channels);

    AVSampleFormat input_fmt;
    bool non_interleaved = (asbd->mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    if ((asbd->mFormatFlags & kAudioFormatFlagIsFloat) && asbd->mBitsPerChannel == 32) {
        input_fmt = non_interleaved ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_FLT;
    } else if ((asbd->mFormatFlags & kAudioFormatFlagIsSignedInteger) && asbd->mBitsPerChannel == 16) {
        input_fmt = non_interleaved ? AV_SAMPLE_FMT_S16P : AV_SAMPLE_FMT_S16;
    } else {
        spdlog::error("unsupported input format");
        return;
    }

    int ret;
    if (mic) {
        ret = swr_alloc_set_opts2(
            &pimpl->mic_swr_context, &pimpl->mic_codec_context->ch_layout, pimpl->mic_codec_context->sample_fmt, 
            pimpl->mic_codec_context->sample_rate, &input_layout, 
            input_fmt, sample_rate, 0, nullptr
        );
        if (ret < 0) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("mic swr option configuration failed; {}", ffmpeg_error_string(ret));
            throw std::runtime_error("mic swr option configuration failed; " + ffmpeg_error_string(ret));
        }

        ret = swr_init(pimpl->mic_swr_context);
        if (ret < 0) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("mic swr initialization failed; {}", ffmpeg_error_string(ret));
            throw std::runtime_error("mic swr initialization failed; " + ffmpeg_error_string(ret));
        }

        pimpl->mic_packet = av_packet_alloc();
        if (!pimpl->mic_packet) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("mic packet allocation failed");
            throw std::runtime_error("mic packet allocation failed");
        }

        pimpl->mic_fifo = av_audio_fifo_alloc(pimpl->mic_codec_context->sample_fmt, pimpl->mic_codec_context->ch_layout.nb_channels, samples);

        spdlog::info("mic encoder initialized");
        pimpl->mic_initialized = true;
    } else {
        ret = swr_alloc_set_opts2(
            &pimpl->audio_swr_context, &pimpl->audio_codec_context->ch_layout, pimpl->audio_codec_context->sample_fmt, 
            pimpl->audio_codec_context->sample_rate, &input_layout, 
            input_fmt, sample_rate, 0, nullptr
        );  
        if (ret < 0) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("audio swr option configuration failed; {}", ffmpeg_error_string(ret));
            throw std::runtime_error("audio swr option configuration failed; " + ffmpeg_error_string(ret));
        }

        ret = swr_init(pimpl->audio_swr_context);
        if (ret < 0) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("audio swr initialization failed; {}", ffmpeg_error_string(ret));
            throw std::runtime_error("audio swr initialization failed; " + ffmpeg_error_string(ret));
        }

        pimpl->audio_packet = av_packet_alloc();
        if (!pimpl->audio_packet) {
            av_packet_free(&pimpl->video_packet);
            avformat_free_context(pimpl->format_video_context);
            spdlog::critical("audio packet allocation failed");
            throw std::runtime_error("audio packet allocation failed");
        }

        pimpl->audio_fifo = av_audio_fifo_alloc(pimpl->audio_codec_context->sample_fmt, pimpl->audio_codec_context->ch_layout.nb_channels, samples);

        spdlog::info("audio encoder initialized");
        pimpl->audio_initialized = true;
    }
}

void App::encode_video(uint8_t* address, int bytesPerRow, int width, int height, int64_t time) {
    if (!pimpl->video_initialized) {
        initialize_video(width, height);
        double bits_per_pixel = 0.08;
        double fps = 60.0;
        int64_t bitrate = width * height * fps * bits_per_pixel;
        pimpl->video_codec_context->bit_rate = bitrate;
    }

    if (!pimpl->sws_context) {
        pimpl->sws_context = sws_getContext(
            width, height, AV_PIX_FMT_BGRA,
            pimpl->video_codec_context->width, pimpl->video_codec_context->height, AV_PIX_FMT_YUV420P,
            SWS_BILINEAR, nullptr, nullptr, nullptr
        );
        if (!pimpl->sws_context) {
            spdlog::error("pixel format conversion context creation failed: width={} height={}", width, height);
        }
    }

    int ret = av_frame_make_writable(pimpl->video_frame);
    if (ret < 0) {
        spdlog::error("output frame is not writable: error={}", ffmpeg_error_string(ret));
    }

    const uint8_t* slice[1] = { address };
    int srcStride[1] = { bytesPerRow };
    ret = sws_scale(
        pimpl->sws_context, slice, srcStride, 0, height, pimpl->video_frame->data, pimpl->video_frame->linesize
    );
    if (ret <= 0) {
        spdlog::error("pixel format conversion produced no output: width={} height={} stride={} result={}",
            width, height, bytesPerRow, ret);
    }

    AVRational timebase = { 1, 1'000'000 };
    pimpl->video_frame->pts = av_rescale_q(time, timebase, pimpl->video_codec_context->time_base);

    ret = avcodec_send_frame(pimpl->video_codec_context, pimpl->video_frame);
    if (ret < 0) {
        av_frame_free(&pimpl->video_frame);
        av_packet_unref(pimpl->video_packet);
        spdlog::error("frame send failed; {}", ffmpeg_error_string(ret));
        return;
    }

    while (true) {
        ret = avcodec_receive_packet(pimpl->video_codec_context, pimpl->video_packet);
        if (ret == AVERROR(EAGAIN)) {
            av_packet_unref(pimpl->video_packet);
            break;
        } else if (ret == AVERROR_EOF) {
            break;
        } else if (ret < 0) {
            av_frame_free(&pimpl->video_frame);
            av_packet_unref(pimpl->video_packet);
            spdlog::error("packet recieve failed; {}", ffmpeg_error_string(ret));
            break;
        }

        av_packet_rescale_ts(pimpl->video_packet, pimpl->video_codec_context->time_base, pimpl->video_stream->time_base);
        pimpl->video_packet->stream_index = pimpl->video_stream->index;

        ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->video_packet);
        if (ret < 0) {
            av_frame_free(&pimpl->video_frame);
            av_packet_unref(pimpl->video_packet);
            spdlog::error("write frame failed; {}", ffmpeg_error_string(ret));
            break;
        }

        av_packet_unref(pimpl->video_packet);
    }
}

void App::encode_audio(CMSampleBufferRef buffer, AudioBufferList* abl) {
    if (!pimpl->video_initialized) {
        spdlog::warn("video encoder not yet initialized for audio muxing");
        return;
    }

    int in_samples = (int)CMSampleBufferGetNumSamples(buffer);
    if ((!pimpl->audio_initialized)) {
        initialize_audio(buffer, in_samples, false);
    }

    if (!CMSampleBufferDataIsReady(buffer)) {
        return;
    }

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(buffer);
    int ret;

    const uint8_t* in_data[2] = {
        (const uint8_t*)abl->mBuffers[0].mData,
        abl->mNumberBuffers > 1 ? (const uint8_t*)abl->mBuffers[1].mData : nullptr
    };

    uint8_t** converted_data = nullptr;
    av_samples_alloc_array_and_samples(
        &converted_data, nullptr, pimpl->audio_codec_context->ch_layout.nb_channels,
        in_samples, pimpl->audio_codec_context->sample_fmt, 0
    );

    int out_samples = swr_convert(pimpl->audio_swr_context, converted_data, in_samples, in_data, in_samples);

    ret = av_audio_fifo_realloc(pimpl->audio_fifo, av_audio_fifo_size(pimpl->audio_fifo) + out_samples);
    if (ret < 0) {
        spdlog::error("error allocating first in first out audio buffer; {}", ffmpeg_error_string(ret));
        return;
    }

    ret = av_audio_fifo_write(pimpl->audio_fifo, (void**)converted_data, out_samples);
    if (ret < 0) {
        spdlog::error("error writing first in first out audio buffer; {}", ffmpeg_error_string(ret));
        return;
    }

    av_freep(&converted_data[0]);
    av_freep(&converted_data);

    const int frame_size = pimpl->audio_codec_context->frame_size;

    while (av_audio_fifo_size(pimpl->audio_fifo) >= frame_size) {
        AVFrame* frame = av_frame_alloc();
        frame->nb_samples = frame_size;
        av_channel_layout_copy(&frame->ch_layout, &pimpl->audio_codec_context->ch_layout);
        frame->format = pimpl->audio_codec_context->sample_fmt;
        frame->sample_rate = pimpl->audio_codec_context->sample_rate;
        av_frame_get_buffer(frame, 0);

        if (av_audio_fifo_read(pimpl->audio_fifo, (void**)frame->data, frame_size) < frame_size) {
            av_frame_free(&frame);
            break;
        }

        frame->pts = pimpl->audio_pts;
        pimpl->audio_pts += frame_size;

        ret = avcodec_send_frame(pimpl->audio_codec_context, frame);
        if (ret < 0) {
            spdlog::error("audio frame send failed; {}", ffmpeg_error_string(ret));
        } else {
            while (true) {
                ret = avcodec_receive_packet(pimpl->audio_codec_context, pimpl->audio_packet);
                if (ret == AVERROR(EAGAIN)) {
                    break;
                }
                if (ret < 0) {
                    av_packet_unref(pimpl->audio_packet);
                    spdlog::error("cannot recieve audio packet; {}", ffmpeg_error_string(ret));
                    break;
                }

                av_packet_rescale_ts(pimpl->audio_packet, pimpl->audio_codec_context->time_base, pimpl->audio_stream->time_base);
                pimpl->audio_packet->stream_index = pimpl->audio_stream->index;
                std::lock_guard<std::mutex> lock(pimpl->mux_mutex);

                ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->audio_packet);
                if (ret < 0) {
                    av_packet_unref(pimpl->audio_packet);
                    spdlog::error("cannot recieve audio packet; {}", ffmpeg_error_string(ret));
                    break;
                }
                av_packet_unref(pimpl->audio_packet);
            }
            
            av_frame_free(&frame);
        }
    }
}

void App::encode_mic(CMSampleBufferRef buffer, AudioBufferList* abl) {
    if (!pimpl->video_initialized) {
        spdlog::warn("video encoder not yet initialized for mic muxing");
        return;
    }

    int in_samples = (int)CMSampleBufferGetNumSamples(buffer);
    if ((!pimpl->mic_initialized)) {
        initialize_audio(buffer, in_samples, true);
    }

    if (!CMSampleBufferDataIsReady(buffer)) {
        return;
    }

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(buffer);
    int ret;

    const uint8_t* in_data[2] = {
        (const uint8_t*)abl->mBuffers[0].mData,
        abl->mNumberBuffers > 1 ? (const uint8_t*)abl->mBuffers[1].mData : nullptr
    };

    uint8_t** converted_data = nullptr;
    av_samples_alloc_array_and_samples(
        &converted_data, nullptr, pimpl->mic_codec_context->ch_layout.nb_channels,
        in_samples, pimpl->mic_codec_context->sample_fmt, 0
    );

    int out_samples = swr_convert(pimpl->mic_swr_context, converted_data, in_samples, in_data, in_samples);

    ret = av_audio_fifo_realloc(pimpl->mic_fifo, av_audio_fifo_size(pimpl->mic_fifo) + out_samples);
    if (ret < 0) {
        spdlog::error("error allocating first in first out mic buffer; {}", ffmpeg_error_string(ret));
        return;
    }

    ret = av_audio_fifo_write(pimpl->mic_fifo, (void**)converted_data, out_samples);
    if (ret < 0) {
        spdlog::error("error writing first in first out mic buffer; {}", ffmpeg_error_string(ret));
        return;
    }

    av_freep(&converted_data[0]);
    av_freep(&converted_data);

    const int frame_size = pimpl->mic_codec_context->frame_size;

    while (av_audio_fifo_size(pimpl->mic_fifo) >= frame_size) {
        AVFrame* frame = av_frame_alloc();
        frame->nb_samples = frame_size;
        av_channel_layout_copy(&frame->ch_layout, &pimpl->mic_codec_context->ch_layout);
        frame->format = pimpl->mic_codec_context->sample_fmt;
        frame->sample_rate = pimpl->mic_codec_context->sample_rate;
        av_frame_get_buffer(frame, 0);

        if (av_audio_fifo_read(pimpl->mic_fifo, (void**)frame->data, frame_size) < frame_size) {
            av_frame_free(&frame);
            break;
        }

        frame->pts = pimpl->mic_pts;
        pimpl->mic_pts += frame_size;

        ret = avcodec_send_frame(pimpl->mic_codec_context, frame);
        if (ret < 0) {
            spdlog::error("mic frame send failed; {}", ffmpeg_error_string(ret));
        } else {
            while (true) {
                ret = avcodec_receive_packet(pimpl->mic_codec_context, pimpl->mic_packet);
                if (ret == AVERROR(EAGAIN)) {
                    break;
                }
                if (ret < 0) {
                    av_packet_unref(pimpl->mic_packet);
                    spdlog::error("cannot recieve mic packet; {}", ffmpeg_error_string(ret));
                    break;
                }

                av_packet_rescale_ts(pimpl->mic_packet, pimpl->mic_codec_context->time_base, pimpl->mic_stream->time_base);
                pimpl->mic_packet->stream_index = pimpl->mic_stream->index;
                std::lock_guard<std::mutex> lock(pimpl->mux_mutex);

                ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->mic_packet);
                if (ret < 0) {
                    av_packet_unref(pimpl->mic_packet);
                    spdlog::error("cannot recieve mic packet; {}", ffmpeg_error_string(ret));
                    break;
                }
                av_packet_unref(pimpl->mic_packet);
            }
            
            av_frame_free(&frame);
        }
    }
}

void App::finish() {
    spdlog::info("user interruption requested");

    int ret = avcodec_send_frame(pimpl->video_codec_context, nullptr);
    if (ret == AVERROR_EOF) {
        spdlog::warn("encoder was already flushed during finalization");
        av_frame_free(&pimpl->video_frame);
        av_packet_unref(pimpl->video_packet);
        return;
    } else if (ret < 0) {
        av_frame_free(&pimpl->video_frame);
        av_packet_unref(pimpl->video_packet);
        spdlog::error("frame flush failed; {}", ffmpeg_error_string(ret));
        return;
    }

    while (true) {
        ret = avcodec_receive_packet(pimpl->video_codec_context, pimpl->video_packet);
        if (ret == AVERROR(EAGAIN)) {
            break;
        } else if (ret == AVERROR_EOF) {
            av_frame_free(&pimpl->video_frame);
            av_packet_unref(pimpl->video_packet);
            break;
        } else if (ret < 0) {
            av_frame_free(&pimpl->video_frame);
            av_packet_unref(pimpl->video_packet);
            spdlog::error("packet recieve failed; {}", ffmpeg_error_string(ret));
            break;
        }


        av_packet_rescale_ts(pimpl->video_packet, pimpl->video_codec_context->time_base, pimpl->video_stream->time_base);
        pimpl->video_packet->stream_index = pimpl->video_stream->index;

        ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->video_packet);
        if (ret < 0) {
            av_frame_free(&pimpl->video_frame);
            av_packet_unref(pimpl->video_packet);
            spdlog::error("last video write frame failed; {}", ffmpeg_error_string(ret));
            break;
        }

        av_packet_unref(pimpl->video_packet);
    }

    ret = avcodec_send_frame(pimpl->audio_codec_context, nullptr);
    if (ret == AVERROR_EOF) {
        spdlog::warn("audio encoder was already flushed during finalization");
        av_packet_unref(pimpl->audio_packet);
        return;
    } else if (ret < 0) {
        av_packet_unref(pimpl->audio_packet);
        spdlog::error("frame flush failed; {}", ffmpeg_error_string(ret));
        return;
    }

    while (true) {
        ret = avcodec_receive_packet(pimpl->audio_codec_context, pimpl->audio_packet);
        if (ret == AVERROR(EAGAIN)) {
            break;
        } else if (ret == AVERROR_EOF) {
            av_packet_unref(pimpl->audio_packet);
            break;
        } else if (ret < 0) {
            av_packet_unref(pimpl->audio_packet);
            spdlog::error("audio packet flush recieve failed; {}", ffmpeg_error_string(ret));
            break;
        }


        av_packet_rescale_ts(pimpl->audio_packet, pimpl->audio_codec_context->time_base, pimpl->audio_stream->time_base);
        pimpl->audio_packet->stream_index = pimpl->audio_stream->index;

        ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->audio_packet);
        if (ret < 0) {
            av_packet_unref(pimpl->audio_packet);
            spdlog::error("last audio flush write frame failed; {}", ffmpeg_error_string(ret));
            break;
        }

        av_packet_unref(pimpl->audio_packet);
    }

    while (true) {
        ret = avcodec_receive_packet(pimpl->mic_codec_context, pimpl->mic_packet);
        if (ret == AVERROR(EAGAIN)) {
            break;
        } else if (ret == AVERROR_EOF) {
            av_packet_unref(pimpl->mic_packet);
            break;
        } else if (ret < 0) {
            av_packet_unref(pimpl->mic_packet);
            spdlog::error("mic packet flush recieve failed", ffmpeg_error_string(ret));
            break;
        }


        av_packet_rescale_ts(pimpl->mic_packet, pimpl->mic_codec_context->time_base, pimpl->mic_stream->time_base);
        pimpl->mic_packet->stream_index = pimpl->mic_stream->index;

        ret = av_interleaved_write_frame(pimpl->format_video_context, pimpl->mic_packet);
        if (ret < 0) {
            av_packet_unref(pimpl->mic_packet);
            spdlog::error("last audio flush write frame failed; {}", ffmpeg_error_string(ret));
            break;
        }

        av_packet_unref(pimpl->mic_packet);
    }

    ret = av_interleaved_write_frame(pimpl->format_video_context, nullptr);
    if (ret < 0) {
        spdlog::error("flush write frame failed; {}", ffmpeg_error_string(ret));
    }

    ret = av_write_trailer(pimpl->format_video_context);
    if (ret < 0) {
        spdlog::error("trailer write failed; {}", ffmpeg_error_string(ret));
    } else {
        spdlog::info("output written successfully: path=output.mp4");
    }

}

App::~App() {
    avformat_free_context(pimpl->format_video_context);
    avcodec_free_context(&pimpl->video_codec_context);
    av_packet_free(&pimpl->video_packet);
    av_packet_unref(pimpl->audio_packet);
    av_packet_free(&pimpl->audio_packet);
    av_packet_unref(pimpl->mic_packet);
    av_packet_free(&pimpl->mic_packet);
}


int main() {
    auto log_console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    log_console_sink->set_pattern("\033[2m%Y-%m-%d %H:%M:%S.%e\033[22m [%^%l%$] %v");

    auto log_file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>("app.log", true);
    log_file_sink->set_level(spdlog::level::info);
    log_file_sink->set_pattern("%Y-%m-%d %H:%M:%S.%e [%^%l%$] %v");

    std::shared_ptr<spdlog::logger> logger = std::make_shared<spdlog::logger>("my_logger", spdlog::sinks_init_list{log_console_sink, log_file_sink});
    spdlog::set_default_logger(logger);

    av_log_set_level(AV_LOG_WARNING);
    av_log_set_callback(ffmpeg_callback);
    spdlog::info("application started");

    App main(true);
    spdlog::info("starting screen capture");
    run(&main);

    std::cout << "Press C to clip, or Q to quit...\n";
    while (true) {
        // macOS Virtual Key Code 12 = Q
        if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, 12)) {
            stop(&main);
            break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(10'000));
    }

    spdlog::info("application stopped");
    return 0;
}
