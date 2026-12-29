#pragma once

// FFmpeg helpers shared by the audio probe (AudioFileDecoder) and the reader
// (AudioSourceReader). Internal to backend/Audio/Decode: include it only from
// .cpp files, it pulls in the FFmpeg headers.

#include <QString>

extern "C" {
#include <libavformat/avformat.h>
}

#include <memory>

namespace fxaudio {

QString ffmpegError(int code);

struct FormatCloser {
    void operator()(AVFormatContext* format) const { avformat_close_input(&format); }
};
using FormatPtr = std::unique_ptr<AVFormatContext, FormatCloser>;

// The container with its streams read, or null (`error` set).
FormatPtr openMedia(const QString& path, QString* error);

// Best real video stream, or -1. Cover art of audio files (attached
// pictures) is not a timeline.
int videoStreamIndex(AVFormatContext* format);

// The `choice`-th audio stream (AudioSourceRef::stream), -1: the best one.
// An FFmpeg error code if there is none; `codec` (optional): its decoder.
int audioStreamIndex(AVFormatContext* format, int choice, const AVCodec** codec = nullptr);

} // namespace fxaudio
