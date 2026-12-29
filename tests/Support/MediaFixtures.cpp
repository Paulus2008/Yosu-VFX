#include "MediaFixtures.h"

#include <QByteArray>
#include <QObject>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cmath>
#include <memory>

namespace fxtest {
namespace {

constexpr double Pi = 3.14159265358979323846;

QString ffmpegError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return QString::fromLatin1(text);
}

struct Writer {
    AVFormatContext* format = nullptr;
    AVCodecContext* audio = nullptr;
    AVCodecContext* video = nullptr;
    AVStream* audioStream = nullptr;
    AVStream* videoStream = nullptr;
    AVPacket* packet = av_packet_alloc();

    ~Writer() {
        avcodec_free_context(&audio);
        avcodec_free_context(&video);
        if (format) {
            if (format->pb && (format->oformat->flags & AVFMT_NOFILE) == 0) {
                avio_closep(&format->pb);
            }
            avformat_free_context(format);
        }
        av_packet_free(&packet);
    }

    bool drain(AVCodecContext* codec, AVStream* stream, AVFrame* frame, QString* error) {
        int result = avcodec_send_frame(codec, frame);
        if (result < 0 && result != AVERROR_EOF) {
            *error = QStringLiteral("send_frame: ") + ffmpegError(result);
            return false;
        }
        while ((result = avcodec_receive_packet(codec, packet)) >= 0) {
            if (packet->duration == 0 && codec->codec_type == AVMEDIA_TYPE_VIDEO) {
                packet->duration = 1;
            }
            av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
            packet->stream_index = stream->index;
            result = av_interleaved_write_frame(format, packet);
            av_packet_unref(packet);
            if (result < 0) {
                *error = QStringLiteral("write_frame: ") + ffmpegError(result);
                return false;
            }
        }
        return true;
    }
};

AVSampleFormat pickSampleFormat(const AVCodec* codec) {
    const void* formats = nullptr;
    int count = 0;
    if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &formats,
                                     &count) < 0 ||
        !formats || count <= 0) {
        return AV_SAMPLE_FMT_S16;
    }
    const auto* list = static_cast<const AVSampleFormat*>(formats);
    for (AVSampleFormat preferred : {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P,
                                     AV_SAMPLE_FMT_S32P, AV_SAMPLE_FMT_S32}) {
        if (std::find(list, list + count, preferred) != list + count) {
            return preferred;
        }
    }
    return list[0];
}

double toneValue(const ToneFileSpec& spec, int channel, qint64 sample) {
    if (channel > 1) {
        return 0.0; // surround channels stay silent: a downmix keeps L/R apart
    }
    const double hz = channel == 0 ? spec.leftHz : spec.rightHz;
    return spec.amplitude * std::sin(2.0 * Pi * hz * static_cast<double>(sample) / spec.sampleRate);
}

void fillAudioFrame(AVFrame* frame, const ToneFileSpec& spec, qint64 firstSample, int count) {
    const auto format = static_cast<AVSampleFormat>(frame->format);
    const bool planar = av_sample_fmt_is_planar(format) != 0;
    const int channels = frame->ch_layout.nb_channels;
    for (int index = 0; index < count; ++index) {
        for (int channel = 0; channel < channels; ++channel) {
            const double value = toneValue(spec, channel, firstSample + index);
            const int slot = planar ? index : index * channels + channel;
            uint8_t* plane = frame->data[planar ? channel : 0];
            switch (av_get_packed_sample_fmt(format)) {
            case AV_SAMPLE_FMT_FLT:
                reinterpret_cast<float*>(plane)[slot] = static_cast<float>(value);
                break;
            case AV_SAMPLE_FMT_S32:
                reinterpret_cast<int32_t*>(plane)[slot] =
                    static_cast<int32_t>(std::lround(value * 2147483647.0));
                break;
            default:
                reinterpret_cast<int16_t*>(plane)[slot] =
                    static_cast<int16_t>(std::lround(value * 32767.0));
                break;
            }
        }
    }
}

