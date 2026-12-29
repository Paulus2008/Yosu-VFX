#pragma once

#include "TimelineModel.h"

#include <QElapsedTimer>
#include <QtGlobal>

#include <algorithm>
#include <vector>

// Source of the playback position. The timeline playhead is always derived
// from positionUs(); timer ticks only sample it.
class PlaybackClock {
public:
    virtual ~PlaybackClock() = default;

    // Called right before start() with every clip on an audio track, so an
    // audio clock can mix them.
    virtual void prepare(const std::vector<TimelineClip>& audioClips) {
        Q_UNUSED(audioClips);
    }
    // Timeline timebase (frame positions of the clips passed to prepare()).
    virtual void setFrameRate(const FrameRate& rate) { Q_UNUSED(rate); }
    // `speed`: timeline time per real time, negative = backward.
    virtual void start(qint64 timelinePositionUs, double speed) = 0;
    virtual void stop() = 0;
    // While stopped: lets the sound at this position be heard briefly.
    virtual void scrub(qint64 timelinePositionUs) { Q_UNUSED(timelinePositionUs); }
    // Current timeline position in microseconds; monotonic in the direction
    // of play while running.
    virtual qint64 positionUs() = 0;
    virtual bool isAudioMaster() const { return false; }

    // Rounds up, so usToFrame(frameToUs(frame)) == frame for every rate.
    static qint64 frameToUs(qint64 frame, const FrameRate& rate) {
        const RationalTime time = rate.timeOfFrame(std::max<qint64>(0, frame));
        const qint64 floorUs = time.floorScaled(1000000);
        return RationalTime::fromMicroseconds(floorUs) < time ? floorUs + 1 : floorUs;
    }
    static qint64 usToFrame(qint64 positionUs, const FrameRate& rate) {
        return rate.frameAt(RationalTime::fromMicroseconds(std::max<qint64>(0, positionUs)));
    }
};

// Fallback clock without audio: monotonic wall time since start().
class WallPlaybackClock final : public PlaybackClock {
public:
    void start(qint64 timelinePositionUs, double speed) override {
        startUs_ = timelinePositionUs;
        speed_ = speed;
        timer_.start();
    }
    void stop() override {
        startUs_ = positionUs();
        timer_.invalidate();
    }
    qint64 positionUs() override {
        return timer_.isValid() ? std::max<qint64>(0, startUs_ + static_cast<qint64>(static_cast<double>(timer_.nsecsElapsed()) / 1000.0 * speed_))
                                : startUs_;
    }

private:
    QElapsedTimer timer_;
    qint64 startUs_ = 0;
    double speed_ = 1.0;
};
