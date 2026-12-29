#include "AutosaveStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace {

const QString TimeFormat = QStringLiteral("yyyy-MM-dd_HH-mm-ss-zzz");

// Readable, and one of its own for projects of the same name.
QString projectFolder(const QString& root, const QString& project) {
    const QFileInfo file(project);
    const QByteArray place = QDir::cleanPath(file.absoluteFilePath()).toLower().toUtf8();
    const QString mark = QString::fromLatin1(QCryptographicHash::hash(place, QCryptographicHash::Sha1).toHex().left(10));
    return root + QStringLiteral("/versions/") + file.completeBaseName().left(60) + QLatin1Char('-') + mark;
}

std::vector<AutosaveStore::Version> versionsIn(const QString& folder) {
    std::vector<AutosaveStore::Version> found;
    const QFileInfoList files = QDir(folder).entryInfoList({QStringLiteral("*.") + ProjectDocument::fileExtension()}, QDir::Files, QDir::Name | QDir::Reversed);
    for (const QFileInfo& file : files) { // the names are times
        found.push_back({file.filePath(), QDateTime::fromString(file.completeBaseName(), TimeFormat), file.size()});
    }
    return found;
}

QString lockOf(const QString& session) { return session.chopped(5) + QStringLiteral(".lock"); }

} // namespace

AutosaveStore::AutosaveStore(const QString& root)
    : root_(QDir::cleanPath(root)),
      session_(root_ + QStringLiteral("/sessions/") + QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".json")),
      lock_(lockOf(session_)) {
    QDir().mkpath(root_ + QStringLiteral("/sessions"));
    lock_.setStaleLockTime(0); // free when its program has ended, never by age
    lock_.tryLock(0);
}

QString AutosaveStore::defaultRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/Autosave");
}

QString AutosaveStore::folderOf(const QString& project) const {
    return project.isEmpty() ? root_ + QStringLiteral("/versions/Untitled-") + QFileInfo(session_).completeBaseName()
                             : projectFolder(root_, project);
}

bool AutosaveStore::write(const ProjectDocument& document, const QString& project, QString* error) {
    const QString folder = folderOf(project);
    if (!QDir().mkpath(folder)) {
        *error = QStringLiteral("%1 cannot be created.").arg(QDir::toNativeSeparators(folder));
        return false;
    }
    const QString path = folder + QLatin1Char('/') + QDateTime::currentDateTime().toString(TimeFormat) + QLatin1Char('.') + ProjectDocument::fileExtension();
    if (!document.save(path, error)) {
        return false;
    }
    if (project.isEmpty()) {
        unsaved_ = folder;
    }
    // Only now the session points to it: a crash in between leaves the last one.
    QSaveFile session(session_);
    const QByteArray state = QJsonDocument(QJsonObject{{QStringLiteral("project"), project}, {QStringLiteral("version"), path}}).toJson(QJsonDocument::Compact);
    if (!session.open(QIODevice::WriteOnly) || session.write(state) != state.size() || !session.commit()) {
        *error = session.errorString();
        return false;
    }
    qint64 bytes = 0;
    int kept = 0;
    for (const Version& version : versionsIn(folder)) {
        bytes += version.bytes;
        if (++kept > KeptVersions || (bytes > KeptBytes && kept > 1)) {
            QFile::remove(version.path);
        }
    }
    return true;
}

void AutosaveStore::settle() {
    QFile::remove(session_);
    if (!unsaved_.isEmpty()) {
        QDir(unsaved_).removeRecursively();
        unsaved_.clear();
    }
}

std::vector<AutosaveStore::Version> AutosaveStore::versions(const QString& root, const QString& project) {
    return project.isEmpty() ? std::vector<Version>() : versionsIn(projectFolder(QDir::cleanPath(root), project));
}

std::vector<AutosaveStore::Recoverable> AutosaveStore::recoverable(const QString& root) {
    std::vector<Recoverable> found;
    const QFileInfoList sessions = QDir(root + QStringLiteral("/sessions")).entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo& file : sessions) {
        QLockFile lock(lockOf(file.filePath()));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) {
            continue; // its program is running
        }
        QFile session(file.filePath());
        if (!session.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QJsonObject state = QJsonDocument::fromJson(session.readAll()).object();
        const QFileInfo version(state.value(QStringLiteral("version")).toString());
        if (version.isFile()) {
            found.push_back({file.filePath(), state.value(QStringLiteral("project")).toString(), {version.filePath(), version.lastModified(), version.size()}});
        }
    }
    // Programs that were killed without edits left only their lock: whoever
    // gets it removes it.
    for (const QFileInfo& file : QDir(root + QStringLiteral("/sessions")).entryInfoList({QStringLiteral("*.lock")}, QDir::Files)) {
        QLockFile lock(file.filePath());
        lock.setStaleLockTime(0);
        lock.tryLock(0);
    }
    std::sort(found.begin(), found.end(), [](const Recoverable& a, const Recoverable& b) { return a.version.time > b.version.time; });
    return found;
}

void AutosaveStore::forget(const Recoverable& session) {
    QFile::remove(session.session);
    if (session.project.isEmpty()) {
        QDir(QFileInfo(session.version.path).path()).removeRecursively();
    }
}
