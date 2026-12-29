#pragma once

#include "backend/Audio/Master/LoudnessMeter.h"
#include "backend/Export/Format/AudioExportFormat.h"

#include <QString>

#include <memory>

// Writes one audio-only file from interleaved float blocks in the channel
// order of the format's layout: PcmFileWriter for WAV and AIFF, FFmpeg for
// FLAC, AAC and Opus. The file says which speaker each channel is for.
class AudioFileEncoder {
public:
    virtual ~AudioFileEncoder() = default;

    // Whether files of `codec` can be written on this machine.
    static bool isAvailable(AudioExportCodec codec);
    static std::unique_ptr<AudioFileEncoder> create(AudioExportCodec codec);

    // `path` may have any suffix: the container follows from the format.
    virtual bool open(const QString& path, const AudioExportFormat& format, QString* error) = 0;
    virtual bool write(const float* interleaved, qint64 frames, QString* error) = 0;
    // Completes the file; `loudness` of what was written goes into formats
    // that carry it (WAV). Without finish() the file is incomplete; the
    // destructor only closes.
    virtual bool finish(const Loudness& loudness, QString* error) = 0;
};
