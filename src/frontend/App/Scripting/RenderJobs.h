#pragma once

#include "App/Export/VideoExport.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <vector>

// Exports in the background, one after the other: each uses the whole machine. What a
// job writes is what the timeline was when it was added. GUI thread.
class RenderJobs final {
public:
    enum class State { Waiting, Running, Done, Failed, Cancelled };
    struct Job {
        int id = 0;
        QString path;
        State state = State::Waiting;
        qint64 frames = 0; // written
        qint64 total = 0;
        QString message; // why it failed, or what it does
    };

    // `changed`: a job began or ended.
    explicit RenderJobs(std::function<void(const Job&)> changed) : changed_(std::move(changed)) {}
    // Cancels and waits for the threads of the running one.
    ~RenderJobs();

    int add(VideoExportRequest request, const QString& path);
    std::optional<Job> job(int id) const;
    bool cancel(int id); // false: it is over
    bool isWritten(const QString& path) const; // by a job that is not over

private:
    struct Entry {
        Job job;
        std::unique_ptr<VideoExportRequest> request; // until it begins
    };
    Entry* find(int id);
    void next();
    void finished();

    // Jobs that are over are forgotten, but for the last ones.
    static constexpr std::size_t Kept = 100;

    std::function<void(const Job&)> changed_;
    std::vector<Entry> entries_; // by id
    int nextId_ = 1;
    int running_ = 0; // its id, 0: none
    std::unique_ptr<VideoExport> pipeline_;
    std::unique_ptr<QObject> here_ = std::make_unique<QObject>(); // where the threads report to; before the pipeline goes
};
