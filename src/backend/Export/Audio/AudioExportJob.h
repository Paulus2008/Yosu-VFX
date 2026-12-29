#pragma once

#include "backend/Audio/Master/LoudnessMeter.h"
#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Export/Format/AudioExportFormat.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <map>
#include <optional>
#include <thread>

struct AudioExportRequest {
    // Built at format.sampleRate.
    AudioMixPlan plan;
    qint64 totalSamples = 0;
    // format.layout: the plan's layout, or Stereo for its downmix. ADM files
    // always have the plan's layout, and every object track on its own.
    AudioExportFormat format;
    QString path;
    // Also one file per audible track, "<name> - <track>.<suffix>": strip,
    // position, master and limiter as in the mix, so the stems add up to it.
    // Not for ADM, which has the tracks apart already.
    bool stems = false;
    // The mix is brought to this loudness first (LoudnessNormalizer), stems and
    // ADM channels by the same gain. None: as it is mixed.
    std::optional<float> targetLufs;
    std::map<int, QString> trackNames; // by track id
};

// Writes the timeline mix (and its stems) in one pass on a thread of its own;
// a target loudness takes one or more passes before it.
// The GUI polls progress() and isFinished(); nothing blocks but cancelling,
// for one block at most. Files appear under their name only when complete: a
// cancelled or failed export leaves an existing file untouched.
class AudioExportJob final {
public:
    explicit AudioExportJob(AudioExportRequest request); // starts
    ~AudioExportJob();                                   // cancels and waits
    AudioExportJob(const AudioExportJob&) = delete;
    AudioExportJob& operator=(const AudioExportJob&) = delete;

    void cancel() noexcept { cancelled_.store(true, std::memory_order_relaxed); }
    double progress() const noexcept; // 0 .. 1
    bool isFinished() const noexcept { return finished_.load(std::memory_order_acquire); }

    // Valid once isFinished().
    struct Result {
        QString error; // empty: succeeded (or cancelled)
        bool cancelled = false;
        QStringList files; // the mix first
        float peak = 0.0F; // of all channels, linear; > 1 is clipped by integer formats
        Loudness loudness; // of the mix

        bool succeeded() const { return error.isEmpty() && !cancelled; }
    };
    const Result& result() const noexcept { return result_; }

    // The file of a stem beside `path`.
    static QString stemPath(const QString& path, const QString& trackName);

private:
    void run();

    const AudioExportRequest request_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> finished_{false};
    std::atomic<double> measured_{0.0}; // of the passes before writing, 0 .. 1
    std::atomic<qint64> writtenSamples_{0};
    Result result_;
    std::thread thread_;
};
