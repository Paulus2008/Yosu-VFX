#pragma once

#include "backend/Viewer/Decode/DecodeResolution.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class FFmpegVideoDecoder;

// The video picture at a playhead: asks the decoder for it, sorts out stale
// and late frames and hands on the ones to show. Owns one decoder; used by the
// timeline viewer and by the source monitor. Never blocks.
class VideoPreview final : public QObject {
public:
    struct Handlers {
        // Shows a frame; false: it could not be shown.
        std::function<bool(const VideoFrameDescriptor&)> present;
        // A frame is on its way (true) or the wait is over.
        std::function<void(bool)> loading;
        // The first frame after show() of a new source is up.
        std::function<void()> ready;
        std::function<void(const QString&)> failed;
        // Source time of the master (audio) clock, -1 = none. Frames far
        // behind it are dropped while newer ones are on their way.
        std::function<qint64()> clockUs;
    };

    // `allocator`: GPU-readable frame memory (may be null).
    explicit VideoPreview(std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers,
                          QObject* parent = nullptr);

    // The frame of `path` at `positionUs`; `speed`: of the playback, 0 =
    // still, negative = reverse (FFmpegVideoDecoder::enqueueFrame).
    void show(const QString& path, qint64 positionUs, qint64 frameDurationUs, double speed);
    // The viewer resolution (a Force flag): large videos are decoded at it.
    // `playing`: playback goes on at the old size until the new one is there;
    // otherwise the shown frame comes again.
    void setResolution(DecodeResolutionPolicy resolution, bool playing);
    // Upcoming cut: its first frame is decoded in advance.
    void prepareCut(const QString& path, qint64 positionUs);
    // Nothing to show; a frame still being decoded is ignored.
    void clear();

    const QString& path() const noexcept { return path_; }
    bool isReady() const noexcept { return ready_; }
    const FFmpegVideoDecoder& decoder() const noexcept { return *decoder_; }

private:
    void receive(const QString& path, quint64 generation, const VideoFrameDescriptor& frame);
    bool isTimely(const VideoFrameDescriptor& frame);
    void logStatistics();

    FFmpegVideoDecoder* decoder_ = nullptr;
    Handlers handlers_;
    QString path_;
    quint64 generation_ = 0;
    qint64 positionUs_ = -1;
    qint64 frameDurationUs_ = 0;
    double speed_ = 0.0;
    DecodeResolutionPolicy resolution_ = DecodeResolution::ForceFull;
    bool ready_ = false;
    // Since the last shown frame; bounds how long late frames are dropped.
    QElapsedTimer sinceShown_;
    // Shown / stale / late frames and lag behind the clock, logged every two
    // seconds of playback (fx.video.playback).
    struct {
        QElapsedTimer window;
        int shown = 0;
        int stale = 0;
        int late = 0;
        qint64 lagSumUs = 0;
        qint64 lagMaximumUs = 0;
    } statistics_;
};
