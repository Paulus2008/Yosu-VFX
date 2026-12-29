#include "AudioFileDecoder.h"

#include "AudioSourceReader.h"
#include "FFmpegAudioMedia.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cmath>

namespace {

double durationSeconds(const AVFormatContext* format, const AVStream* stream) {
    if (stream->duration != AV_NOPTS_VALUE && stream->duration > 0) {
        return stream->duration * av_q2d(stream->time_base);
    }
    if (format->duration != AV_NOPTS_VALUE && format->duration > 0) {
        return static_cast<double>(format->duration) / AV_TIME_BASE;
    }
    return 0.0;
}

} // namespace

AudioSourceInfo AudioFileDecoder::probe(const QString& path) {
    AudioSourceInfo info;
    QString error;
    const fxaudio::FormatPtr format = fxaudio::openMedia(path, &error);
    if (!format) {
        return info;
    }
    const int video = fxaudio::videoStreamIndex(format.get());
    const int audio = fxaudio::audioStreamIndex(format.get(), -1);
    info.hasVideo = video >= 0;
    info.hasAudio = audio >= 0;
    for (unsigned int index = 0; index < format->nb_streams; ++index) {
        info.audioStreams += format->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO ? 1 : 0;
    }
    if (audio >= 0) {
        const AVCodecParameters* parameters = format->streams[audio]->codecpar;
        info.codec = QString::fromLatin1(avcodec_get_name(parameters->codec_id));
        info.sampleRate = parameters->sample_rate;
        info.channels = parameters->ch_layout.nb_channels;
        const AVDictionaryEntry* samples = av_dict_get(format->metadata, "time_reference", nullptr, 0);
        if (samples && info.sampleRate > 0) {
            info.startUs = std::llround(static_cast<double>(QByteArray(samples->value).toLongLong()) * 1.0e6 / info.sampleRate);
        }
    }
    const int timeline = video >= 0 ? video : audio;
    if (timeline >= 0) {
        info.durationUs = std::llround(
            durationSeconds(format.get(), format->streams[timeline]) * 1000000.0);
    }
    return info;
}

DecodedAudio AudioFileDecoder::decode(const AudioSourceRef& source, int sampleRate,
                                      std::size_t maximumValues,
                                      const std::atomic<bool>* cancel) {
    DecodedAudio result;
    result.sampleRate = sampleRate;
    AudioSourceReader reader;
    if (!reader.open(source, sampleRate)) {
        result.error = reader.error();
        return result;
    }
    constexpr int ChunkFrames = 32768;
    while (true) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        int frames = ChunkFrames;
        if (maximumValues > 0) {
            const std::size_t room = maximumValues > result.samples.size()
                ? (maximumValues - result.samples.size()) / Channels : 0;
            if (room == 0) {
                // At the limit: truncated if the source goes on.
                float probeFrame[Channels];
                result.truncated = reader.read(probeFrame, 1) > 0;
                break;
            }
            frames = static_cast<int>(std::min<std::size_t>(room, ChunkFrames));
        }
        const std::size_t offset = result.samples.size();
        result.samples.resize(offset + static_cast<std::size_t>(frames) * Channels);
        const int read = reader.read(result.samples.data() + offset, frames);
        result.samples.resize(offset + static_cast<std::size_t>(read) * Channels);
        if (read < frames) {
            break;
        }
    }
    result.error = reader.error();
    result.samples.shrink_to_fit();
    return result;
}
