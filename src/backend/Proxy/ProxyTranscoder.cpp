#include "ProxyTranscoder.h"

#include "ProxyFile.h"
#include "backend/Viewer/Decode/VideoProbe.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <memory>
#include <thread>

namespace {

constexpr AVRational Microseconds{1, 1000000};

// Ticks that hit every frame time of `rate` exactly (24000/1001: 1/24000 s),
// fine enough (>= 10 kHz) for the times of variable frame rates.
AVRational timeBaseFor(const FrameRate& rate) {
    if (!rate.isValid() || rate.num > 100000) {
        return {1, 90000};
    }
    const int multiple = static_cast<int>((10000 + rate.num - 1) / rate.num);
    return {1, static_cast<int>(rate.num) * multiple};
}

QString text(const char* source) {
    return QCoreApplication::translate("ProxyTranscoder", source);
}

QString ffmpegError(int code) {
    char message[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, message, sizeof(message));
    return QString::fromUtf8(message);
}

// Half of the machine: proxies are made while somebody works.
int workerThreads() {
    return std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 16);
}

class Writer final {
public:
    ~Writer() {
        sws_freeContext(scaler_);
        av_frame_free(&scaled_);
        av_packet_free(&packet_);
        avcodec_free_context(&encoder_);
        if (format_) {
            avio_closep(&format_->pb);
            avformat_free_context(format_);
        }
    }

    // Opens file, encoder and scaler for pictures like `first`.
    int open(const QString& path, const VideoFrameDescriptor& first, const VideoMetadata& source,
             ProxyCodec choice) {
        const AVFrame& picture = *first.avFrame;
        const auto pictureFormat = static_cast<AVPixelFormat>(picture.format);
        const AVPixFmtDescriptor* layout = av_pix_fmt_desc_get(pictureFormat);
        const bool proRes = choice == ProxyCodec::ProRes422Proxy;
        const bool alpha = proRes && layout && (layout->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;

        const QByteArray encodedPath = path.toUtf8();
        int result = avformat_alloc_output_context2(&format_, nullptr, "mov", encodedPath.constData());
        const AVCodec* codec = avcodec_find_encoder_by_name(proRes ? "prores_ks" : "dnxhd");
        if (result < 0 || !codec) {
            return result < 0 ? result : AVERROR_ENCODER_NOT_FOUND;
        }
        encoder_ = avcodec_alloc_context3(codec);
        const QSize size = ProxyFile::sizeFor(first.size);
        encoder_->width = size.width();
        encoder_->height = size.height();
        encoder_->pix_fmt = !proRes ? AV_PIX_FMT_YUV422P : alpha ? AV_PIX_FMT_YUVA444P10LE : AV_PIX_FMT_YUV422P10LE;
        encoder_->time_base = timeBaseFor(source.frameRate);
        if (source.frameRate.isValid()) {
            encoder_->framerate = {static_cast<int>(source.frameRate.num),
                                   static_cast<int>(source.frameRate.den)};
        }
        encoder_->sample_aspect_ratio = av_d2q(first.pixelAspect, 10000);
        encoder_->color_range = AVCOL_RANGE_MPEG;
        // Always tagged: an untagged small proxy would be read as BT.601.
        encoder_->colorspace = first.colorSpace == 2   ? AVCOL_SPC_BT2020_NCL
                               : first.colorSpace == 1 ? AVCOL_SPC_BT709
                                                       : AVCOL_SPC_SMPTE170M;
        encoder_->color_primaries = picture.color_primaries;
        encoder_->color_trc = picture.color_trc;
        encoder_->thread_count = workerThreads();
        encoder_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        av_opt_set(encoder_->priv_data, "profile", !proRes ? "dnxhr_lb" : alpha ? "4444" : "proxy", 0);
        if (format_->oformat->flags & AVFMT_GLOBALHEADER) {
            encoder_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        if ((result = avcodec_open2(encoder_, codec, nullptr)) < 0) {
            return result;
        }

        stream_ = avformat_new_stream(format_, nullptr);
        stream_->time_base = encoder_->time_base;
        stream_->avg_frame_rate = encoder_->framerate;
        stream_->sample_aspect_ratio = encoder_->sample_aspect_ratio;
        if ((result = avcodec_parameters_from_context(stream_->codecpar, encoder_)) < 0) {
            return result;
        }
        if (first.rotationDegrees != 0) {
            AVPacketSideData* matrix = av_packet_side_data_new(
                &stream_->codecpar->coded_side_data, &stream_->codecpar->nb_coded_side_data,
                AV_PKT_DATA_DISPLAYMATRIX, 9 * sizeof(std::int32_t), 0);
            if (!matrix) {
                return AVERROR(ENOMEM);
            }
            av_display_rotation_set(reinterpret_cast<std::int32_t*>(matrix->data), first.rotationDegrees);
        }
        av_dict_set(&format_->metadata, ProxyFile::SourceSizeKey,
                    ProxyFile::sourceSizeText(first.size).toLatin1().constData(), 0);

        AVDictionary* options = nullptr;
        av_dict_set(&options, "movflags", "use_metadata_tags", 0);
        av_dict_set_int(&options, "video_track_timescale", encoder_->time_base.den, 0);
        result = avio_open(&format_->pb, encodedPath.constData(), AVIO_FLAG_WRITE);
        if (result >= 0) {
            result = avformat_write_header(format_, &options);
        }
        av_dict_free(&options);
        if (result < 0) {
            return result;
        }

        packet_ = av_packet_alloc();
        scaled_ = av_frame_alloc();
        return packet_ && scaled_ ? openScaler(picture, first) : AVERROR(ENOMEM);
    }

    int write(const DecodedFrame& frame) {
        const AVFrame& picture = *frame.picture.avFrame;
        if (picture.width != scaler_->src_w || picture.height != scaler_->src_h ||
            picture.format != scaler_->src_format) {
            return AVERROR_INPUT_CHANGED;
        }
        // A new buffer each time: the encoder's threads keep the old ones.
        av_frame_unref(scaled_);
        scaled_->format = encoder_->pix_fmt;
        scaled_->width = encoder_->width;
        scaled_->height = encoder_->height;
        int result = av_frame_get_buffer(scaled_, 0);
        if (result >= 0) {
            result = sws_scale_frame(scaler_, scaled_, &picture);
        }
        if (result < 0) {
            return result;
        }
        scaled_->pts = av_rescale_q(frame.picture.ptsUs, Microseconds, encoder_->time_base);
        scaled_->duration = av_rescale_q(frame.durationUs, Microseconds, encoder_->time_base);
        return encode(scaled_);
    }

    int finish() {
        const int result = encode(nullptr);
        return result < 0 ? result : av_write_trailer(format_);
    }

private:
    int openScaler(const AVFrame& picture, const VideoFrameDescriptor& first) {
        scaler_ = sws_alloc_context();
        if (!scaler_) {
            return AVERROR(ENOMEM);
        }
        scaler_->src_w = picture.width;
        scaler_->src_h = picture.height;
        scaler_->src_format = picture.format;
        scaler_->dst_w = encoder_->width;
        scaler_->dst_h = encoder_->height;
        scaler_->dst_format = encoder_->pix_fmt;
        scaler_->flags = SWS_AREA | SWS_ACCURATE_RND;
        scaler_->threads = workerThreads();
        // Same matrix on both sides, narrow range out.
        const int* matrix = sws_getCoefficients(first.colorSpace == 2   ? SWS_CS_BT2020
                                                : first.colorSpace == 1 ? SWS_CS_ITU709
                                                                        : SWS_CS_ITU601);
        const int result = sws_init_context(scaler_, nullptr, nullptr);
        if (result >= 0) {
            sws_setColorspaceDetails(scaler_, matrix, first.fullRange ? 1 : 0, matrix, 0, 0, 1 << 16, 1 << 16);
        }
        return result;
    }

    int encode(const AVFrame* frame) {
        int result = avcodec_send_frame(encoder_, frame);
        while (result >= 0) {
            result = avcodec_receive_packet(encoder_, packet_);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
                return 0;
            }
            if (result >= 0) {
                packet_->stream_index = stream_->index;
                av_packet_rescale_ts(packet_, encoder_->time_base, stream_->time_base);
                result = av_interleaved_write_frame(format_, packet_);
            }
        }
        return result;
    }

    AVFormatContext* format_ = nullptr;
    AVCodecContext* encoder_ = nullptr;
    AVStream* stream_ = nullptr;
    SwsContext* scaler_ = nullptr;
    AVFrame* scaled_ = nullptr;
    AVPacket* packet_ = nullptr;
};

} // namespace

