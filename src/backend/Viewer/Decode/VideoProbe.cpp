#include "VideoProbe.h"

#include "DecodedPicture.h"
#include "QuickTimeAlpha.h"
#include "SequenceStream.h"

#include <QByteArrayView>
#include <QStringList>

#include <algorithm>
#include <initializer_list>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
}

namespace {

qint64 durationInMilliseconds(const AVFormatContext* format,
                              const AVStream* videoStream) {
    if (videoStream->duration != AV_NOPTS_VALUE && videoStream->duration > 0) {
        return av_rescale_q(videoStream->duration, videoStream->time_base,
                            AVRational{1, 1000});
    }
    if (format->duration != AV_NOPTS_VALUE && format->duration > 0) {
        return format->duration / (AV_TIME_BASE / 1000);
    }

    const AVRational frameRate = av_guess_frame_rate(
        const_cast<AVFormatContext*>(format),
        const_cast<AVStream*>(videoStream), nullptr);
    if (videoStream->nb_frames > 0 && frameRate.num > 0 && frameRate.den > 0) {
        return av_rescale_q(videoStream->nb_frames, av_inv_q(frameRate),
                            AVRational{1, 1000});
    }
    return 0;
}

FrameRate exactFrameRate(AVFormatContext* format, AVStream* stream) {
    // Prefer the container's declared rate (exact fraction, e.g. 24000/1001);
    // av_guess_frame_rate falls back to the measured rate.
    AVRational rate = stream->avg_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) {
        rate = av_guess_frame_rate(format, stream, nullptr);
    }
    if (rate.num <= 0 || rate.den <= 0) {
        return FrameRate(0, 1);
    }
    av_reduce(&rate.num, &rate.den, rate.num, rate.den, 1 << 30);
    return FrameRate(rate.num, rate.den);
}

std::int64_t frameCount(const AVFormatContext* format, const AVStream* stream,
                        const FrameRate& rate) {
    if (stream->nb_frames > 0) {
        return stream->nb_frames;
    }
    if (!rate.isValid()) {
        return 0;
    }
    // Exact duration * rate, rounded to the nearest whole frame.
    if (stream->duration != AV_NOPTS_VALUE && stream->duration > 0) {
        const RationalTime duration(stream->duration * stream->time_base.num,
                                    stream->time_base.den);
        return std::max<std::int64_t>(1, rate.nearestFrame(duration));
    }
    if (format->duration != AV_NOPTS_VALUE && format->duration > 0) {
        return std::max<std::int64_t>(
            1, rate.nearestFrame(RationalTime(format->duration, AV_TIME_BASE)));
    }
    return 0;
}

// Cameras and editing programs write it into the file, the video stream or a
// data stream of its own (QuickTime "tmcd").
QString stated(const AVFormatContext* format, const AVStream* video, std::initializer_list<const char*> keys) {
    for (const char* key : keys) {
        const AVDictionaryEntry* entry = av_dict_get(video->metadata, key, nullptr, 0);
        if (!entry) {
            entry = av_dict_get(format->metadata, key, nullptr, 0);
        }
        for (unsigned int index = 0; !entry && index < format->nb_streams; ++index) {
            if (format->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_DATA) {
                entry = av_dict_get(format->streams[index]->metadata, key, nullptr, 0);
            }
        }
        if (entry && entry->value[0] != '\0') {
            return QString::fromUtf8(entry->value);
        }
    }
    return {};
}

} // namespace

bool VideoProbe::read(const QString& path, VideoMetadata* metadata) {
    *metadata = {};
    if (SequenceStream::handles(path)) {
        QString error;
        return SequenceStream::probe(path, metadata, &error);
    }
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) < 0) {
        return false;
    }
    const int videoStreamIndex = avformat_find_stream_info(format, nullptr) >= 0
        ? av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)
        : -1;
    if (videoStreamIndex < 0) {
        avformat_close_input(&format);
        return false;
    }

    AVStream* videoStream = format->streams[videoStreamIndex];
    const AVCodecParameters* parameters = videoStream->codecpar;
    metadata->durationMs = durationInMilliseconds(format, videoStream);
    metadata->frameRate = exactFrameRate(format, videoStream);
    metadata->frameCount = frameCount(format, videoStream, metadata->frameRate);
    metadata->size = QSize(parameters->width, parameters->height);
    metadata->rotationDegrees = DecodedPicture::displayRotation(*videoStream);
    metadata->pixelAspect = DecodedPicture::pixelAspect(format, videoStream);
    metadata->startTimecode = stated(format, videoStream, {"timecode"});
    metadata->reel = stated(format, videoStream, {"reel_name", "com.apple.proapps.reel", "tape"});
    metadata->codec = QString::fromLatin1(avcodec_get_name(parameters->codec_id));
    if (const AVPixFmtDescriptor* pixels = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(parameters->format))) {
        metadata->pixelFormat = QString::fromLatin1(pixels->name);
        metadata->hasAlpha = (pixels->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    }
    QStringList colour;
    if (parameters->color_primaries != AVCOL_PRI_UNSPECIFIED) {
        colour << QString::fromLatin1(av_color_primaries_name(parameters->color_primaries));
    }
    if (parameters->color_trc != AVCOL_TRC_UNSPECIFIED) {
        colour << QString::fromLatin1(av_color_transfer_name(parameters->color_trc));
    }
    metadata->colour = colour.join(QStringLiteral(" / "));
    metadata->alpha = parameters->alpha_mode == AVALPHA_MODE_PREMULTIPLIED ? VideoMetadata::Alpha::Premultiplied
                      : parameters->alpha_mode == AVALPHA_MODE_STRAIGHT    ? VideoMetadata::Alpha::Straight
                                                                           : VideoMetadata::Alpha::Unknown;
    if (metadata->alpha == VideoMetadata::Alpha::Unknown &&
        QByteArrayView(format->iformat->name).contains("mov")) {
        if (const std::optional<QuickTimeAlpha> stated = readQuickTimeAlpha(path)) {
            metadata->alpha = *stated == QuickTimeAlpha::Premultiplied ? VideoMetadata::Alpha::Premultiplied
                                                                       : VideoMetadata::Alpha::Straight;
        }
    }
    for (unsigned int index = 0; index < format->nb_streams; ++index) {
        const AVCodecParameters* sound = format->streams[index]->codecpar;
        if (sound->codec_type == AVMEDIA_TYPE_AUDIO && metadata->audioStreams++ == 0) {
            metadata->audioChannels = sound->ch_layout.nb_channels;
        }
    }
    avformat_close_input(&format);
    return true;
}
