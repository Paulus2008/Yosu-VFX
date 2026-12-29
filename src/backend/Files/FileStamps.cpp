#include "FileStamps.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimeZone>

#include <vector>

namespace {

constexpr auto Pause = std::chrono::milliseconds(500);
constexpr auto Forgotten = std::chrono::seconds(10); // not asked for: no longer looked at

void addFile(Hasher64* hasher, const QFileInfo& file) {
    hasher->add(static_cast<std::int64_t>(file.size()));
    hasher->add(static_cast<std::int64_t>(file.lastModified(QTimeZone::UTC).toMSecsSinceEpoch()));
}

} // namespace

FileStamps& FileStamps::shared() {
    static FileStamps stamps;
    return stamps;
}

FileStamps::~FileStamps() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

QString FileStamps::sequenceOf(const QString& path) {
    static const QRegularExpression numbered(QStringLiteral("^(.*?)(\\d+)(\\.[^./\\\\]+)$"));
    const QRegularExpressionMatch match = numbered.match(path);
    // "smoke_v2.vdb" is a version, not a second frame.
    if (!match.hasMatch() || match.capturedLength(2) > 9 || match.captured(1).endsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        return path;
    }
    return match.captured(1) + QLatin1String("%0") + QString::number(match.capturedLength(2)) + QLatin1Char('d') + match.captured(3);
}

std::uint64_t FileStamps::measure(const QString& path) {
    Hasher64 hasher;
    static const QRegularExpression pattern(QStringLiteral("%0?\\d*d"));
    const QFileInfo info(path);
    const QRegularExpressionMatch number = pattern.match(info.fileName());
    if (number.hasMatch()) {
        const QString mask = info.fileName().left(number.capturedStart()) + QLatin1Char('*') + info.fileName().mid(number.capturedEnd());
        const QFileInfoList files = info.dir().entryInfoList({mask}, QDir::Files, QDir::Name);
        for (const QFileInfo& file : files) {
            const std::string name = file.fileName().toStdString();
            hasher.addString(name);
            addFile(&hasher, file);
        }
        return hasher.value();
    }
    if (!info.exists()) {
        return 1;
    }
    addFile(&hasher, info);
    if (info.suffix().compare(QLatin1String("gltf"), Qt::CaseInsensitive) == 0) { // its numbers lie beside it
        const QFileInfoList buffers = info.dir().entryInfoList({QStringLiteral("*.bin")}, QDir::Files, QDir::Name);
        for (const QFileInfo& file : buffers) {
            addFile(&hasher, file);
        }
    }
    return hasher.value();
}

std::uint64_t FileStamps::of(const QString& path) {
    if (path.isEmpty()) {
        return 0;
    }
    const std::string key = path.toStdString();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (const auto known = entries_.find(key); known != entries_.end()) {
            known->second.asked = Clock::now();
            return known->second.stamp;
        }
    }
    const std::uint64_t stamp = measure(path); // a slow drive holds nobody else up
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto [entry, isNew] = entries_.try_emplace(key, Entry{stamp, Clock::now()});
    if (!worker_.joinable() && !stopping_) {
        worker_ = std::thread([this] { work(); });
    }
    wake_.notify_one();
    return entry->second.stamp;
}

void FileStamps::look(Clock::time_point since) {
    std::vector<std::string> paths;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (auto entry = entries_.begin(); entry != entries_.end();) {
            if (entry->second.asked < since) {
                entry = entries_.erase(entry);
            } else {
                paths.push_back(entry->first);
                ++entry;
            }
        }
    }
    for (const std::string& path : paths) {
        const std::uint64_t stamp = measure(QString::fromStdString(path));
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto entry = entries_.find(path);
        if (entry != entries_.end() && entry->second.stamp != stamp) {
            entry->second.stamp = stamp;
            ++revision_;
        }
    }
}

void FileStamps::refresh() { look(Clock::time_point::min()); }

void FileStamps::work() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        wake_.wait(lock, [this] { return stopping_ || !entries_.empty(); });
        if (wake_.wait_for(lock, Pause, [this] { return stopping_; })) {
            return;
        }
        lock.unlock();
        look(Clock::now() - Forgotten);
        lock.lock();
    }
}
