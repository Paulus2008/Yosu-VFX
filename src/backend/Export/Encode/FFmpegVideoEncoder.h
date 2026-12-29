#pragma once

#include "VideoEncoder.h"

#include <memory>

// The encoder that writes a codec on this machine.
struct ExportEncoderChoice {
    QString encoderName;   // FFmpeg encoder, e.g. "hevc_nvenc"; empty if none works
    QString label;         // e.g. "NVIDIA NVENC"
    bool hardware = false;
    QString reason;        // why no encoder is available

    bool available() const { return !encoderName.isEmpty(); }
};

// Writes the FFmpeg-backed export codecs (H.264, ProRes, DNxHR, FFV1, HEVC and AV1)
// with the 48 kHz audio of ExportFormat::audio. Pixel format and profile follow from
// ExportFormat::normalized() alone, codec-fixed values cannot be overridden by the
// caller; the colour tags from ExportDelivery::signal.
class FFmpegVideoEncoder final : public VideoEncoder {
public:
    // H.264, HEVC and AV1 are written by the first encoder that opens on this
    // machine: NVIDIA NVENC, AMD AMF, Intel Quick Sync, Media Foundation, then
    // software (OpenH264 for H.264, SVT-AV1 for AV1). The probe result is cached per codec and
    // bit depth. Codecs with a fixed encoder report it directly.
    static ExportEncoderChoice selectEncoder(const ExportFormat& format);

    FFmpegVideoEncoder();
    ~FFmpegVideoEncoder() override;

    // NVENC on the GPU that renders reads the frames from device memory.
    void shareDevice(const std::array<std::uint8_t, 16>& uuid) override;
    void setDelivery(ExportDelivery delivery) override;
    // Before open(): instead of frames the file gets the pictures of files this class wrote
    // with the same format, `like` one of them, as they are.
    void setPictures(const QString& like);
    // All of `path`, the first is frame `first`. `before`: called before each of its packets
    // with how many there were, to bring the sound up to there. `pictures`: how many it had,
    // -1 if it cannot be read.
    bool appendPictures(const QString& path, qint64 first, const std::function<bool(qint64, QString*)>& before, qint64* pictures, QString* error);
    static bool isReadable(const QString& path, QString* error);
    bool open(const QString& path, const ExportFormat& format, const FrameRate& frameRate,
              bool includeAudio, QString* error) override;
    std::optional<ExportPixelLayout> pixelLayout() const override;
    bool readsDeviceMemory() const override;
    int heldFrames() const override;
    bool encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release,
                      QString* error) override;
    bool encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) override;
    bool encodeAudioSamples(const float* samples, qint64 sampleCount, QString* error) override;
    bool finish(QString* error) override;
    void discard() override;

    QString encoderName() const override;
    QString pixelFormatName() const; // for tests

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
