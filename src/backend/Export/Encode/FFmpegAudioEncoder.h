#pragma once

#include "AudioFileEncoder.h"

#include <memory>

// The compressed files of AudioFileEncoder: FLAC, AAC in M4A, Opus.
class FFmpegAudioEncoder final : public AudioFileEncoder {
public:
    FFmpegAudioEncoder();
    ~FFmpegAudioEncoder() override;

    // Whether this FFmpeg build has the encoder of `codec`.
    static bool isAvailable(AudioExportCodec codec);

    bool open(const QString& path, const AudioExportFormat& format, QString* error) override;
    bool write(const float* interleaved, qint64 frames, QString* error) override;
    bool finish(const Loudness& loudness, QString* error) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
