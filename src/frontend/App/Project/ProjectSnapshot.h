#pragma once

#include "App/Project/ProjectDocument.h"
#include "App/Project/TimelineProcessing.h"
#include "App/Settings/Scene3DSettings.h"
#include "App/Settings/TimelineSettings.h"
#include "App/Timeline/TimelineJson.h"

#include <memory>
#include <optional>
#include <vector>

// What is saved of one timeline. Once made it is never changed, so another
// thread may write it while the window goes on.
struct TimelineRecord {
    TimelineModel model;
    TimelineJson::Targets targets;
    TimelineSettings settings;
    TimelineProcessing processing;
    bool withoutSound = false; // written before the sound had clips of its own
};

// The project at one moment. Taking it copies the clips of the open timeline
// and shares the rest; the slow part, toDocument(), is for a worker.
struct ProjectSnapshot {
    struct Timeline {
        QString name;
        std::shared_ptr<const TimelineRecord> record;
    };

    QVector<ProjectMediaEntry> media;
    std::vector<Timeline> timelines;
    int open = 0;
    QJsonArray multicams;
    Scene3DSettings scene3d;

    ProjectDocument toDocument(const QString& name) const;
    // Media that moved along with the project have their new names. Nothing
    // and a message if a timeline is damaged.
    static std::optional<ProjectSnapshot> read(const ProjectDocument& document, QString* error);
};
