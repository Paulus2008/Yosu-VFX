#pragma once

#include "backend/Audio/Record/AudioRecorder.h"

#include <QObject>
#include <QPoint>
#include <QTimer>

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

class AudioMixer;
class QMenu;
class TimelineWidget;

// Recording onto the timeline: which track is armed with which input, the
// pre-roll, the running take and the clip it becomes.
//
// The input runs from the start of the transport on; where its first sample
// lies on the timeline follows from both clocks (position of the mixer, time
// of the input). What comes before the clip is cut off at the end, so the clip
// begins on its frame to the sample and what was spoken to the picture stays
// with it.
class RecordController final : public QObject {
public:
    struct Host {
        std::function<QString()> folder;                       // for the files; made if need be
        std::function<QString(const QString& path)> import;    // into the bin; its name there, empty: failed
        std::function<void(const QString& message)> status;
    };
    static constexpr int PreRolls[] = {0, 1, 2, 3, 5}; // seconds

    RecordController(TimelineWidget* timeline, AudioMixer* mixer, Host host,
                     std::unique_ptr<AudioRecorder> recorder = std::make_unique<AudioRecorder>());
    ~RecordController() override;

    // The switch in the header of the track. One track is armed at a time.
    void toggleArm(int trackId);
    int armedTrack() const noexcept { return trackId_; } // -1: none
    // Input, monitoring and pre-roll.
    void openMenu(int trackId, const QPoint& globalPosition);
    void setPreRoll(int seconds);
    int preRoll() const noexcept { return preRoll_; }

    // Shift+R: starts, or ends the take. Without an armed track the one the
    // source monitor's sound goes to is armed.
    void toggle();
    void finish(); // the take, if there is one, becomes a clip
    bool isActive() const noexcept { return state_ != State::Idle; } // the countdown counts too

private:
    // Opening: the file is there, the input has not delivered yet; the
    // transport starts with its first samples, so that nothing is missing.
    enum class State { Idle, Waiting, Opening, Rolling };
    static constexpr int TickMs = 33;

    bool arm(int trackId);
    void disarm();
    void chooseInput(int trackId, const QString& device, const std::vector<int>& inputs);
    void fillInputs(QMenu* menu, int trackId, const QString& device);
    void start();
    void roll();
    void tick();
    void follow(); // the clocks
    void abandon(const QString& reason);
    QString newFile() const;
    qint64 offsetUs() const;      // of the measurements, their median
    qint64 firstSampleUs() const; // of the take, on the timeline

    TimelineWidget* timeline_ = nullptr;
    AudioMixer* mixer_ = nullptr;
    Host host_;
    std::unique_ptr<AudioRecorder> recorder_;
    QTimer timer_;
    int trackId_ = -1;
    QString device_;
    std::vector<int> inputs_{0};
    int preRoll_ = 0;

    State state_ = State::Idle;
    std::chrono::steady_clock::time_point rollAt_; // Waiting
    int punchFrame_ = 0;                           // where the clip begins
    int fromFrame_ = 0;                            // where the transport starts
    qint64 lastUs_ = 0;                            // position last seen
    std::vector<qint64> offsets_;                  // measured: timeline minus steady clock, us
    std::vector<AudioRecorder::Peak> peaks_;
};
