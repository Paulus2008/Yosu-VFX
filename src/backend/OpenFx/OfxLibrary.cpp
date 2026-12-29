#include "OfxLibrary.h"

#include "Host/OfxInstance.h"
#include "OfxEffect.h"
#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr int StoreVersion = 2;
constexpr int LongestReadMs = 60000;
constexpr const char* ReadOption = "--read-openfx";

QString text(const char* source) { return QCoreApplication::translate("OpenFx", source); }

QString architecture() {
#if defined(_WIN32)
    return QStringLiteral("Win64");
#elif defined(__APPLE__)
    return QStringLiteral("MacOS");
#else
    return QStringLiteral("Linux-x86-64");
#endif
}

// X.ofx.bundle/Contents/<architecture>/X.ofx, or a bare X.ofx.
void collect(const QString& folder, QStringList* files, int depth = 0) {
    if (depth > 6) {
        return; // a link that leads to itself
    }
    const QFileInfoList entries = QDir(folder).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& entry : entries) {
        const QString name = entry.fileName();
        if (entry.isDir() && name.endsWith(QLatin1String(".ofx.bundle"), Qt::CaseInsensitive)) {
            const QString binary = QStringLiteral("%1/Contents/%2/%3").arg(entry.absoluteFilePath(), architecture(), name.chopped(7));
            if (QFileInfo::exists(binary)) {
                files->append(binary);
            }
        } else if (entry.isDir() && !name.startsWith(QLatin1Char('@'))) { // @: switched off, says the standard
            collect(entry.absoluteFilePath(), files, depth + 1);
        } else if (entry.isFile() && name.endsWith(QLatin1String(".ofx"), Qt::CaseInsensitive)) {
            files->append(entry.absoluteFilePath());
        }
    }
}

std::vector<OfxPluginInfo> pluginsOf(const QJsonArray& json) {
    std::vector<OfxPluginInfo> plugins;
    for (const QJsonValue& value : json) {
        plugins.push_back(OfxPluginInfo::fromJson(value.toObject()));
    }
    return plugins;
}

QJsonArray jsonOf(const std::vector<OfxPluginInfo>& plugins) {
    QJsonArray json;
    for (const OfxPluginInfo& plugin : plugins) {
        json.append(plugin.toJson());
    }
    return json;
}

void publish(const std::vector<OfxLibrary::Binary>& binaries) {
    std::vector<OfxPluginInfo> all;
    for (const OfxLibrary::Binary& binary : binaries) {
        all.insert(all.end(), binary.plugins.begin(), binary.plugins.end());
    }
    // Of the same plugin twice the newer one, else that of the first folder.
    std::stable_sort(all.begin(), all.end(), [](const OfxPluginInfo& a, const OfxPluginInfo& b) { return a.minor > b.minor; });
    std::stable_sort(all.begin(), all.end(), [](const OfxPluginInfo& a, const OfxPluginInfo& b) { return QString::localeAwareCompare(a.label, b.label) < 0; });
    EffectCatalog::publishPlugins(ofxNodes(all));
}

} // namespace

OfxLibrary::OfxLibrary(QObject* parent) : QObject(parent), binaries_(load()) {}

OfxLibrary::~OfxLibrary() {
    if (process_) {
        process_->disconnect(this);
        process_->kill();
        process_->waitForFinished(2000);
    }
}

QStringList OfxLibrary::folders() {
    QStringList folders = qEnvironmentVariable("OFX_PLUGIN_PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
#if defined(_WIN32)
    const QString common = qEnvironmentVariable("CommonProgramFiles");
    folders.append(QDir::fromNativeSeparators(common.isEmpty() ? QStringLiteral("C:/Program Files/Common Files") : common) + QStringLiteral("/OFX/Plugins"));
#elif defined(__APPLE__)
    folders.append(QStringLiteral("/Library/OFX/Plugins"));
#else
    folders.append(QStringLiteral("/usr/OFX/Plugins"));
#endif
    return folders;
}

QString OfxLibrary::storePath() { return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/openfx.json"); }

std::vector<OfxLibrary::Binary> OfxLibrary::load() {
    std::vector<Binary> binaries;
    QFile file(storePath());
    const QJsonObject store = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
    if (store[QStringLiteral("version")].toInt() != StoreVersion) {
        return binaries;
    }
    for (const QJsonValue& value : store[QStringLiteral("binaries")].toArray()) {
        const QJsonObject each = value.toObject();
        binaries.push_back({each[QStringLiteral("file")].toString(), each[QStringLiteral("size")].toInteger(), each[QStringLiteral("modified")].toInteger(),
                            pluginsOf(each[QStringLiteral("plugins")].toArray()), each[QStringLiteral("error")].toString()});
    }
    return binaries;
}

void OfxLibrary::save() const {
    QJsonArray binaries;
    for (const Binary& each : binaries_) {
        binaries.append(QJsonObject{{QStringLiteral("file"), each.file}, {QStringLiteral("size"), each.size}, {QStringLiteral("modified"), each.modified},
                                    {QStringLiteral("plugins"), jsonOf(each.plugins)}, {QStringLiteral("error"), each.error}});
    }
    QDir().mkpath(QFileInfo(storePath()).path());
    QSaveFile file(storePath());
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), StoreVersion}, {QStringLiteral("binaries"), binaries}}).toJson(QJsonDocument::Compact));
        file.commit(); // without it they are read again the next time
    }
}