bool ProxyTranscoder::run(const QString& original, ProxyCodec codec, const Progress& progress, QString* error) {
    error->clear();
    VideoMetadata metadata;
    VideoStreamDecoder decoder({});
    DecodedFrame frame;
    if (!VideoProbe::read(original, &metadata)) {
        *error = text("%1 contains no readable video.").arg(QFileInfo(original).fileName());
        return false;
    }
    if (!decoder.open(original, error) || !decoder.frameAt(0, &frame, error)) {
        return false;
    }

    const QString target = ProxyFile::pathFor(original);
    const QString partial = target + QStringLiteral(".part");
    if (!QDir().mkpath(QFileInfo(target).path())) {
        *error = text("Could not create the folder %1.").arg(QFileInfo(target).path());
        return false;
    }
    bool cancelled = false;
    int result = 0;
    {
        Writer writer;
        result = writer.open(partial, frame.picture, metadata, codec);
        const double lengthUs = std::max(1.0, static_cast<double>(metadata.durationMs) * 1000.0);
        while (result >= 0) {
            result = writer.write(frame);
            cancelled = !progress(std::min(1.0, static_cast<double>(frame.picture.ptsUs) / lengthUs));
            if (cancelled || !decoder.next(&frame)) {
                break;
            }
        }
        if (result >= 0 && !cancelled) {
            result = writer.finish();
        }
    } // closes the file
    if (result >= 0 && !cancelled) {
        QFile::remove(target); // the outdated proxy
        if (QFile::rename(partial, target)) {
            return true;
        }
        *error = text("Could not write %1.").arg(target);
    } else if (result < 0) {
        *error = text("Could not write the proxy of %1: %2")
                     .arg(QFileInfo(original).fileName(), ffmpegError(result));
    }
    QFile::remove(partial);
    return false;
}