bool openVideo(Writer& writer, double pixelAspect, QString* error) {
    const AVCodec* codec = avcodec_find_encoder_by_name("libopenh264");
    if (!codec) {
        codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    }
    if (!codec) {
        *error = QStringLiteral("no video encoder");
        return false;
    }
    writer.video = avcodec_alloc_context3(codec);
    writer.video->width = 64;
    writer.video->height = 64;
    writer.video->pix_fmt = AV_PIX_FMT_YUV420P;
    writer.video->time_base = AVRational{1, 24};
    writer.video->framerate = AVRational{24, 1};
    writer.video->gop_size = 12;
    writer.video->bit_rate = 200000;
    writer.video->sample_aspect_ratio = av_d2q(pixelAspect, 1000);
    if ((writer.format->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        writer.video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    int result = avcodec_open2(writer.video, codec, nullptr);
    if (result < 0) {
        *error = QStringLiteral("open video encoder: ") + ffmpegError(result);
        return false;
    }
    writer.videoStream = avformat_new_stream(writer.format, nullptr);
    writer.videoStream->time_base = writer.video->time_base;
    writer.videoStream->sample_aspect_ratio = writer.video->sample_aspect_ratio;
    avcodec_parameters_from_context(writer.videoStream->codecpar, writer.video);
    return true;
}

bool openAudio(Writer& writer, const ToneFileSpec& spec, QString* error) {
    const QByteArray name = spec.audioCodec.toLatin1();
    const AVCodec* codec = avcodec_find_encoder_by_name(name.constData());
    if (!codec) {
        *error = QStringLiteral("no audio encoder ") + spec.audioCodec;
        return false;
    }
    writer.audio = avcodec_alloc_context3(codec);
    writer.audio->sample_fmt = pickSampleFormat(codec);
    writer.audio->sample_rate = spec.sampleRate;
    writer.audio->time_base = AVRational{1, spec.sampleRate};
    av_channel_layout_default(&writer.audio->ch_layout, spec.channels);
    if (codec->id == AV_CODEC_ID_AAC || codec->id == AV_CODEC_ID_AC3) {
        writer.audio->bit_rate = 192000;
    }
    if ((writer.format->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        writer.audio->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    int result = avcodec_open2(writer.audio, codec, nullptr);
    if (result < 0) {
        *error = QStringLiteral("open audio encoder: ") + ffmpegError(result);
        return false;
    }
    writer.audioStream = avformat_new_stream(writer.format, nullptr);
    writer.audioStream->time_base = writer.audio->time_base;
    avcodec_parameters_from_context(writer.audioStream->codecpar, writer.audio);
    return true;
}

} // namespace

bool writeToneFile(const QString& path, const ToneFileSpec& spec, QString* error) {
    QString ignored;
    error = error ? error : &ignored;
    Writer writer;
    const QByteArray encodedPath = path.toUtf8();
    const QByteArray containerName =
        spec.container == QStringLiteral("m4a")   ? QByteArray("ipod")
        : spec.container == QStringLiteral("mkv") ? QByteArray("matroska")
                                                  : spec.container.toLatin1();
    int result = avformat_alloc_output_context2(&writer.format, nullptr, containerName.constData(),
                                                encodedPath.constData());
    if (result < 0 || !writer.format) {
        *error = QStringLiteral("container: ") + ffmpegError(result);
        return false;
    }
    const bool video = spec.withVideo && spec.container != QStringLiteral("wav") &&
                       spec.container != QStringLiteral("m4a");
    const bool audio = !spec.audioCodec.isEmpty();
    const qint64 totalSamples = audio ? std::llround(spec.seconds * spec.sampleRate) : 0;
    const int videoFrames =
        spec.videoFrames > 0 ? spec.videoFrames : static_cast<int>(std::lround(spec.seconds * 24));
    if (video && !openVideo(writer, spec.pixelAspect, error)) {
        return false;
    }
    if (audio && !openAudio(writer, spec, error)) {
        return false;
    }
    if ((writer.format->oformat->flags & AVFMT_NOFILE) == 0) {
        result = avio_open(&writer.format->pb, encodedPath.constData(), AVIO_FLAG_WRITE);
        if (result < 0) {
            *error = QStringLiteral("open file: ") + ffmpegError(result);
            return false;
        }
    }
    if (!spec.timecode.isEmpty()) {
        for (unsigned int index = 0; index < writer.format->nb_streams; ++index) {
            if (writer.format->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                writer.format->streams[index]->avg_frame_rate = AVRational{24, 1}; // what the timecode counts
            }
        }
        av_dict_set(&writer.format->metadata, "timecode", spec.timecode.toUtf8().constData(), 0);
    }
    result = avformat_write_header(writer.format, nullptr);
    if (result < 0) {
        *error = QStringLiteral("write header: ") + ffmpegError(result);
        return false;
    }

    // Audio and video interleaved roughly by time so muxers see both early.
    const int audioBlock =
        audio && writer.audio->frame_size > 0 ? writer.audio->frame_size : 1024;
    qint64 nextSample = 0;
    int nextFrame = 0;
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(),
                                                       [](AVFrame* f) { av_frame_free(&f); });
    while (nextSample < totalSamples || (video && nextFrame < videoFrames)) {
        const double audioTime = static_cast<double>(nextSample) / spec.sampleRate;
        const double videoTime = nextFrame / 24.0;
        const bool audioTurn =
            nextSample < totalSamples && (!video || nextFrame >= videoFrames || audioTime <= videoTime);
        av_frame_unref(frame.get());
        if (audioTurn) {
            const int count =
                static_cast<int>(std::min<qint64>(audioBlock, totalSamples - nextSample));
            // Fixed-size encoders (AAC, AC3) take whole frames; the last one is
            // padded with silence unless the encoder accepts a short frame.
            const int capabilities = writer.audio->codec->capabilities;
            const bool fixedSize = writer.audio->frame_size > 0 &&
                                   (capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) == 0;
            const bool shortLast = (capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME) != 0;
            frame->nb_samples = fixedSize && !shortLast ? writer.audio->frame_size : count;
            frame->format = writer.audio->sample_fmt;
            frame->sample_rate = writer.audio->sample_rate;
            av_channel_layout_copy(&frame->ch_layout, &writer.audio->ch_layout);
            frame->pts = nextSample + std::llround(spec.audioStartSeconds * spec.sampleRate);
            if (av_frame_get_buffer(frame.get(), 0) < 0) {
                *error = QStringLiteral("audio buffer");
                return false;
            }
            av_samples_set_silence(frame->data, 0, frame->nb_samples,
                                   frame->ch_layout.nb_channels,
                                   static_cast<AVSampleFormat>(frame->format));
            fillAudioFrame(frame.get(), spec, nextSample, count);
            if (!writer.drain(writer.audio, writer.audioStream, frame.get(), error)) {
                return false;
            }
            nextSample += count;
        } else {
            frame->format = writer.video->pix_fmt;
            frame->width = writer.video->width;
            frame->height = writer.video->height;
            frame->pts = nextFrame;
            if (av_frame_get_buffer(frame.get(), 0) < 0) {
                *error = QStringLiteral("video buffer");
                return false;
            }
            for (int plane = 0; plane < 3; ++plane) {
                const int rows = plane == 0 ? frame->height : frame->height / 2;
                for (int y = 0; y < rows; ++y) {
                    std::fill_n(frame->data[plane] + y * frame->linesize[plane],
                                plane == 0 ? frame->width : frame->width / 2,
                                static_cast<uint8_t>(plane == 0 ? 60 + nextFrame : 128));
                }
            }
            if (!writer.drain(writer.video, writer.videoStream, frame.get(), error)) {
                return false;
            }
            ++nextFrame;
        }
    }
    if (writer.video && !writer.drain(writer.video, writer.videoStream, nullptr, error)) {
        return false;
    }
    if (audio && !writer.drain(writer.audio, writer.audioStream, nullptr, error)) {
        return false;
    }
    result = av_write_trailer(writer.format);
    if (result < 0) {
        *error = QStringLiteral("trailer: ") + ffmpegError(result);
        return false;
    }
    return true;
}

bool joinStreams(const QString& path, const QStringList& parts, QString* error) {
    struct Files {
        std::vector<AVFormatContext*> inputs;
        AVFormatContext* output = nullptr;
        ~Files() {
            for (AVFormatContext* input : inputs) {
                avformat_close_input(&input);
            }
            if (output) {
                avio_closep(&output->pb);
                avformat_free_context(output);
            }
        }
    } files;
    const QByteArray target = path.toUtf8();
    int result = avformat_alloc_output_context2(&files.output, nullptr, nullptr, target.constData());
    std::vector<int> firstStream;
    for (const QString& part : parts) {
        AVFormatContext* input = nullptr;
        if (result >= 0 && (result = avformat_open_input(&input, part.toUtf8().constData(), nullptr, nullptr)) >= 0) {
            files.inputs.push_back(input);
            result = avformat_find_stream_info(input, nullptr);
            firstStream.push_back(static_cast<int>(files.output->nb_streams));
            for (unsigned int index = 0; index < input->nb_streams && result >= 0; ++index) {
                AVStream* stream = avformat_new_stream(files.output, nullptr);
                result = avcodec_parameters_copy(stream->codecpar, input->streams[index]->codecpar);
                stream->codecpar->codec_tag = 0;
                stream->time_base = input->streams[index]->time_base;
                stream->avg_frame_rate = input->streams[index]->avg_frame_rate;
            }
        }
    }
    if (result >= 0) {
        result = avio_open(&files.output->pb, target.constData(), AVIO_FLAG_WRITE);
    }
    if (result >= 0) {
        result = avformat_write_header(files.output, nullptr);
    }
    std::unique_ptr<AVPacket, void (*)(AVPacket*)> packet(av_packet_alloc(), [](AVPacket* p) { av_packet_free(&p); });
    for (std::size_t input = 0; input < files.inputs.size() && result >= 0; ++input) {
        while (result >= 0 && av_read_frame(files.inputs[input], packet.get()) >= 0) {
            const AVRational from = files.inputs[input]->streams[packet->stream_index]->time_base;
            packet->stream_index += firstStream[input];
            av_packet_rescale_ts(packet.get(), from, files.output->streams[packet->stream_index]->time_base);
            packet->pos = -1;
            result = av_interleaved_write_frame(files.output, packet.get());
        }
    }
    if (result >= 0) {
        result = av_write_trailer(files.output);
    }
    if (result < 0 && error) {
        *error = QStringLiteral("join: ") + ffmpegError(result);
    }
    return result >= 0;
}

AudioStreamInfo probeAudio(const QString& path) {
    AudioStreamInfo info;
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) != 0) {
        return info;
    }
    if (avformat_find_stream_info(format, nullptr) < 0) {
        avformat_close_input(&format);
        return info;
    }
    info.hasVideo = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) >= 0;
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (index >= 0) {
        const AVStream* stream = format->streams[index];
        info.hasAudio = true;
        info.codec = QString::fromLatin1(avcodec_get_name(stream->codecpar->codec_id));
        info.sampleRate = stream->codecpar->sample_rate;
        info.channels = stream->codecpar->ch_layout.nb_channels;
        if (stream->start_time != AV_NOPTS_VALUE) {
            info.startSeconds = stream->start_time * av_q2d(stream->time_base);
        }
    }
    avformat_close_input(&format);
    int rate = 0;
    int channels = 0;
    const std::vector<float> samples = decodeAudioReference(path, &rate, &channels);
    if (rate > 0 && channels > 0) {
        info.seconds = static_cast<double>(samples.size() / channels) / rate;
    }
    return info;
}

