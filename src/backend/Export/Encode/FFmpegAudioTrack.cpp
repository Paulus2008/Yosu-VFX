#include "FFmpegAudioTrack.h"

#include <QObject>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
}

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {

QString ffmpegError(int code) {
    char message[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, message, sizeof(message));
    return QString::fromLocal8Bit(message);
}

// Full scale is 2^(bits-1), as decoders divide: samples of a file of the same
// depth come out as they went in.
template<typename Sample>
Sample toInteger(float value, float scale, int shift) {
    const float scaled = std::clamp(value * scale, -scale, scale - 1.0F);
    return static_cast<Sample>(std::lround(scaled) * (1L << shift));
}

AVSampleFormat sampleFormat(const char* encoderName, int bitDepth) {
    for (const char* planar : {"aac", "ac3", "eac3"}) {
        if (QLatin1String(encoderName) == QLatin1String(planar)) {
            return AV_SAMPLE_FMT_FLTP;
        }
    }
    return bitDepth == 16 ? AV_SAMPLE_FMT_S16 : bitDepth == 24 ? AV_SAMPLE_FMT_S32 : AV_SAMPLE_FMT_FLT;
}

} // namespace

FFmpegAudioTrack::~FFmpegAudioTrack() {
    close();
}

bool FFmpegAudioTrack::open(AVFormatContext* format, const FFmpegAudioSettings& settings,
                            QString* error) {
    close();
    const AVCodec* codec = avcodec_find_encoder_by_name(settings.encoderName);
    if (!codec) {
        *error = QObject::tr("FFmpeg's audio encoder %1 is unavailable.")
                     .arg(QLatin1String(settings.encoderName));
        return false;
    }
    format_ = format;
    codec_ = avcodec_alloc_context3(codec);
    frame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    if (!codec_ || !frame_ || !packet_) {
        *error = QObject::tr("Could not allocate the export audio encoder.");
        close();
        return false;
    }
    codec_->sample_fmt = sampleFormat(settings.encoderName, settings.bitDepth);
    if (settings.bitDepth == 24) {
        codec_->bits_per_raw_sample = 24;
    }
    codec_->bit_rate = settings.bitRate;
    codec_->sample_rate = settings.sampleRate;
    codec_->time_base = AVRational{1, settings.sampleRate};
    av_channel_layout_from_mask(&codec_->ch_layout, speakerLayoutInfo(settings.layout).channelMask());
    if ((format->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        codec_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    int result = avcodec_open2(codec_, codec, nullptr);
    if (result < 0) {
        *error = QObject::tr("Could not start the export audio encoder: %1").arg(ffmpegError(result));
        close();
        return false;
    }
    stream_ = avformat_new_stream(format, nullptr);
    if (!stream_) {
        *error = QObject::tr("Could not allocate the export audio stream.");
        close();
        return false;
    }
    stream_->time_base = codec_->time_base;
    result = avcodec_parameters_from_context(stream_->codecpar, codec_);
    if (result < 0) {
        *error = QObject::tr("Could not configure the export audio stream: %1").arg(ffmpegError(result));
        close();
        return false;
    }
    if (settings.layout != SpeakerLayout::Stereo) {
        av_dict_set(&stream_->metadata, SpeakerLayoutTag, speakerLayoutInfo(settings.layout).id, 0);
    }
    const bool anySize = (codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) != 0;
    frameSize_ = anySize ? 0 : codec_->frame_size;
    return true;
}

bool FFmpegAudioTrack::write(const float* interleaved, qint64 frames, QString* error) {
    if (!codec_ || !interleaved || frames <= 0 || frames > (1 << 24)) {
        *error = QObject::tr("The export audio encoder is not ready.");
        return false;
    }
    if (frameSize_ <= 0) {
        return encode(interleaved, static_cast<int>(frames), error);
    }
    const auto channels = static_cast<std::size_t>(codec_->ch_layout.nb_channels);
    pending_.insert(pending_.end(), interleaved,
                    interleaved + static_cast<std::size_t>(frames) * channels);
    const std::size_t frameValues = static_cast<std::size_t>(frameSize_) * channels;
    std::size_t consumed = 0;
    for (; pending_.size() - consumed >= frameValues; consumed += frameValues) {
        if (!encode(pending_.data() + consumed, frameSize_, error)) {
            return false;
        }
    }
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(consumed));
    return true;
}

bool FFmpegAudioTrack::finish(QString* error) {
    if (!codec_) {
        return true;
    }
    if (!pending_.empty()) {
        const auto rest = static_cast<int>(pending_.size() /
                                           static_cast<std::size_t>(codec_->ch_layout.nb_channels));
        if (!encode(pending_.data(), rest, error)) {
            return false;
        }
        pending_.clear();
    }
    const int result = avcodec_send_frame(codec_, nullptr);
    if (result < 0 && result != AVERROR_EOF) {
        *error = QObject::tr("FFmpeg could not finish the export audio: %1").arg(ffmpegError(result));
        return false;
    }
    return drain(error);
}

void FFmpegAudioTrack::close() {
    av_packet_free(&packet_);
    av_frame_free(&frame_);
    avcodec_free_context(&codec_);
    format_ = nullptr;
    stream_ = nullptr;
    frameSize_ = 0;
    position_ = 0;
    pending_.clear();
}

bool FFmpegAudioTrack::encode(const float* samples, int frames, QString* error) {
    // The encoder may still hold the previous buffer: a fresh one then.
    av_frame_unref(frame_);
    frame_->format = codec_->sample_fmt;
    frame_->sample_rate = codec_->sample_rate;
    frame_->nb_samples = frames;
    frame_->pts = position_;
    int result = av_channel_layout_copy(&frame_->ch_layout, &codec_->ch_layout);
    if (result >= 0) {
        result = av_frame_get_buffer(frame_, 0);
    }
    if (result < 0) {
        *error = QObject::tr("Could not allocate export audio samples: %1").arg(ffmpegError(result));
        return false;
    }
    const int channels = codec_->ch_layout.nb_channels;
    const std::ptrdiff_t values = static_cast<std::ptrdiff_t>(frames) * channels;
    switch (codec_->sample_fmt) {
    case AV_SAMPLE_FMT_S16: {
        auto* target = reinterpret_cast<std::int16_t*>(frame_->data[0]);
        for (std::ptrdiff_t index = 0; index < values; ++index) {
            target[index] = toInteger<std::int16_t>(samples[index], 32768.0F, 0);
        }
        break;
    }
    case AV_SAMPLE_FMT_S32: {
        // 24 bit, in the upper bits.
        auto* target = reinterpret_cast<std::int32_t*>(frame_->data[0]);
        for (std::ptrdiff_t index = 0; index < values; ++index) {
            target[index] = toInteger<std::int32_t>(samples[index], 8388608.0F, 8);
        }
        break;
    }
    case AV_SAMPLE_FMT_FLTP:
        for (int channel = 0; channel < channels; ++channel) {
            auto* plane = reinterpret_cast<float*>(frame_->extended_data[channel]);
            for (int frame = 0; frame < frames; ++frame) {
                plane[frame] = std::clamp(
                    samples[static_cast<std::ptrdiff_t>(frame) * channels + channel], -1.0F, 1.0F);
            }
        }
        break;
    default: {
        auto* target = reinterpret_cast<float*>(frame_->data[0]);
        const bool lossy = codec_->bit_rate > 0 && frameSize_ > 0;
        for (std::ptrdiff_t index = 0; index < values; ++index) {
            target[index] = lossy ? std::clamp(samples[index], -1.0F, 1.0F) : samples[index];
        }
        break;
    }
    }
    position_ += frames;
    result = avcodec_send_frame(codec_, frame_);
    if (result < 0) {
        *error = QObject::tr("FFmpeg rejected an export audio frame: %1").arg(ffmpegError(result));
        return false;
    }
    return drain(error);
}

bool FFmpegAudioTrack::drain(QString* error) {
    int result = 0;
    while ((result = avcodec_receive_packet(codec_, packet_)) >= 0) {
        av_packet_rescale_ts(packet_, codec_->time_base, stream_->time_base);
        packet_->stream_index = stream_->index;
        result = av_interleaved_write_frame(format_, packet_);
        av_packet_unref(packet_);
        if (result < 0) {
            *error = QObject::tr("Could not write an encoded audio packet: %1").arg(ffmpegError(result));
            return false;
        }
    }
    if (result != AVERROR(EAGAIN) && result != AVERROR_EOF) {
        *error = QObject::tr("Could not retrieve an encoded audio packet: %1").arg(ffmpegError(result));
        return false;
    }
    return true;
}
