#include "FFmpegAudioEncoder.h"

#include "FFmpegAudioTrack.h"

#include <QByteArray>
#include <QObject>

extern "C" {
#include <libavutil/error.h>
}

namespace {

QString ffmpegError(int code) {
    char message[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, message, sizeof(message));
    return QString::fromLocal8Bit(message);
}

struct Setup {
    const char* muxer = nullptr;
    const char* encoder = nullptr;
    int bitRatePerChannel = 0;
};

Setup setupOf(AudioExportCodec codec) {
    switch (codec) {
    case AudioExportCodec::Flac:
        return {"flac", "flac"};
    case AudioExportCodec::Aac:
        return {"ipod", "aac", 128000};
    default:
        return {"opus", "libopus", 96000};
    }
}

} // namespace

struct FFmpegAudioEncoder::Impl {
    AVFormatContext* format = nullptr;
    FFmpegAudioTrack track;

    ~Impl() { close(); }
    void close() {
        track.close();
        if (format) {
            avio_closep(&format->pb);
            avformat_free_context(format);
            format = nullptr;
        }
    }
};

FFmpegAudioEncoder::FFmpegAudioEncoder() : impl_(std::make_unique<Impl>()) {}

FFmpegAudioEncoder::~FFmpegAudioEncoder() = default;

bool FFmpegAudioEncoder::isAvailable(AudioExportCodec codec) {
    return avcodec_find_encoder_by_name(setupOf(codec).encoder) != nullptr;
}

bool FFmpegAudioEncoder::open(const QString& path, const AudioExportFormat& requested,
                              QString* error) {
    impl_->close();
    const AudioExportFormat format = requested.normalized();
    const Setup setup = setupOf(format.codec);
    const QByteArray encodedPath = path.toUtf8();
    int result = avformat_alloc_output_context2(&impl_->format, nullptr, setup.muxer,
                                                encodedPath.constData());
    if (result < 0) {
        *error = QObject::tr("Could not create the audio file: %1").arg(ffmpegError(result));
        return false;
    }
    FFmpegAudioSettings settings;
    settings.encoderName = setup.encoder;
    settings.bitDepth = format.bitDepth;
    settings.sampleRate = format.sampleRate;
    settings.layout = format.layout;
    settings.bitRate = static_cast<std::int64_t>(setup.bitRatePerChannel) * speakerCount(format.layout);
    if (!impl_->track.open(impl_->format, settings, error)) {
        impl_->close();
        return false;
    }
    result = avio_open(&impl_->format->pb, encodedPath.constData(), AVIO_FLAG_WRITE);
    if (result < 0) {
        *error = QObject::tr("Could not open the export file: %1").arg(ffmpegError(result));
        impl_->close();
        return false;
    }
    result = avformat_write_header(impl_->format, nullptr);
    if (result < 0) {
        *error = QObject::tr("Could not write the file header: %1").arg(ffmpegError(result));
        impl_->close();
        return false;
    }
    return true;
}

bool FFmpegAudioEncoder::write(const float* interleaved, qint64 frames, QString* error) {
    return impl_->track.write(interleaved, frames, error);
}

bool FFmpegAudioEncoder::finish(const Loudness&, QString* error) {
    if (!impl_->format) {
        *error = QObject::tr("The export encoder cannot finalize this output.");
        return false;
    }
    bool ok = impl_->track.finish(error);
    if (ok) {
        int result = av_write_trailer(impl_->format);
        // A full disk may only show when the buffer is flushed.
        const int closed = avio_closep(&impl_->format->pb);
        result = result < 0 ? result : closed;
        ok = result >= 0;
        if (!ok) {
            *error = QObject::tr("Could not finalize the export file: %1").arg(ffmpegError(result));
        }
    }
    impl_->close();
    return ok;
}
