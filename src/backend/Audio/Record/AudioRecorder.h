#pragma once

#include "AudioInput.h"

#include "backend/Concurrency/SpscRing.h"
#include "backend/Concurrency/WakeSignal.h"

#include <QString>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

class WaveFileWriter;

// Records an input into a WAV of 24 bits at 48 kHz.
//
//   device thread   captured(): level, then into a ring; no lock, no file, no
//                   allocation. A disk that hangs for longer than RingSeconds
//                   leaves silence behind, not a shift.
//   writer thread   ring -> 48 kHz -> file, and the envelope for the timeline
//   GUI thread      everything else here
//
// Armed, the input runs and shows its level; begin() .. end() is one take.
// Monitoring plays the input on the system output while it is armed. It is
// off to begin with, never part of the take, and switches itself off when a
// microphone and a speaker have started to howl.
class AudioRecorder final {
public:
    static constexpr int FileRate = 48000;
    static constexpr int RingSeconds = 4;

    explicit AudioRecorder(std::unique_ptr<AudioInput> input = AudioInput::create());
    ~AudioRecorder();
    AudioRecorder(const AudioRecorder&) = delete;
    AudioRecorder& operator=(const AudioRecorder&) = delete;

    const AudioInput& input() const noexcept { return *input_; }

    // `inputs`: one (mono) or two (stereo) of the device.
    bool arm(const QString& device, const std::vector<int>& inputs, QString* error);
    void disarm(); // ends a take
    bool isArmed() const noexcept { return channels_ > 0; }
    int channels() const noexcept { return channels_; }
    // Why the input has stopped by itself; empty: it runs.
    QString failure() const;
    // Peaks since the last call, linear; mono on both.
    std::array<float, 2> takeLevels() noexcept;

    void setMonitoring(bool on);
    bool isMonitoring() const noexcept { return monitoring_.load(std::memory_order_relaxed); }

    struct Take {
        QString path;
        qint64 frames = 0; // at FileRate
        int channels = 1;
        qint64 lostFrames = 0; // silent in the file
        QString error;         // what is in the file up to there is good
    };
    // Starts a file that does not exist yet with the next samples.
    bool begin(const QString& path, QString* error);
    bool isRecording() const noexcept { return writer_.joinable(); }
    // When the first sample was at the input (steady clock); none until then,
    // more exact with every block of the first second.
    std::optional<std::chrono::steady_clock::time_point> startedAt() const noexcept;
    // Waits until everything is written. The first `drop` frames (at FileRate)
    // are not part of the take: a pre-roll, or what came before the picture
    // it has to fit. One more may stay.
    Take end(qint64 drop = 0);

    // The take so far for a waveform: lowest and highest sample of every
    // PeakFrames frames at FileRate, over both channels. Appends what is new.
    static constexpr int PeakFrames = 256;
    struct Peak {
        float low = 0.0F;
        float high = 0.0F;
    };
    void takePeaks(std::vector<Peak>* peaks);

private:
    class Monitor;

    void captured(const float* interleaved, int frames) noexcept; // device thread
    void write(int sampleRate);                                   // writer thread

    std::unique_ptr<AudioInput> input_;
    int channels_ = 0; // 0: not armed
    int sampleRate_ = 0;

    std::unique_ptr<SpscRing<float>> ring_; // interleaved
    WakeSignal wake_;
    std::array<std::atomic<float>, 2> levels_{};
    std::atomic<bool> taking_{false};
    std::atomic<int> inCallback_{0};
    std::atomic<std::int64_t> startedNs_{0};
    std::atomic<std::int64_t> lost_{0};
    int rate_ = 0; // of the device in this take
    // What found no room in the ring, for the writer to fill with silence:
    // behind which frame of the ring, and how much.
    struct Gap {
        std::int64_t at = 0;
        std::int64_t frames = 0;
    };
    SpscRing<Gap> gaps_{256};
    std::int64_t offered_ = 0; // device thread: frames of this take
    std::int64_t ringed_ = 0; // device thread: frames written to the ring
    std::int64_t gap_ = 0;    // device thread: lost since then

    std::unique_ptr<WaveFileWriter> file_; // the writer's while it runs
    std::thread writer_;
    std::atomic<bool> finish_{false};
    qint64 drop_ = 0; // read by the writer after finish_
    SpscRing<Peak> peaks_{1 << 14}; // more than a minute
    Take take_;

    std::unique_ptr<Monitor> monitor_;
    std::atomic<bool> monitoring_{false};
    std::int64_t howling_ = 0; // device thread: frames at full scale in a row

    struct Failure; // written by the device, read by the GUI
    std::shared_ptr<Failure> failure_;
};