ToneAnalysis analyseChannel(const std::vector<float>& interleaved, int channels, int channel,
                            int sampleRate, double expectedHz, double otherHz, qint64 firstFrame,
                            qint64 frameCount) {
    ToneAnalysis analysis;
    if (channels <= 0 || channel >= channels || sampleRate <= 0) {
        return analysis;
    }
    const qint64 available = static_cast<qint64>(interleaved.size() / channels);
    firstFrame = std::clamp<qint64>(firstFrame, 0, available);
    const qint64 count =
        frameCount < 0 ? available - firstFrame : std::min(frameCount, available - firstFrame);
    if (count <= 0) {
        return analysis;
    }
    double energy = 0.0;
    const auto goertzel = [&](double hz) {
        const double omega = 2.0 * Pi * hz / sampleRate;
        double re = 0.0;
        double im = 0.0;
        for (qint64 index = 0; index < count; ++index) {
            const double value = interleaved[(firstFrame + index) * channels + channel];
            re += value * std::cos(omega * index);
            im -= value * std::sin(omega * index);
        }
        return 2.0 * (re * re + im * im) / static_cast<double>(count);
    };
    for (qint64 index = 0; index < count; ++index) {
        const double value = interleaved[(firstFrame + index) * channels + channel];
        energy += value * value;
        analysis.peak = std::max(analysis.peak, std::abs(value));
    }
    analysis.rms = std::sqrt(energy / static_cast<double>(count));
    if (energy > 0.0) {
        analysis.expectedToneRatio = goertzel(expectedHz) / energy;
        analysis.otherToneRatio = goertzel(otherHz) / energy;
    }
    return analysis;
}

