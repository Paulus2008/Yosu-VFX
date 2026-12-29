#include "FFmpegAudioMedia.h"

#include <QByteArray>
#include <QObject>

extern "C" {
#include <libavutil/error.h>
}

namespace fxaudio {

QString ffmpegError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return QString::fromLatin1(text);
}

FormatPtr openMedia(const QString& path, QString* error) {
    AVFormatContext* raw = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    int result = avformat_open_input(&raw, encodedPath.constData(), nullptr, nullptr);
    if (result < 0) {
        *error = QObject::tr("Could not open %1: %2").arg(path, ffmpegError(result));
        return nullptr;
    }
    FormatPtr format(raw);
    result = avformat_find_stream_info(format.get(), nullptr);
    if (result < 0) {
        *error = QObject::tr("Could not read the streams of %1: %2").arg(path, ffmpegError(result));
        return nullptr;
    }
    return format;
}

int videoStreamIndex(AVFormatContext* format) {
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (index < 0 || (format->streams[index]->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0) {
        return -1;
    }
    return index;
}

int audioStreamIndex(AVFormatContext* format, int choice, const AVCodec** codec) {
    int wanted = -1;
    for (unsigned int index = 0; choice >= 0 && index < format->nb_streams; ++index) {
        if (format->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && choice-- == 0) {
            wanted = static_cast<int>(index);
        }
    }
    if (choice >= 0) {
        return AVERROR_STREAM_NOT_FOUND;
    }
    return av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, wanted, -1, codec, 0);
}

} // namespace fxaudio
