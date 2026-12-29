#include "ClipboardData.h"

#include "TimelineJson.h"

#include <QJsonDocument>

#include <algorithm>

namespace {

QByteArray toText(const ClipSet& set) {
    QJsonArray tracks;
    for (const ClipSet::Track& track : set.tracks) {
        tracks.append(QJsonObject{{QStringLiteral("video"), track.type == TimelineTrackType::Video},
                                  {QStringLiteral("position"), track.position}});
    }
    QJsonArray clips;
    for (const TimelineClip& clip : set.clips) {
        clips.append(TimelineJson::fromClip(clip));
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("rate"), QString::fromStdString(set.rate.id())},
                                     {QStringLiteral("tracks"), tracks},
                                     {QStringLiteral("clips"), clips}})
        .toJson(QJsonDocument::Compact);
}

// It comes from outside: what does not fit together is no clip set.
ClipSet fromText(const QByteArray& text) {
    constexpr int MostTracks = 256;
    const QJsonObject root = QJsonDocument::fromJson(text).object();
    ClipSet set;
    set.rate = FrameRate::fromId(root.value(QStringLiteral("rate")).toString().toStdString(), FrameRate(0, 1));
    for (const QJsonValue& value : root.value(QStringLiteral("tracks")).toArray()) {
        const QJsonObject object = value.toObject();
        const ClipSet::Track track{object.value(QStringLiteral("video")).toBool() ? TimelineTrackType::Video : TimelineTrackType::Audio,
                                   std::clamp(object.value(QStringLiteral("position")).toInt(), 0, MostTracks)};
        if (std::any_of(set.tracks.begin(), set.tracks.end(),
                        [&track](const ClipSet::Track& other) { return other.type == track.type && other.position == track.position; })) {
            return {};
        }
        set.tracks.push_back(track);
    }
    for (const QJsonValue& value : root.value(QStringLiteral("clips")).toArray()) {
        std::optional<TimelineClip> clip = TimelineJson::toClip(value.toObject());
        if (!clip || clip->trackId < 0 || clip->trackId >= static_cast<int>(set.tracks.size()) || !set.rate.isValid()) {
            return {};
        }
        set.clips.push_back(std::move(*clip));
    }
    // Two on one place cannot be put anywhere.
    std::vector<const TimelineClip*> sorted;
    for (const TimelineClip& clip : set.clips) {
        sorted.push_back(&clip);
    }
    std::sort(sorted.begin(), sorted.end(), [](const TimelineClip* a, const TimelineClip* b) {
        return a->trackId != b->trackId ? a->trackId < b->trackId : a->startFrame < b->startFrame;
    });
    for (std::size_t index = 1; index < sorted.size(); ++index) {
        if (sorted[index]->trackId == sorted[index - 1]->trackId && sorted[index]->startFrame < sorted[index - 1]->endFrame()) {
            return {};
        }
    }
    return set;
}

} // namespace

ClipSet ClipboardData::read(const QMimeData* data) {
    if (const auto* own = dynamic_cast<const ClipboardData*>(data)) {
        return own->clips_;
    }
    return holdsClips(data) ? fromText(data->data(QLatin1String(MimeType))) : ClipSet();
}

QVariant ClipboardData::retrieveData(const QString& mimeType, QMetaType type) const {
    return hasFormat(mimeType) ? QVariant(toText(clips_)) : QMimeData::retrieveData(mimeType, type);
}
