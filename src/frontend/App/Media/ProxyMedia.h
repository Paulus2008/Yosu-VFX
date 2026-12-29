#pragma once

#include "backend/Proxy/ProxyTranscoder.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include <atomic>
#include <functional>

// The proxies of the project's media: which exist, whether they are used, and
// the background job that makes them (one file after the other, low priority).
//
// Clips, bin and project always name the original; only the decoders of the
// viewer ask decodePath(). Export and analyses never do. GUI thread.
class ProxyMedia final : public QObject {
public:
    struct Handlers {
        // Another file may be decoded now: a proxy appeared or the switch
        // was turned.
        std::function<void()> changed;
        // File being made, its share done, files after it; empty name = idle.
        std::function<void(const QString&, double, int)> progress;
        std::function<void(const QString&)> failed;
    };

    explicit ProxyMedia(Handlers handlers, QObject* parent = nullptr);
    ~ProxyMedia() override;

    // Media of the project; looks for an existing proxy.
    void add(const QString& original);
    void remove(const QString& original);
    void clear();

    bool isEnabled() const noexcept { return enabled_; }
    void setEnabled(bool enabled);
    bool hasProxy(const QString& original) const { return ready_.contains(original); }
    // At least one picture of the project comes from a proxy.
    bool inUse() const { return enabled_ && !ready_.isEmpty(); }
    // The file to decode for `original`.
    QString decodePath(const QString& original) const;

    // Queues the files that have no current proxy.
    void generate(const QStringList& originals, ProxyCodec codec);
    void cancel();
    bool isGenerating() const noexcept { return running_; }

private:
    struct Job {
        QString original;
        ProxyCodec codec = ProxyCodec::ProRes422Proxy;
    };

    void startNext();
    void finish(const QString& original, bool written, const QString& error);

    Handlers handlers_;
    QSet<QString> media_;
    QSet<QString> ready_;
    QList<Job> queue_;
    QThreadPool worker_;
    std::atomic<bool> cancelled_{false};
    bool running_ = false;
    bool enabled_ = false;
};
