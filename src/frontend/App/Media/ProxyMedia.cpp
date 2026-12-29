#include "ProxyMedia.h"

#include "backend/Proxy/ProxyFile.h"

#include <QElapsedTimer>
#include <QFileInfo>

#include <algorithm>
#include <utility>

namespace {

constexpr qint64 ProgressIntervalMs = 150;

} // namespace

ProxyMedia::ProxyMedia(Handlers handlers, QObject* parent) : QObject(parent), handlers_(std::move(handlers)) {
    worker_.setMaxThreadCount(1);
    worker_.setThreadPriority(QThread::LowPriority);
}

ProxyMedia::~ProxyMedia() {
    cancelled_ = true;
    worker_.waitForDone();
}

void ProxyMedia::add(const QString& original) {
    media_.insert(original);
    if (ProxyFile::isCurrent(original)) {
        const bool added = !ready_.contains(original);
        ready_.insert(original);
        if (added && enabled_) {
            handlers_.changed();
        }
    } else {
        ready_.remove(original); // the original was replaced
    }
}

void ProxyMedia::remove(const QString& original) {
    media_.remove(original);
    ready_.remove(original);
    queue_.removeIf([&original](const Job& job) { return job.original == original; });
}

void ProxyMedia::clear() {
    media_.clear();
    ready_.clear();
    cancel();
}

void ProxyMedia::setEnabled(bool enabled) {
    if (enabled != enabled_) {
        enabled_ = enabled;
        if (!ready_.isEmpty()) {
            handlers_.changed();
        }
    }
}

QString ProxyMedia::decodePath(const QString& original) const {
    return enabled_ && ready_.contains(original) ? ProxyFile::pathFor(original) : original;
}

void ProxyMedia::generate(const QStringList& originals, ProxyCodec codec) {
    for (const QString& original : originals) {
        const bool queued = std::any_of(queue_.cbegin(), queue_.cend(),
                                        [&original](const Job& job) { return job.original == original; });
        if (media_.contains(original) && !hasProxy(original) && !queued) {
            queue_.append({original, codec});
        }
    }
    startNext();
}

void ProxyMedia::cancel() {
    queue_.clear();
    cancelled_ = true;
}

void ProxyMedia::startNext() {
    if (running_) {
        return;
    }
    if (queue_.isEmpty()) {
        handlers_.progress({}, 0.0, 0);
        return;
    }
    const Job job = queue_.takeFirst();
    running_ = true;
    cancelled_ = false;
    const QString name = QFileInfo(job.original).fileName();
    handlers_.progress(name, 0.0, static_cast<int>(queue_.size()));
    worker_.start([this, job, name] {
        QElapsedTimer reported;
        reported.start();
        QString error;
        const bool written = ProxyTranscoder::run(
            job.original, job.codec,
            [&](double share) {
                if (reported.elapsed() >= ProgressIntervalMs) {
                    reported.restart();
                    QMetaObject::invokeMethod(this, [this, name, share] {
                        if (running_) {
                            handlers_.progress(name, share, static_cast<int>(queue_.size()));
                        }
                    });
                }
                return !cancelled_.load();
            },
            &error);
        QMetaObject::invokeMethod(this, [this, job, written, error] { finish(job.original, written, error); });
    });
}

void ProxyMedia::finish(const QString& original, bool written, const QString& error) {
    running_ = false;
    if (written && media_.contains(original)) {
        ready_.insert(original);
        if (enabled_) {
            handlers_.changed();
        }
    } else if (!written && !error.isEmpty()) {
        handlers_.failed(error);
    }
    startNext();
}
