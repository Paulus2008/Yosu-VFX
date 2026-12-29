#pragma once

// The audio stream of an export file: used by FFmpegVideoEncoder and
// FFmpegAudioEncoder. Internal to backend/Export/Encode: include it only from
// .cpp files, it pulls in the FFmpeg headers.

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QString>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <vector>

struct FFmpegAudioSettings {
    const char* encoderName = "pcm_s24le";
    int bitDepth = 24; // 16, 24 or 32 (float); 0 = as the codec likes it
    int sampleRate = 48000;
    SpeakerLayout layout = SpeakerLayout::Stereo;
    std::int64_t bitRate = 0; // lossy codecs
};

class FFmpegAudioTrack final {
public:
    FFmpegAudioTrack() = default;
    ~FFmpegAudioTrack();
    FFmpegAudioTrack(const FFmpegAudioTrack&) = delete;
    FFmpegAudioTrack& operator=(const FFmpegAudioTrack&) = delete;

    // Adds the stream to `format`, before its header is written.
    bool open(AVFormatContext* format, const FFmpegAudioSettings& settings, QString* error);
    bool isOpen() const noexcept { return codec_ != nullptr; }
    // Appends interleaved samples (channels of the layout); integer formats
    // and lossy codecs are clamped to full scale, float is written as it is.
    bool write(const float* interleaved, qint64 frames, QString* error);
    // The last, shorter frame and what the encoder still holds.
    bool finish(QString* error);
    void close();

private:
    bool encode(const float* interleaved, int frames, QString* error);
    bool drain(QString* error);

    AVFormatContext* format_ = nullptr;
    AVCodecContext* codec_ = nullptr;
    AVStream* stream_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* packet_ = nullptr;
    int frameSize_ = 0; // 0: any size
    qint64 position_ = 0;
    // Samples not yet filling a frame of a codec with fixed frame size.
    std::vector<float> pending_;
};
