#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace {

[[noreturn]] void throw_ffmpeg_error(int error_code, const std::string &message) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(error_code, errbuf, sizeof(errbuf));
    throw std::runtime_error(message + ": " + errbuf);
}

struct InputFormatContextDeleter {
    void operator()(AVFormatContext *ctx) const {
        avformat_close_input(&ctx);
    }
};

struct OutputFormatContextDeleter {
    void operator()(AVFormatContext *ctx) const {
        if (!ctx) {
            return;
        }
        if (!(ctx->oformat->flags & AVFMT_NOFILE) && ctx->pb) {
            avio_closep(&ctx->pb);
        }
        avformat_free_context(ctx);
    }
};

struct AVCodecContextDeleter {
    void operator()(AVCodecContext *ctx) const {
        avcodec_free_context(&ctx);
    }
};

struct AVFrameDeleter {
    void operator()(AVFrame *frame) const {
        av_frame_free(&frame);
    }
};

struct AVPacketDeleter {
    void operator()(AVPacket *packet) const {
        av_packet_free(&packet);
    }
};

using InputFormatContextPtr = std::unique_ptr<AVFormatContext, InputFormatContextDeleter>;
using OutputFormatContextPtr = std::unique_ptr<AVFormatContext, OutputFormatContextDeleter>;
using CodecContextPtr = std::unique_ptr<AVCodecContext, AVCodecContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, AVFrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, AVPacketDeleter>;
using SwsContextPtr = std::unique_ptr<SwsContext, decltype(&sws_freeContext)>;

struct NetworkGuard {
    NetworkGuard() {
        avformat_network_init();
    }
    ~NetworkGuard() {
        avformat_network_deinit();
    }
};

AVRational choose_time_base(const AVCodecContext *decoder_ctx, const AVStream *stream) {
    if (decoder_ctx->framerate.num != 0 && decoder_ctx->framerate.den != 0) {
        return av_inv_q(decoder_ctx->framerate);
    }
    if (stream->avg_frame_rate.num != 0 && stream->avg_frame_rate.den != 0) {
        return av_inv_q(stream->avg_frame_rate);
    }
    if (stream->time_base.num != 0 && stream->time_base.den != 0) {
        return stream->time_base;
    }
    return AVRational{1, 25};
}

int64_t get_frame_timestamp(const AVFrame *frame) {
    if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        return frame->best_effort_timestamp;
    }
    if (frame->pts != AV_NOPTS_VALUE) {
        return frame->pts;
    }
    return AV_NOPTS_VALUE;
}

} // namespace

