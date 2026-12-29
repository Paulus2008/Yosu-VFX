#pragma once

#include "TrackAnalyzer.h"
#include "backend/Concurrency/Parallel.h"

#include <QMetaObject>
#include <QObject>
#include <QString>

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

// Runs one analysis of footage on a thread of its own, so neither the GUI
// thread nor the decoders of the viewer nor playback wait for it. All trackers
// use it; `Run` is what they do with the pictures. The frame source is made on
// that thread (its decoder belongs to it). Progress (at most 25 times a second;
// needs `done` and `total`) and the result arrive on the thread that owns the
// worker. cancel() ends the run after the current frame; the result still
// arrives, with what is known by then. An exception `Run` throws ends it with
// that error.
template <typename Progress, typename Result>
class AnalysisWorker final : public QObject {
public:
    using Report = std::function<void(const Progress& progress)>;
    using Run = std::function<Result(TrackFrameSource& source, const std::atomic<bool>* cancel, const Report& report)>;
    using SourceFactory = std::function<std::unique_ptr<TrackFrameSource>(QString* error)>;
    using Finished = std::function<void(const Result& result, const QString& error)>;

    AnalysisWorker(Report progress, Finished finished) : progress_(std::move(progress)), finished_(std::move(finished)) {}
    ~AnalysisWorker() override {
        cancel_ = true;
        join();
    }

    // False if a run is still going.
    bool start(Run run, SourceFactory factory) {
        if (running_) {
            return false;
        }
        join();
        cancel_ = false;
        running_ = true;
        thread_ = std::thread([this, run = std::move(run), factory = std::move(factory)] { work(run, factory); });
        return true;
    }
    void cancel() { cancel_ = true; }
    bool isRunning() const noexcept { return running_; }

private:
    void work(const Run& run, const SourceFactory& factory) {
        lowerThreadPriority(); // the analysis yields to the GUI and playback
        QString error;
        auto result = std::make_shared<Result>();
        if (std::unique_ptr<TrackFrameSource> source = factory(&error)) {
            auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
            const Report report = [this, &last](const Progress& progress) {
                const auto now = std::chrono::steady_clock::now();
                if (progress.done < progress.total && now - last < std::chrono::milliseconds(40)) {
                    return;
                }
                last = now;
                QMetaObject::invokeMethod(this, [this, progress] { progress_(progress); }, Qt::QueuedConnection);
            };
            try {
                *result = run(*source, &cancel_, report);
            } catch (const std::exception& failure) {
                error = QString::fromUtf8(failure.what());
            }
        } else if (error.isEmpty()) {
            error = QStringLiteral("the source cannot be read");
        }
        QMetaObject::invokeMethod(
            this,
            [this, result, error] {
                join();
                running_ = false;
                finished_(*result, error);
            },
            Qt::QueuedConnection);
    }
    void join() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    Report progress_;
    Finished finished_;
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    bool running_ = false; // owner's thread only
};