std::vector<float> decodeAudioReference(const QString& path, int* sampleRate, int* channels) {
    std::vector<float> samples;
    *sampleRate = 0;
    *channels = 0;
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) != 0) {
        return samples;
    }
    if (avformat_find_stream_info(format, nullptr) < 0) {
        avformat_close_input(&format);
        return samples;
    }
    const AVCodec* decoder = nullptr;
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (index < 0 || !decoder) {
        avformat_close_input(&format);
        return samples;
    }
    AVCodecContext* context = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(context, format->streams[index]->codecpar);
    if (avcodec_open2(context, decoder, nullptr) < 0) {
        avcodec_free_context(&context);
        avformat_close_input(&format);
        return samples;
    }
    const int outChannels = context->ch_layout.nb_channels;
    SwrContext* resampler = nullptr;
    AVChannelLayout layout;
    av_channel_layout_copy(&layout, &context->ch_layout);
    swr_alloc_set_opts2(&resampler, &layout, AV_SAMPLE_FMT_FLT, context->sample_rate, &layout,
                        context->sample_fmt, context->sample_rate, 0, nullptr);
    swr_init(resampler);
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const auto receive = [&] {
        while (avcodec_receive_frame(context, frame) >= 0) {
            const std::size_t offset = samples.size();
            samples.resize(offset + static_cast<std::size_t>(frame->nb_samples) * outChannels);
            uint8_t* out[1] = {reinterpret_cast<uint8_t*>(samples.data() + offset)};
            const int converted =
                swr_convert(resampler, out, frame->nb_samples,
                            const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
            samples.resize(offset + static_cast<std::size_t>(std::max(0, converted)) * outChannels);
        }
    };
    while (av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index && avcodec_send_packet(context, packet) >= 0) {
            receive();
        }
        av_packet_unref(packet);
    }
    avcodec_send_packet(context, nullptr);
    receive();
    *sampleRate = context->sample_rate;
    *channels = outChannels;
    av_channel_layout_uninit(&layout);
    swr_free(&resampler);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    avformat_close_input(&format);
    return samples;
}

} // namespace fxtest

namespace fxtest {

qint64 firstOnsetFrame(const std::vector<float>& interleaved, int channels, double threshold) {
    if (channels <= 0) {
        return -1;
    }
    for (std::size_t index = 0; index < interleaved.size(); ++index) {
        if (std::abs(interleaved[index]) > threshold) {
            return static_cast<qint64>(index / static_cast<std::size_t>(channels));
        }
    }
    return -1;
}

} // namespace fxtest