int main(int argc, char *argv[]) {
    if (argc != 5) {
        std::cerr << "Usage: " << argv[0] << " <input> <output> <width> <height>\n";
        return 1;
    }

    const std::string input_path = argv[1];
    const std::string output_path = argv[2];
    int parsed_width = 0;
    int parsed_height = 0;
    try {
        parsed_width = std::stoi(argv[3]);
        parsed_height = std::stoi(argv[4]);
    } catch (const std::exception &) {
        std::cerr << "Width and height must be valid integers.\n";
        return 1;
    }

    const int target_width = parsed_width;
    const int target_height = parsed_height;

    if (target_width <= 0 || target_height <= 0) {
        std::cerr << "Target width and height must be positive integers.\n";
        return 1;
    }

    try {
        av_log_set_level(AV_LOG_INFO);
        NetworkGuard network_guard;

        AVFormatContext *raw_input_ctx = nullptr;
        int ret = avformat_open_input(&raw_input_ctx, input_path.c_str(), nullptr, nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to open input file");
        }

        InputFormatContextPtr input_ctx(raw_input_ctx);

        ret = avformat_find_stream_info(input_ctx.get(), nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to retrieve stream information");
        }

        const int video_stream_index = av_find_best_stream(input_ctx.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (video_stream_index < 0) {
            throw std::runtime_error("Unable to find a video stream in the input file.");
        }

        AVStream *input_video_stream = input_ctx->streams[video_stream_index];
        const AVCodec *decoder = avcodec_find_decoder(input_video_stream->codecpar->codec_id);
        if (!decoder) {
            throw std::runtime_error("Failed to find decoder for input video stream.");
        }

        CodecContextPtr decoder_ctx(avcodec_alloc_context3(decoder));
        if (!decoder_ctx) {
            throw std::runtime_error("Failed to allocate decoder context.");
        }

        ret = avcodec_parameters_to_context(decoder_ctx.get(), input_video_stream->codecpar);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to copy decoder parameters to context");
        }

        ret = avcodec_open2(decoder_ctx.get(), decoder, nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to open decoder");
        }

        AVFormatContext *raw_output_ctx = nullptr;
        ret = avformat_alloc_output_context2(&raw_output_ctx, nullptr, nullptr, output_path.c_str());
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to create output context");
        }
        if (!raw_output_ctx) {
            throw std::runtime_error("Failed to create output context.");
        }

        OutputFormatContextPtr output_ctx(raw_output_ctx);

        const AVCodec *encoder = nullptr;
        if (output_ctx->oformat->video_codec != AV_CODEC_ID_NONE) {
            encoder = avcodec_find_encoder(output_ctx->oformat->video_codec);
        }
        if (!encoder) {
            encoder = avcodec_find_encoder(AV_CODEC_ID_H264);
        }
        if (!encoder) {
            encoder = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
        }
        if (!encoder) {
            throw std::runtime_error("Failed to find a suitable encoder for the output video.");
        }

        AVStream *output_video_stream = avformat_new_stream(output_ctx.get(), nullptr);
        if (!output_video_stream) {
            throw std::runtime_error("Failed to create new stream for output.");
        }

        CodecContextPtr encoder_ctx(avcodec_alloc_context3(encoder));
        if (!encoder_ctx) {
            throw std::runtime_error("Failed to allocate encoder context.");
        }

        encoder_ctx->codec_id = encoder->id;
        encoder_ctx->width = target_width;
        encoder_ctx->height = target_height;
        encoder_ctx->pix_fmt = encoder->pix_fmts ? encoder->pix_fmts[0] : AV_PIX_FMT_YUV420P;
        encoder_ctx->time_base = choose_time_base(decoder_ctx.get(), input_video_stream);
        if (encoder_ctx->time_base.num <= 0 || encoder_ctx->time_base.den <= 0) {
            encoder_ctx->time_base = AVRational{1, 25};
        }
        encoder_ctx->framerate = av_inv_q(encoder_ctx->time_base);
        encoder_ctx->bit_rate = decoder_ctx->bit_rate ? decoder_ctx->bit_rate : 4'000'000;
        encoder_ctx->gop_size = decoder_ctx->gop_size ? decoder_ctx->gop_size : 12;
        encoder_ctx->max_b_frames = decoder_ctx->max_b_frames;
        encoder_ctx->sample_aspect_ratio = decoder_ctx->sample_aspect_ratio.num > 0
                                               ? decoder_ctx->sample_aspect_ratio
                                               : AVRational{1, 1};

        if (output_ctx->oformat->flags & AVFMT_GLOBALHEADER) {
            encoder_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }

        if (encoder->id == AV_CODEC_ID_H264) {
            av_opt_set(encoder_ctx->priv_data, "preset", "medium", 0);
        }

        ret = avcodec_open2(encoder_ctx.get(), encoder, nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to open encoder");
        }

        ret = avcodec_parameters_from_context(output_video_stream->codecpar, encoder_ctx.get());
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to copy encoder parameters to output stream");
        }

        output_video_stream->time_base = encoder_ctx->time_base;
        output_video_stream->avg_frame_rate = encoder_ctx->framerate;
        output_video_stream->r_frame_rate = encoder_ctx->framerate;
        output_video_stream->sample_aspect_ratio = encoder_ctx->sample_aspect_ratio;

        if (!(output_ctx->oformat->flags & AVFMT_NOFILE)) {
            ret = avio_open(&output_ctx->pb, output_path.c_str(), AVIO_FLAG_WRITE);
            if (ret < 0) {
                throw_ffmpeg_error(ret, "Failed to open output file");
            }
        }

        ret = avformat_write_header(output_ctx.get(), nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to write output header");
        }

        PacketPtr input_packet(av_packet_alloc());
        PacketPtr output_packet(av_packet_alloc());
        FramePtr decoded_frame(av_frame_alloc());
        FramePtr scaled_frame(av_frame_alloc());
        if (!input_packet || !output_packet || !decoded_frame || !scaled_frame) {
            throw std::runtime_error("Failed to allocate packet or frame structures.");
        }

        scaled_frame->format = encoder_ctx->pix_fmt;
        scaled_frame->width = encoder_ctx->width;
        scaled_frame->height = encoder_ctx->height;

        ret = av_frame_get_buffer(scaled_frame.get(), 32);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to allocate buffer for scaled frame");
        }

        SwsContextPtr sws_ctx(
            sws_getContext(
                decoder_ctx->width,
                decoder_ctx->height,
                decoder_ctx->pix_fmt,
                encoder_ctx->width,
                encoder_ctx->height,
                static_cast<AVPixelFormat>(scaled_frame->format),
                SWS_BICUBIC,
                nullptr,
                nullptr,
                nullptr),
            &sws_freeContext);

        if (!sws_ctx) {
            throw std::runtime_error("Failed to create scaling context.");
        }

        int64_t frame_index = 0;
        auto encode_and_write = [&](AVFrame *frame) {
            int result = av_frame_make_writable(scaled_frame.get());
            if (result < 0) {
                throw_ffmpeg_error(result, "Scaled frame is not writable");
            }

            sws_scale(
                sws_ctx.get(),
                frame->data,
                frame->linesize,
                0,
                frame->height,
                scaled_frame->data,
                scaled_frame->linesize);

            int64_t frame_pts = get_frame_timestamp(frame);
            if (frame_pts == AV_NOPTS_VALUE) {
                frame_pts = frame_index++;
            }

            scaled_frame->pts = av_rescale_q(frame_pts, input_video_stream->time_base, encoder_ctx->time_base);
            scaled_frame->sample_aspect_ratio = encoder_ctx->sample_aspect_ratio;

            result = avcodec_send_frame(encoder_ctx.get(), scaled_frame.get());
            if (result < 0) {
                throw_ffmpeg_error(result, "Error while sending frame to encoder");
            }

            while (true) {
                result = avcodec_receive_packet(encoder_ctx.get(), output_packet.get());
                if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
                    break;
                } else if (result < 0) {
                    throw_ffmpeg_error(result, "Error while receiving packet from encoder");
                }

                av_packet_rescale_ts(output_packet.get(), encoder_ctx->time_base, output_video_stream->time_base);
                output_packet->stream_index = output_video_stream->index;

                int write_ret = av_interleaved_write_frame(output_ctx.get(), output_packet.get());
                av_packet_unref(output_packet.get());
                if (write_ret < 0) {
                    throw_ffmpeg_error(write_ret, "Error while writing encoded packet");
                }
            }
        };

        while ((ret = av_read_frame(input_ctx.get(), input_packet.get())) >= 0) {
            if (input_packet->stream_index != video_stream_index) {
                av_packet_unref(input_packet.get());
                continue;
            }

            ret = avcodec_send_packet(decoder_ctx.get(), input_packet.get());
            if (ret < 0) {
                throw_ffmpeg_error(ret, "Error while sending packet to decoder");
            }

            while (true) {
                ret = avcodec_receive_frame(decoder_ctx.get(), decoded_frame.get());
                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                    break;
                } else if (ret < 0) {
                    throw_ffmpeg_error(ret, "Error while receiving frame from decoder");
                }

                encode_and_write(decoded_frame.get());
                av_frame_unref(decoded_frame.get());
            }
            av_packet_unref(input_packet.get());
        }

        if (ret < 0 && ret != AVERROR_EOF) {
            throw_ffmpeg_error(ret, "Error while reading input packets");
        }

        ret = avcodec_send_packet(decoder_ctx.get(), nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to flush decoder");
        }

        while (true) {
            ret = avcodec_receive_frame(decoder_ctx.get(), decoded_frame.get());
            if (ret == AVERROR_EOF || ret == AVERROR(EAGAIN)) {
                break;
            } else if (ret < 0) {
                throw_ffmpeg_error(ret, "Error while flushing decoder");
            }

            encode_and_write(decoded_frame.get());
            av_frame_unref(decoded_frame.get());
        }

        ret = avcodec_send_frame(encoder_ctx.get(), nullptr);
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to flush encoder");
        }

        while (true) {
            ret = avcodec_receive_packet(encoder_ctx.get(), output_packet.get());
            if (ret == AVERROR_EOF || ret == AVERROR(EAGAIN)) {
                break;
            } else if (ret < 0) {
                throw_ffmpeg_error(ret, "Error during encoder flush");
            }

            av_packet_rescale_ts(output_packet.get(), encoder_ctx->time_base, output_video_stream->time_base);
            output_packet->stream_index = output_video_stream->index;

            ret = av_interleaved_write_frame(output_ctx.get(), output_packet.get());
            av_packet_unref(output_packet.get());
            if (ret < 0) {
                throw_ffmpeg_error(ret, "Error while writing flushed packet");
            }
        }

        ret = av_write_trailer(output_ctx.get());
        if (ret < 0) {
            throw_ffmpeg_error(ret, "Failed to write output trailer");
        }

        std::cout << "Video successfully resized to " << target_width << "x" << target_height
                  << " and saved to " << output_path << "\n";

        return 0;
    } catch (const std::exception &ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}
