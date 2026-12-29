#include "ProjectSnapshot.h"

#include "App/Multicam/MulticamGroup.h"

ProjectDocument ProjectSnapshot::toDocument(const QString& name) const {
    ProjectDocument document;
    document.name = name;
    document.media = media;
    document.timelines.clear();
    for (const Timeline& each : timelines) {
        document.timelines.append({each.name, TimelineJson::clips(each.record->model),
                                   TimelineJson::editing(each.record->model, each.record->targets), each.record->settings.toJson(),
                                   each.record->processing.toJson()});
    }
    document.open = open;
    document.multicams = multicams;
    document.scene3d = scene3d.toJson();
    return document;
}

std::optional<ProjectSnapshot> ProjectSnapshot::read(const ProjectDocument& document, QString* error) {
    ProjectSnapshot project;
    project.media = document.media;
    project.open = document.open;
    MulticamGroups groups = MulticamGroups::fromJson(document.multicams);
    groups.replaceMedia(document.moved);
    project.multicams = groups.toJson();
    project.scene3d = Scene3DSettings::fromJson(document.scene3d);
    for (const ProjectTimeline& timeline : document.timelines) {
        auto record = std::make_shared<TimelineRecord>();
        record->settings = TimelineSettings::fromJson(timeline.settings);
        record->processing = TimelineProcessing::fromJson(timeline.processing);
        // Clip positions in the file are frames of the timeline's own rate.
        if (!TimelineJson::read(timeline.clips, timeline.editing, record->settings.frameRate, &record->model, &record->targets, error)) {
            return std::nullopt;
        }
        record->withoutSound = !timeline.clips.isEmpty() && !timeline.editing.contains(QStringLiteral("tracks"));
        if (!document.moved.isEmpty()) {
            record->model.replaceSources(document.moved);
            record->processing.effects.replaceMedia(document.moved);
        }
        project.timelines.push_back({timeline.name, std::move(record)});
    }
    return project;
}