void OfxLibrary::publishKnown() {
    std::vector<Binary> known = load();
    known.erase(std::remove_if(known.begin(), known.end(), [](const Binary& each) { return !QFileInfo::exists(each.file); }), known.end());
    publish(known);
}

std::optional<int> OfxLibrary::readIfAsked(int argc, char* argv[]) {
#ifdef _WIN32
    // A library that lacks another one is an error to report, not a window that waits for a click.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
    if (argc != 4 || std::strcmp(argv[1], ReadOption) != 0) {
        return std::nullopt;
    }
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX); // it dies in silence
#endif
    const QCoreApplication application(argc, argv);
    const QStringList arguments = QCoreApplication::arguments();
    QString error;
    const std::vector<OfxPluginInfo> plugins = describeOfxBinary(arguments[2], &error);
    QFile file(arguments[3]);
    const QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("plugins"), jsonOf(plugins)}, {QStringLiteral("error"), error}}).toJson(QJsonDocument::Compact);
    const bool written = file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.flush();
    file.close();
    // Not through the end of the libraries: some crash there, and all is said.
    std::_Exit(written ? 0 : 1);
}

void OfxLibrary::scan(bool again) {
    if (process_) {
        return;
    }
    QStringList files;
    for (const QString& folder : folders()) {
        collect(folder, &files);
    }
    files.removeDuplicates();
    std::vector<Binary> kept;
    waiting_.clear();
    for (const QString& file : std::as_const(files)) {
        const QFileInfo info(file);
        const qint64 modified = info.lastModified().toMSecsSinceEpoch();
        const auto known = std::find_if(binaries_.begin(), binaries_.end(), [&](const Binary& each) { return each.file == file; });
        if (!again && known != binaries_.end() && known->size == info.size() && known->modified == modified) {
            kept.push_back(*known);
        } else {
            waiting_.push_back({file, info.size(), modified, {}, {}});
        }
    }
    differs_ = kept.size() != binaries_.size() || !waiting_.empty();
    binaries_ = std::move(kept);
    readNext();
}

void OfxLibrary::readNext() {
    if (waiting_.empty()) {
        if (differs_) {
            save();
            publish(binaries_);
            if (changed_) {
                changed_();
            }
        }
        if (progress_) {
            progress_();
        }
        return;
    }
    const Binary next = std::move(waiting_.back());
    waiting_.pop_back();
    const QString answer = QDir::temp().filePath(QStringLiteral("yosu-openfx-%1.json").arg(QCoreApplication::applicationPid()));
    QFile::remove(answer);
    process_ = std::make_unique<QProcess>();
    process_->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    process_->setStandardOutputFile(QProcess::nullDevice());
    auto* limit = new QTimer(process_.get());
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, process_.get(), [this] { process_->kill(); });
    const auto ended = [this, next, answer, limit](const QString& failure) {
        Binary read = next;
        QFile file(answer);
        if (failure.isEmpty() && file.open(QIODevice::ReadOnly)) {
            const QJsonObject json = QJsonDocument::fromJson(file.readAll()).object();
            read.plugins = pluginsOf(json[QStringLiteral("plugins")].toArray());
            read.error = json[QStringLiteral("error")].toString();
        } else {
            read.error = !limit->isActive() ? text("It did not answer in time.") : failure.isEmpty() ? text("It could not be read.") : failure;
        }
        file.close();
        QFile::remove(answer);
        finish(std::move(read));
    };
    connect(process_.get(), &QProcess::finished, this, [ended](int code, QProcess::ExitStatus status) {
        ended(status == QProcess::NormalExit && code == 0 ? QString() : text("It crashed while it was read."));
    });
    connect(process_.get(), &QProcess::errorOccurred, this, [this, ended](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            ended(process_->errorString());
        }
    });
    limit->start(LongestReadMs);
    process_->start(QCoreApplication::applicationFilePath(), {QLatin1String(ReadOption), next.file, answer});
    if (progress_) {
        progress_();
    }
}

void OfxLibrary::finish(Binary read) {
    binaries_.push_back(std::move(read));
    process_.release()->deleteLater(); // it is calling
    readNext();
}
