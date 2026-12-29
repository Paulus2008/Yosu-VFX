#pragma once

#include "VideoEncoder.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>

#include <algorithm>
#include <memory>
#include <vector>

class FFmpegVideoEncoder;

// Writes a video in parts beside it ("film.mov.parts"), each a finished file, and puts them
// together at the end: the packets as they are, with the sound encoded once. An export
// that stops half way (a crash, no power, cancelled) loses the part under way, and the
// same export goes on after the last one that was finished: firstFrame().
class PartedVideoEncoder final : public VideoEncoder {
public:
    struct Limits {
        double seconds = 120.0; // a part takes at least
        qint64 frames = 4;      // and has
        // `parts` of `total` frames; 0: by time.
        static Limits of(int parts, double seconds, qint64 total) {
            return parts > 0 ? Limits{0.0, std::max<qint64>(1, (total + parts - 1) / parts)} : Limits{seconds, 4};
        }
    };
    // `key`: of everything the pictures and the sound are made from. Parts of another key go.
    PartedVideoEncoder(QByteArray key, Limits limits);
    ~PartedVideoEncoder() override;

    static QString directoryOf(const QString& path) { return path + QStringLiteral(".parts"); }

    void shareDevice(const std::array<std::uint8_t, 16>& uuid) override;
    void setDelivery(ExportDelivery delivery) override;
    bool open(const QString& path, const ExportFormat& format, const FrameRate& frameRate, bool includeAudio, QString* error) override;
    qint64 firstFrame() const override { return start_; }
    std::optional<ExportPixelLayout> pixelLayout() const override;
    bool readsDeviceMemory() const override;
    int heldFrames() const override;
    bool encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release, QString* error) override;
    bool encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) override;
    bool encodeAudioSamples(const float* samples, qint64 sampleCount, QString* error) override;
    bool finish(QString* error) override;
    // The finished parts stay.
    void discard() override;
    QString encoderName() const override;

private:
    struct Part {
        qint64 first = 0;
        qint64 last = 0;
        QString picture;
        QString sound;
    };
    std::unique_ptr<FFmpegVideoEncoder> encoder(bool whole) const;
    std::vector<Part> finished() const; // one after the other from frame 0
    bool begin(qint64 frame, QString* error);
    bool end(QString* error);
    // Before `frame` is encoded: on to the next part if this one is long enough.
    bool reach(qint64 frame, QString* error);
    bool join(QString* error);
    void remove(const Part& part) const;
    void clean() const; // everything of this export beside the file
    QString pathOf(const QString& name) const { return directory_ + QLatin1Char('/') + name; }

    const QByteArray key_;
    const Limits limits_;
    std::optional<std::array<std::uint8_t, 16>> device_;
    ExportDelivery delivery_;
    QString path_;
    QString directory_;
    ExportFormat format_;
    FrameRate frameRate_{24, 1};
    bool audio_ = false;
    qint64 start_ = 0;
    qint64 first_ = 0; // of the part under way
    qint64 next_ = 0;  // frame
    std::unique_ptr<FFmpegVideoEncoder> part_;
    QFile sound_; // of the part, samples as they came
    QElapsedTimer clock_;
};
