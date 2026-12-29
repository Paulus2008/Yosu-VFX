#include "RenderJobs.h"

#include <QCoreApplication>
#include <QTimer>

#include <algorithm>
#include <utility>

RenderJobs::~RenderJobs() {
    pipeline_.reset(); // its threads are done, then what they still report to may go
}

RenderJobs::Entry* RenderJobs::find(int id) {
    const auto found = std::lower_bound(entries_.begin(), entries_.end(), id, [](const Entry& entry, int wanted) { return entry.job.id < wanted; });
    return found != entries_.end() && found->job.id == id ? &*found : nullptr;
}

int RenderJobs::add(VideoExportRequest request, const QString& path) {
    if (entries_.size() >= Kept) {
        const auto over = std::find_if(entries_.begin(), entries_.end(), [](const Entry& entry) { return entry.job.state > State::Running; });
        if (over != entries_.end()) {
            entries_.erase(over);
        }
    }
    Entry entry;
    entry.job.id = nextId_++;
    entry.job.path = path;
    entry.job.total = request.totalFrames;
    entry.request = std::make_unique<VideoExportRequest>(std::move(request));
    entries_.push_back(std::move(entry));
    QTimer::singleShot(0, here_.get(), [this] { next(); });
    return nextId_ - 1;
}

std::optional<RenderJobs::Job> RenderJobs::job(int id) const {
    const Entry* entry = const_cast<RenderJobs*>(this)->find(id);
    if (!entry) {
        return std::nullopt;
    }
    Job job = entry->job;
    if (job.id == running_ && pipeline_) {
        job.frames = pipeline_->encodedFrames();
    }
    return job;
}

bool RenderJobs::isWritten(const QString& path) const {
    return std::any_of(entries_.begin(), entries_.end(),
                       [&path](const Entry& entry) { return entry.job.state <= State::Running && entry.job.path.compare(path, Qt::CaseInsensitive) == 0; });
}

bool RenderJobs::cancel(int id) {
    Entry* entry = find(id);
    if (!entry || entry->job.state > State::Running) {
        return false;
    }
    if (id == running_) {
        pipeline_->cancel(); // finished() follows
        return true;
    }
    entry->job.state = State::Cancelled;
    entry->request.reset();
    changed_(entry->job);
    return true;
}

void RenderJobs::next() {
    if (running_ != 0) {
        return;
    }
    const auto waiting = std::find_if(entries_.begin(), entries_.end(), [](const Entry& entry) { return entry.job.state == State::Waiting; });
    if (waiting == entries_.end()) {
        return;
    }
    const int id = waiting->job.id;
    ExportPipeline::Events events;
    events.status = [this, id](const QString& text) {
        QMetaObject::invokeMethod(here_.get(), [this, id, text] {
            if (Entry* entry = find(id); entry && entry->job.state == State::Running) {
                entry->job.message = text;
            }
        }, Qt::QueuedConnection);
    };
    events.finished = [this] { QMetaObject::invokeMethod(here_.get(), [this] { finished(); }, Qt::QueuedConnection); };
    pipeline_ = makeVideoExport(std::move(*std::exchange(waiting->request, nullptr)), waiting->job.path, std::move(events));
    waiting->job.state = pipeline_ ? State::Running : State::Failed;
    if (!pipeline_) {
        waiting->job.message = QCoreApplication::translate("RenderJobs", "There are no timeline frames to export.");
        const Job job = waiting->job;
        changed_(job);
        QTimer::singleShot(0, here_.get(), [this] { next(); });
        return;
    }
    running_ = id;
    const Job job = waiting->job;
    pipeline_->start();
    changed_(job);
}

void RenderJobs::finished() {
    Entry* entry = find(std::exchange(running_, 0));
    const ExportPipeline::Result result = pipeline_->result();
    const qint64 frames = pipeline_->encodedFrames();
    pipeline_.reset();
    if (entry) {
        entry->job.frames = frames;
        entry->job.state = result.cancelled ? State::Cancelled : result.succeeded ? State::Done : State::Failed;
        entry->job.message = result.error;
        const Job job = entry->job;
        changed_(job);
    }
    next();
}
