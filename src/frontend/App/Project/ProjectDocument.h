#pragma once

#include "App/Media/MediaIdentity.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

struct ProjectMediaEntry {
    QString filePath;
    QString type; // "image", "video" or "audio"
    MediaIdentity identity;
};

struct ProjectTimeline {
    QString name; // empty in projects saved before there could be several
    QJsonArray clips;
    QJsonObject editing; // both: TimelineJson
    // Format (resolution, bit depth, color management); empty in projects
    // saved before it existed. See TimelineSettings::fromJson.
    QJsonObject settings;
    // Effects and audio mix (TimelineProcessing::fromJson); empty in older projects.
    QJsonObject processing;
};

// The project file: only its form, no program state. Any thread.
//
// The parts of the open timeline lie at the top (version 1), where every
// earlier program finds them. The others are in "timelines", which holds only
// the name at the place of the open one ("open"), and "multicams" has the
// groups: an earlier program opens the project with its open timeline (and
// drops the rest if it saves it). Version 2, written for a short time, had all
// of them in "timelines"; it is still read.
class ProjectDocument final {
public:
    QString name;
    QVector<ProjectMediaEntry> media;
    QVector<ProjectTimeline> timelines{ProjectTimeline()}; // never empty
    int open = 0;
    QJsonArray multicams; // MulticamGroups
    // 3D defaults of the project (Scene3DSettings::fromJson); empty in older projects.
    QJsonObject scene3d;
    // After load(): media the clips know by the place where the project was
    // saved, and where they are now that its folder has moved.
    QHash<QString, QString> moved;

    ProjectTimeline& current() { return timelines[open]; }
    const ProjectTimeline& current() const { return timelines[open]; }

    static bool load(const QString& filePath, ProjectDocument* document,
                     QString* errorMessage = nullptr);
    bool save(const QString& filePath, QString* errorMessage = nullptr) const;

    // Yosu VFX projects: "*.yosuvfx", format "yosuvfx-project". Projects of
    // the former name ("*.fxstudio", "fxstudio-project") still open; saving
    // writes the current format.
    static QString fileExtension();        // "yosuvfx"
    static QString fileDialogFilter();     // for open and save dialogs
    static bool isProjectPath(const QString& path); // either extension
    // `path` with the project extension appended unless it has one.
    static QString withProjectExtension(const QString& path);
};
