#include "ProjectDocument.h"

#include "backend/Audio/Library/SoundCatalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

#include <utility>

namespace {

constexpr int WrittenVersion = 1;
constexpr int ListVersion = 2; // no parts at the top
const QString ProjectFormatName = QStringLiteral("yosuvfx-project");
const QString LegacyProjectFormatName = QStringLiteral("fxstudio-project"); // former name, read only
const QString LegacyFileExtension = QStringLiteral("fxstudio");

// Relative to the project if the file lies below its folder, so the folder can
// be moved as a whole; else absolute.
QString storagePath(const QDir& projectDirectory, const QString& mediaPath) {
    const QString absolute = QDir::cleanPath(QDir::isAbsolutePath(mediaPath) ? mediaPath : QDir::current().absoluteFilePath(mediaPath));
    const QString relative = QDir::cleanPath(projectDirectory.relativeFilePath(absolute));
    return relative == QStringLiteral("..") || relative.startsWith(QStringLiteral("../")) || QDir::isAbsolutePath(relative)
               ? absolute
               : relative;
}

// Where a file of the project is now. "source" is the place it had when the
// project was saved, as the clips know it.
QString resolvedPath(const QDir& projectDirectory, const QString& stored, const QString& source) {
    if (QDir::isAbsolutePath(stored)) {
        // A sound of the library: from where this program has it.
        const QString sound = QFileInfo::exists(stored) ? QString() : installedSound(stored);
        return sound.isEmpty() ? QDir::cleanPath(stored) : sound;
    }
    const QString beside = QDir::cleanPath(projectDirectory.absoluteFilePath(stored));
    // Only the project file was moved: its media are where they were.
    return source.isEmpty() || source == beside || QFileInfo::exists(beside) || !QFileInfo::exists(source) ? beside : source;
}

bool setError(QString* errorMessage, const QString& message) {
    if (errorMessage) {
        *errorMessage = message;
    }
    return false;
}

bool isMediaType(const QString& type) {
    return type == QStringLiteral("image") || type == QStringLiteral("video") || type == QStringLiteral("audio");
}

ProjectTimeline timelineOf(const QJsonObject& object, const QString& nameKey) {
    return {object.value(nameKey).toString(), object.value(QStringLiteral("clips")).toArray(),
            object.value(QStringLiteral("editing")).toObject(), object.value(QStringLiteral("timeline")).toObject(),
            object.value(QStringLiteral("processing")).toObject()};
}

void insertTimeline(QJsonObject* object, const ProjectTimeline& timeline, const QString& nameKey) {
    if (!timeline.name.isEmpty()) {
        object->insert(nameKey, timeline.name);
    }
    object->insert(QStringLiteral("clips"), timeline.clips);
    for (const auto& [key, part] : {std::pair{QStringLiteral("editing"), timeline.editing}, std::pair{QStringLiteral("timeline"), timeline.settings},
                                    std::pair{QStringLiteral("processing"), timeline.processing}}) {
        if (!part.isEmpty()) {
            object->insert(key, part);
        }
    }
}

// Projects saved before "source": the folder they lay in, from a clip whose
// file is one of the media under another folder.
QString formerFolder(const QVector<ProjectTimeline>& timelines, const QHash<QString, QString>& relativeByResolved) {
    for (const ProjectTimeline& timeline : timelines) {
        QString last;
        for (const QJsonValue& clip : timeline.clips) {
            const QString source = clip.toObject().value(QStringLiteral("source")).toString();
            if (source == last || relativeByResolved.contains(source)) {
                last = source;
                continue;
            }
            last = source;
            for (const QString& relative : relativeByResolved) {
                if (!relative.isEmpty() && source.endsWith(QLatin1Char('/') + relative)) {
                    return source.left(source.size() - relative.size());
                }
            }
        }
    }
    return {};
}

} // namespace

