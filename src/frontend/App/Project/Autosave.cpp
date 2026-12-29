#include "Autosave.h"

#include <QFileInfo>
#include <QMetaObject>

#include <utility>

namespace {
constexpr int BusyRetryMs = 1000;
}

Autosave::Autosave(const QString& root, Host host, QObject* parent)
    : QObject(parent), root_(root), host_(std::move(host)), store_(root) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] { saveNow(); });
    setMinutes(1);
    thread_ = std::thread([this] { run(); });
}

Autosave::~Autosave() {
    {
        const std::lock_guard lock(mutex_);
        next_.reset();
        settle_ = true;
        ending_ = true;
    }
    wake_.notify_one();
    thread_.join();
}

void Autosave::setMinutes(int minutes) { setIntervalMs(minutes * 60 * 1000); }

void Autosave::setIntervalMs(int milliseconds) {
    timer_.setInterval(milliseconds);
    if (milliseconds == 0) {
        timer_.stop();
    }
}

void Autosave::changed() {
    if (!timer_.isActive() && timer_.interval() > 0) {
        timer_.start(timer_.interval());
    }
}

void Autosave::settled() {
    timer_.stop();
    {
        const std::lock_guard lock(mutex_);
        next_.reset();
        settle_ = true;
    }
    wake_.notify_one();
}

void Autosave::saveNow() {
    if (host_.busy()) {
        QTimer::singleShot(BusyRetryMs, &timer_, [this] {
            if (!timer_.isActive()) {
                saveNow();
            }
        });
        return;
    }
    Job job{host_.snapshot(), host_.project()};
    {
        const std::lock_guard lock(mutex_);
        next_ = std::move(job);
    }
    wake_.notify_one();
}

void Autosave::finish() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return !next_ && !settle_ && !working_; });
}

void Autosave::run() {
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return next_ || settle_ || ending_; });
        if (std::exchange(settle_, false)) {
            working_ = true;
            lock.unlock();
            store_.settle();
            lock.lock();
            working_ = false;
        }
        if (next_) {
            const Job job = std::move(*next_);
            next_.reset();
            working_ = true;
            lock.unlock();
            QString error;
            const QString name = job.project.isEmpty() ? QString() : QFileInfo(job.project).completeBaseName();
            if (!store_.write(job.state.toDocument(name), job.project, &error)) {
                QMetaObject::invokeMethod(this, [this, error] { host_.failed(error); }, Qt::QueuedConnection);
            }
            lock.lock();
            working_ = false;
        }
        idle_.notify_all();
        if (ending_ && !next_ && !settle_) {
            return;
        }
    }
}