bool ProjectDocument::load(const QString& filePath, ProjectDocument* document,
                           QString* errorMessage) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return setError(errorMessage, file.errorString());
    }

    QJsonParseError parseError;
    const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
        return setError(errorMessage, parseError.errorString());
    }

    const QJsonObject root = json.object();
    const QString format = root.value(QStringLiteral("format")).toString();
    if (format != ProjectFormatName && format != LegacyProjectFormatName) {
        return setError(errorMessage, QStringLiteral("Unsupported Yosu VFX project format."));
    }
    const int version = root.value(QStringLiteral("version")).toInt(-1);
    if (version > ListVersion) {
        return setError(errorMessage, QStringLiteral("The project was saved by a newer version of Yosu VFX."));
    }
    const QJsonValue mediaValue = root.value(QStringLiteral("media"));
    const QJsonArray timelineList = root.value(QStringLiteral("timelines")).toArray();
    const bool atTop = version == WrittenVersion;
    if (version < WrittenVersion || !mediaValue.isArray() || (atTop ? !root.value(QStringLiteral("clips")).isArray() : timelineList.isEmpty())) {
        return setError(errorMessage, QStringLiteral("Project media or clips data is invalid."));
    }

    ProjectDocument loaded;
    loaded.name = root.value(QStringLiteral("name")).toString();
    loaded.scene3d = root.value(QStringLiteral("scene3d")).toObject();
    loaded.multicams = root.value(QStringLiteral("multicams")).toArray();
    if (timelineList.isEmpty()) {
        loaded.timelines = {timelineOf(root, QStringLiteral("timelineName"))};
    } else {
        loaded.timelines.clear();
        loaded.open = qBound(0, root.value(QStringLiteral("open")).toInt(), static_cast<int>(timelineList.size()) - 1);
        for (const QJsonValue& value : timelineList) {
            const bool here = atTop && loaded.timelines.size() == loaded.open;
            if (!here && !value.toObject().value(QStringLiteral("clips")).isArray()) {
                return setError(errorMessage, QStringLiteral("Project contains an invalid timeline."));
            }
            loaded.timelines.append(here ? timelineOf(root, QStringLiteral("timelineName")) : timelineOf(value.toObject(), QStringLiteral("name")));
        }
    }

    const QDir directory(QFileInfo(filePath).absolutePath());
    QHash<QString, QString> relativeByResolved;
    bool statesSources = false;
    for (const QJsonValue& value : mediaValue.toArray()) {
        if (!value.isObject()) {
            return setError(errorMessage, QStringLiteral("Project contains an invalid media entry."));
        }
        const QJsonObject mediaObject = value.toObject();
        const QString path = mediaObject.value(QStringLiteral("path")).toString();
        const QString type = mediaObject.value(QStringLiteral("type")).toString();
        if (path.isEmpty() || !isMediaType(type)) {
            return setError(errorMessage, QStringLiteral("Project contains unsupported media data."));
        }
        const QString source = mediaObject.value(QStringLiteral("source")).toString();
        const QString resolved = resolvedPath(directory, path, source);
        loaded.media.append({resolved, type, MediaIdentity::fromJson(mediaObject)});
        relativeByResolved.insert(resolved, QDir::isAbsolutePath(path) ? QString() : path);
        statesSources = statesSources || !source.isEmpty();
        if (!source.isEmpty() && source != resolved) {
            loaded.moved.insert(source, resolved);
        }
    }
    if (!statesSources) {
        if (const QString former = formerFolder(loaded.timelines, relativeByResolved); !former.isEmpty()) {
            for (auto each = relativeByResolved.cbegin(); each != relativeByResolved.cend(); ++each) {
                if (!each.value().isEmpty() && former + each.value() != each.key()) {
                    loaded.moved.insert(former + each.value(), each.key());
                }
            }
        }
    }

    *document = std::move(loaded);
    return true;
}

bool ProjectDocument::save(const QString& filePath, QString* errorMessage) const {
    QJsonObject root;
    root.insert(QStringLiteral("format"), ProjectFormatName);
    root.insert(QStringLiteral("version"), WrittenVersion);
    root.insert(QStringLiteral("name"), name);

    const QDir directory(QFileInfo(filePath).absolutePath());
    QJsonArray mediaArray;
    for (const ProjectMediaEntry& entry : media) {
        if (entry.filePath.isEmpty() || !isMediaType(entry.type)) {
            return setError(errorMessage, QStringLiteral("Cannot save invalid project media."));
        }
        QJsonObject mediaObject = entry.identity.toJson();
        const QString stored = storagePath(directory, entry.filePath);
        mediaObject.insert(QStringLiteral("path"), stored);
        if (stored != entry.filePath) {
            mediaObject.insert(QStringLiteral("source"), entry.filePath);
        }
        mediaObject.insert(QStringLiteral("type"), entry.type);
        mediaArray.append(mediaObject);
    }
    root.insert(QStringLiteral("media"), mediaArray);
    insertTimeline(&root, current(), QStringLiteral("timelineName"));
    if (timelines.size() > 1) {
        QJsonArray list;
        for (int index = 0; index < timelines.size(); ++index) {
            QJsonObject object{{QStringLiteral("name"), timelines[index].name}};
            if (index != open) {
                insertTimeline(&object, timelines[index], QStringLiteral("name"));
            }
            list.append(object);
        }
        root.insert(QStringLiteral("timelines"), list);
        root.insert(QStringLiteral("open"), open);
    }
    if (!multicams.isEmpty()) {
        root.insert(QStringLiteral("multicams"), multicams);
    }
    if (!scene3d.isEmpty()) {
        root.insert(QStringLiteral("scene3d"), scene3d);
    }

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        return setError(errorMessage, file.errorString());
    }
    const QByteArray contents =
        QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(contents) != contents.size()) {
        return setError(errorMessage, file.errorString());
    }
    if (!file.commit()) {
        return setError(errorMessage, file.errorString());
    }
    return true;
}

QString ProjectDocument::fileExtension() { return QStringLiteral("yosuvfx"); }

QString ProjectDocument::fileDialogFilter() {
    return QCoreApplication::translate("ProjectDocument",
                                       "Yosu VFX Project (*.%1 *.%2);;All files (*)")
        .arg(fileExtension(), LegacyFileExtension);
}

bool ProjectDocument::isProjectPath(const QString& path) {
    const QString suffix = QFileInfo(path).suffix();
    return suffix.compare(fileExtension(), Qt::CaseInsensitive) == 0 ||
           suffix.compare(LegacyFileExtension, Qt::CaseInsensitive) == 0;
}

QString ProjectDocument::withProjectExtension(const QString& path) {
    const QFileInfo info(path);
    if (info.suffix().compare(fileExtension(), Qt::CaseInsensitive) == 0) {
        return path;
    }
    // "Name.fxstudio" (Save As over an old project) becomes "Name.yosuvfx".
    const QString base = info.suffix().compare(LegacyFileExtension, Qt::CaseInsensitive) == 0
                             ? path.left(path.size() - LegacyFileExtension.size() - 1)
                             : path;
    return base + QLatin1Char('.') + fileExtension();
}
