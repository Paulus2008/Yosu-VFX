// Any number of tracks: 64 of each type made, moved, removed, locked and taken
// back; the hot arrays (TimelineLanes) against the clip records after random
// edits; V4 with A4 (TrackPairingResolver), tracks made for a clip as one
// command, files with several sounds; patch, headers and project of the
// timeline; what playhead, snapping, painting and the audio plan cost.

#include "../Support/MediaFixtures.h"
#include "../Support/StartingTracks.h"
#include "../Support/TestCheck.h"

#include "App/Timeline/TimelineHistory.h"
#include "App/Timeline/TimelineModel.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Timeline/Tools/TimelineSnapEngine.h"
#include "App/Timeline/TrackHeaders.h"
#include "App/Timeline/TrackPairing.h"
#include "App/Timeline/VisualRowMap.h"
#include "backend/Audio/Decode/AudioFileDecoder.h"
#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Audio/Spatial/ChannelLayoutDescriptor.h"
#include "backend/Audio/Stream/AudioPeaks.h"

#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMimeData>
#include <QPainter>
#include <QAbstractScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

using fxtest::check;
using fxtest::require;

namespace {

constexpr TimelineTrackType Video = TimelineTrackType::Video;
constexpr TimelineTrackType Audio = TimelineTrackType::Audio;

QString text(const char* message) { return QString::fromUtf8(message); }

int idAt(const TimelineModel& model, TimelineTrackType type, int number) { // V1: 1
    const TimelineTrack* track = model.trackAt(type, number - 1);
    return track ? track->id : -1;
}

const TimelineClip* clipOn(const TimelineModel& model, TimelineTrackType type, int number, int frame = 0) {
    return model.clipAtFrame(frame, idAt(model, type, number));
}

SourceRange movie(int duration, int audioStreams = 1) {
    SourceRange source;
    source.path = "movie.mov";
    source.duration = duration;
    source.audio = audioStreams > 0;
    source.audioStreams = audioStreams;
    return source;
}

bool sameClips(const std::vector<TimelineClip>& a, const std::vector<TimelineClip>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const TimelineClip& x, const TimelineClip& y) {
        return x.id == y.id && x.trackId == y.trackId && x.startFrame == y.startFrame &&
               x.durationFrames == y.durationFrames && x.sourceStartFrame == y.sourceStartFrame &&
               x.linkGroupId == y.linkGroupId && x.audioStream == y.audioStream && x.disabled == y.disabled;
    });
}

// Every question to the lanes, answered from the records.
void requireLanes(const TimelineModel& model, std::mt19937& random) {
    const TimelineLanes& lanes = model.lanes();
    require(lanes.slotCount() == static_cast<int>(model.clips().size()) &&
                lanes.lanes().size() == model.tracks().size() &&
                lanes.videoLaneCount() == model.trackCount(Video),
            text("Lanes and records have other sizes."));
    bool solo = false;
    for (const TimelineTrack& track : model.tracks()) {
        solo = solo || (track.type == Video && track.solo);
    }
    const int length = model.totalFrames();
    for (std::size_t index = 0; index < model.tracks().size(); ++index) {
        const TimelineTrack& track = model.tracks()[index];
        const TimelineLanes::Lane& lane = lanes.lanes()[index];
        require(lane.trackId == track.id && lanes.laneOf(track.id) == &lane && lane.video == (track.type == Video),
                text("A lane is not that of its track."));
        const bool hidden = track.type == Video && (track.muted || (solo && !track.solo));
        require(((lane.flags & TimelineLanes::Hidden) != 0) == hidden &&
                    ((lane.flags & TimelineLanes::Locked) != 0) == track.locked,
                text("Flags of a lane"));
        int previous = 0;
        for (int slot = lane.begin(); slot < lane.end(); ++slot) {
            const TimelineClip& clip = model.clips()[static_cast<std::size_t>(lanes.clipIndex(slot))];
            require(clip.trackId == track.id && clip.startFrame == lanes.start(slot) && clip.endFrame() == lanes.end(slot) &&
                        clip.linkGroupId == lanes.link(slot) && lanes.start(slot) >= previous &&
                        ((lanes.flags(slot) & TimelineLanes::Disabled) != 0) == clip.disabled,
                    text("A slot is not its clip."));
            previous = lanes.end(slot);
        }
        const int frame = static_cast<int>(random() % static_cast<unsigned>(length + 5));
        const TimelineClip* expected = nullptr;
        for (const TimelineClip& clip : model.clips()) {
            if (clip.trackId == track.id && frame >= clip.startFrame && frame < clip.endFrame()) {
                expected = &clip;
            }
        }
        require(model.clipAtFrame(frame, track.id) == expected, text("The clip at a frame"));
    }
    const int frame = static_cast<int>(random() % static_cast<unsigned>(length + 5));
    const TimelineClip* top = nullptr;
    for (const TimelineTrack& track : model.tracks()) {
        for (const TimelineClip& clip : model.clips()) {
            if (!top && track.type == Video && !track.muted && (!solo || track.solo) && clip.trackId == track.id &&
                !clip.disabled && frame >= clip.startFrame && frame < clip.endFrame()) {
                top = &clip;
            }
        }
    }
    require(model.topVideoClipAt(frame) == top && model.layersAt(frame).primary == top, text("The shown clip"));
}

// --- Tracks ---------------------------------------------------------------------------

void testManyTracks() {
    TimelineModel model;
    TimelineHistory history;
    auto mix = std::make_shared<const AudioMix>();
    std::int64_t now = 0;
    const auto record = [&] { return history.record(model, mix, {QStringLiteral("Edit"), false, now += 5000}); };
    std::vector<std::pair<TimelineTracks, std::vector<TimelineClip>>> states{{model.tracks(), model.clips()}};
    const auto step = [&](bool changed) {
        require(changed && record(), text("The edit did nothing."));
        states.emplace_back(model.tracks(), model.clips());
    };

    for (int track = 4; track < 64; ++track) {
        step(model.addTrack(Video) > 0 && model.addTrack(Audio) > 0);
    }
    require(model.trackCount(Video) == 64 && model.trackCount(Audio) == 64, text("64 of each"));
    std::vector<int> ids;
    for (const TimelineTrack& track : model.tracks()) {
        ids.push_back(track.id);
        require(track.name == (track.type == Video ? "V" : "A") + std::to_string(model.trackPosition(track.id) + 1),
                text("A track is named after its place."));
    }
    std::sort(ids.begin(), ids.end());
    require(std::adjacent_find(ids.begin(), ids.end()) == ids.end(), text("Every track has an id of its own."));

    for (int number = 1; number <= 64; ++number) {
        step(model.placeSource(SourceEdit::Overwrite, movie(50), {number - 1, number - 1}, number * 10).problem ==
             EditProblem::None);
    }
    const int upper = idAt(model, Video, 2);
    step(model.moveTrack(upper, 40));
    require(model.trackPosition(upper) == 40 && model.clipAtFrame(20, upper), text("A track moves with its clips."));
    step(model.addTrack(Audio, 10) == idAt(model, Audio, 11));
    step(model.removeTrack(idAt(model, Audio, 5)));
    const int fifth = idAt(model, Video, 5);
    step(model.setTrackSwitch(fifth, TrackSwitch::Locked, true));
    require(!model.removeTrack(fifth), text("A locked track stays."));
    step(model.setTrackSwitch(idAt(model, Video, 1), TrackSwitch::Muted, true));
    step(model.setTrackSwitch(idAt(model, Video, 9), TrackSwitch::Solo, true));

    // All the way back and forth, exactly.
    const auto matches = [&](std::size_t state) {
        return model.tracks() == states[state].first && sameClips(model.clips(), states[state].second);
    };
    std::mt19937 random(5);
    for (std::size_t state = states.size() - 1; state > 0; --state) {
        const TimelineHistory::Command* command = history.undo();
        require(command, text("A step is missing."));
        model.apply(command->timeline, false);
        require(matches(state - 1), QStringLiteral("Undo does not bring back state %1 (tracks %2).").arg(state - 1).arg(model.tracks() == states[state - 1].first));
        requireLanes(model, random);
    }
    for (std::size_t state = 1; state < states.size(); ++state) {
        model.apply(history.redo()->timeline, true);
        require(matches(state), text("Redo does not bring back tracks and clips."));
    }
    const int before = model.addTrack(Video);
    model.removeTrack(before);
    require(model.addTrack(Video) > before, text("An id is never used twice."));

    TimelineModel small;
    for (int number = 0; number < 3; ++number) {
        require(small.removeTrack(idAt(small, Video, 1)), text("Tracks can go."));
    }
    require(!small.removeTrack(idAt(small, Video, 1)), text("The last of a type stays."));
}

void testLocks() {
    TimelineModel model;
    model.placeSource(SourceEdit::Overwrite, movie(100), {0, 0}, 0);
    model.placeSource(SourceEdit::Overwrite, movie(100), {1, 1}, 0);
    model.placeSource(SourceEdit::Overwrite, movie(100), {1, 1}, 100);
    for (const TimelineTrackType type : {Video, Audio}) {
        model.setTrackSwitch(idAt(model, type, 1), TrackSwitch::Locked, true);
    }
    const TimelineClip locked = *clipOn(model, Video, 1);
    const auto untouched = [&] {
        const TimelineClip* clip = model.clipById(locked.id);
        return clip && clip->trackId == locked.trackId && clip->startFrame == 0 && clip->durationFrames == 100;
    };
    for (const SourceEdit edit : {SourceEdit::Insert, SourceEdit::Overwrite, SourceEdit::Replace}) {
        require(model.placeSource(edit, movie(10), {0, 1}, 50).problem == EditProblem::TrackLocked,
                text("F9, F10 and F11 leave a locked target alone."));
    }
    require(model.placeSource(SourceEdit::Insert, movie(10), {1, 1}, 50).problem == EditProblem::None && untouched(),
            text("An insert elsewhere does not move it."));
    require(!model.trimLeft(locked.id, 10) && !model.trimRight(locked.id, 90) &&
                !model.moveClip(locked.id, idAt(model, Video, 3), 0) && !model.moveLinkedClip(locked.id, locked.trackId, 20) &&
                !model.setClipDisabled(locked.id, true) && !model.beginTrim(TrimTool::Ripple, locked.id, false, true),
            text("Trims, moves and the switch of a clip do nothing."));
    require(model.selectClip(locked.id) && model.splitSelectedAt(50) < 0 && !model.removeSelection() && untouched(),
            text("Nor do cuts and Delete."));
    const int other = clipOn(model, Video, 2)->id;
    require(!model.moveClip(other, locked.trackId, 200), text("Nothing moves onto it."));
    std::optional<TrimSession> trim = model.beginTrim(TrimTool::Ripple, other, false, true);
    require(trim && model.applyTrim(*trim, -20) == -20 && untouched(), text("A ripple of others passes by."));
}

void testRandomEdits() {
    std::mt19937 random(20260);
    const auto pick = [&](int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); };
    for (int run = 0; run < 12; ++run) {
        TimelineModel model;
        for (int edit = 0; edit < 160; ++edit) {
            const TimelineTrackType type = pick(2) == 0 ? Video : Audio;
            const int track = model.trackAt(type, pick(model.trackCount(type)))->id;
            const int clip = model.clips().empty() ? -1
                : model.clips()[static_cast<std::size_t>(pick(static_cast<int>(model.clips().size())))].id;
            switch (pick(12)) {
            case 0: model.addTrack(type, pick(model.trackCount(type) + 1)); break;
            case 1: model.removeTrack(track); break;
            case 2: model.moveTrack(track, pick(model.trackCount(type))); break;
            case 3: model.setTrackSwitch(track, static_cast<TrackSwitch>(pick(3)), pick(3) == 0); break;
            case 4: model.moveClip(clip, track, pick(600)); break;
            case 5: model.trimRight(clip, pick(600)); break;
            case 6: model.setClipDisabled(clip, pick(2) == 0); break;
            case 7: model.selectClip(clip); model.removeSelection(); break;
            case 8: model.selectClip(clip); model.splitSelectedAt(pick(600)); break;
            default:
                model.placeSource(static_cast<SourceEdit>(pick(3)), movie(1 + pick(60), pick(4)),
                                  {pick(model.trackCount(Video) + 2), pick(model.trackCount(Audio) + 2)}, pick(500));
            }
            requireLanes(model, random);
        }
    }
}

// --- Pairing --------------------------------------------------------------------------

void testPairing() {
    TimelineModel model;
    const auto resolve = [&](int position, int parts, int from, int to) {
        return TrackPairingResolver(model.lanes()).resolve(Audio, position, parts, from, to);
    };
    require(resolve(3, 1, 0, 100) == std::vector<int>{3}, text("V4 belongs to A4."));
    require(resolve(6, 1, 0, 100) == std::vector<int>{6}, text("A track that is not there yet is named."));

    // V6 on a timeline of four tracks: everything in one command.
    TimelineHistory history;
    const auto mix = std::make_shared<const AudioMix>();
    history.reset(model, mix);
    model.placeSource(SourceEdit::Overwrite, movie(100), {5, 5}, 0);
    require(model.trackCount(Video) == 6 && model.trackCount(Audio) == 6 && clipOn(model, Video, 6) && clipOn(model, Audio, 6) &&
                clipOn(model, Video, 6)->linkGroupId == clipOn(model, Audio, 6)->linkGroupId &&
                clipOn(model, Video, 6)->linkGroupId > 0,
            text("V6 and A6 are made and linked."));
    require(history.record(model, mix, {QStringLiteral("Add"), false, 1}) && history.size() == 1, text("One command"));
    model.apply(history.undo()->timeline, false);
    require(model.trackCount(Video) == 4 && model.trackCount(Audio) == 4 && model.clips().empty(),
            text("One undo takes clips and tracks back."));

    // Taken: the next free one, in the end a new one; never over a clip.
    model.placeSource(SourceEdit::Overwrite, movie(100, 0), {3, 3}, 0);
    model.addClip("music.wav", idAt(model, Audio, 4), 50, 100);
    require(resolve(3, 1, 0, 100) == std::vector<int>{4} && resolve(3, 1, 150, 200) == std::vector<int>{3} &&
                resolve(3, 1, 0, 50) == std::vector<int>{3},
            text("Only what lies in the range counts."));
    model.addTrack(Audio);
    model.setTrackSwitch(idAt(model, Audio, 5), TrackSwitch::Locked, true);
    require(resolve(3, 1, 0, 100) == std::vector<int>{5}, text("Not onto a locked track."));
    require(resolve(0, 4, 0, 100) == std::vector<int>{0, 1, 2, 5}, text("Further sounds pass the taken tracks."));

    // Four separate sounds: A2 to A5.
    TimelineModel streams;
    const EditResult placed = streams.placeSource(SourceEdit::Insert, movie(100, 4), {1, 1}, 0);
    require(placed.problem == EditProblem::None && streams.clips().size() == 5 && streams.trackCount(Audio) == 5,
            text("A picture and four sounds"));
    for (int stream = 0; stream < 4; ++stream) {
        const TimelineClip* clip = clipOn(streams, Audio, 2 + stream);
        require(clip && clip->audioStream == stream && clip->linkGroupId == clipOn(streams, Video, 2)->linkGroupId,
                text("Each on the next track, all linked."));
    }
    require(streams.moveLinkedClip(placed.clipId, idAt(streams, Video, 1), 30) && clipOn(streams, Audio, 5, 125) &&
                !clipOn(streams, Audio, 5, 20),
            text("They move together."));
    require(streams.linkedClipsAt(placed.clipId, 40).size() == 4, text("They are cut together."));
}

// --- The timeline on screen -------------------------------------------------------------

constexpr int RulerHeight = 36;
constexpr int TrackHeight = VisualRowMap::DefaultTrackHeight;
constexpr int HeaderHeight = TrackHeight - 2;

struct Fixture {
    TimelineWidget timeline;
    QWidget* canvas = nullptr;
    QAbstractScrollArea* scroll = nullptr;
    QString status;
    int trackReports = 0;

    Fixture() {
        timeline.resize(1100, 420);
        timeline.show();
        canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
        scroll = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
        timeline.setStatusHandler([this](const QString& message) { status = message; });
        timeline.setTracksChangedHandler([this] { ++trackReports; });
        timeline.registerVideoMedia(QStringLiteral("C:/shots/av.mov"), FrameRate(24, 1), 100, 1);
        timeline.registerVideoMedia(QStringLiteral("C:/shots/mute.mov"), FrameRate(24, 1), 100, 0);
        timeline.registerVideoMedia(QStringLiteral("C:/shots/four.mov"), FrameRate(24, 1), 100, 4);
        timeline.registerAudioMedia(QStringLiteral("C:/shots/music.wav"), 2000);
        QCoreApplication::processEvents();
    }
    const TimelineModel& model() const { return timeline.timeline(); }
    int rowOf(TimelineTrackType type, int number) const {
        // V1 V2 V3 V4 | A4 A3 A2 A1
        return type == Video ? number - 1 : model().trackCount(Video) + model().trackCount(Audio) - number;
    }
    void drop(const char* file, TimelineTrackType type, int number, int frame) {
        QMimeData data;
        data.setUrls({QUrl::fromLocalFile(QStringLiteral("C:/shots/") + QString::fromLatin1(file))});
        const QPointF at(142 + frame * 3, RulerHeight + rowOf(type, number) * TrackHeight + 24);
        QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier); // Qt drops only where it entered
        QApplication::sendEvent(canvas, &enter);
        QDropEvent event(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    }
    void clickHeader(TimelineTrackType type, int number, TrackHeaders::Part part) {
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, headerPoint(type, number, part));
    }
    QPoint headerPoint(TimelineTrackType type, int number, TrackHeaders::Part part) const {
        return QPoint(0, RulerHeight + rowOf(type, number) * TrackHeight) + TrackHeaders::rectOf(part, HeaderHeight).center();
    }
};

void testDrops() {
    Fixture app;
    // The last video track meets the last audio track: V4 | A4 ... A1.
    const auto trackAtRow = [&](int row) {
        QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier,
                          QPoint(0, RulerHeight + row * TrackHeight) + TrackHeaders::rectOf(TrackHeaders::Part::Lock, HeaderHeight).center());
        for (const TimelineTrack& track : app.model().tracks()) {
            if (track.locked) {
                const std::string name = track.name;
                app.timeline.setTrackSwitch(track.id, TrackSwitch::Locked, false);
                return name;
            }
        }
        return std::string();
    };
    require(trackAtRow(3) == "V4" && trackAtRow(4) == "A4" && trackAtRow(7) == "A1", text("Mirrored audio tracks"));
    app.drop("av.mov", Video, 4, 0);
    require(app.model().clips().size() == 2 && clipOn(app.model(), Video, 4) && clipOn(app.model(), Audio, 4),
            QStringLiteral("Dropped on V4, the sound lies on A4: %1, %2 clips").arg(app.status).arg(app.model().clips().size()));
    app.drop("music.wav", Audio, 3, 0);
    app.drop("av.mov", Video, 3, 0);
    require(app.model().trackCount(Audio) == 5 && clipOn(app.model(), Audio, 5) &&
                clipOn(app.model(), Audio, 5)->sourcePath == "C:/shots/av.mov" &&
                clipOn(app.model(), Audio, 3)->sourcePath == "C:/shots/music.wav",
            text("A3 and A4 are taken: the sound of V3 gets a new track."));
    require(app.trackReports == 2, text("The host hears of the new track once."));
    app.timeline.undo();
    require(app.model().trackCount(Audio) == 4 && app.model().clips().size() == 3, text("Undo takes the track along."));
    app.timeline.redo();
    require(app.model().trackCount(Audio) == 5 && app.model().clips().size() == 5, text("Redo brings it back."));

    // The other way round, onto a high audio track.
    app.timeline.addTrack(Audio);
    app.drop("av.mov", Audio, 6, 0);
    require(app.model().trackCount(Video) == 6 && clipOn(app.model(), Video, 6) && clipOn(app.model(), Audio, 6),
            text("A6 makes V5 and V6."));
    app.drop("four.mov", Video, 1, 200);
    for (int number = 1; number <= 4; ++number) {
        require(clipOn(app.model(), Audio, number, 200) && clipOn(app.model(), Audio, number, 200)->audioStream == number - 1,
                text("Four sounds on A1 to A4."));
    }
    const std::size_t count = app.model().clips().size();
    app.drop("music.wav", Video, 1, 400);
    app.drop("mute.mov", Audio, 1, 400);
    require(app.model().clips().size() == count, text("Neither sound on video nor a mute video on audio tracks."));
    app.timeline.setTrackSwitch(idAt(app.model(), Video, 2), TrackSwitch::Locked, true);
    app.drop("mute.mov", Video, 2, 400);
    require(app.model().clips().size() == count, text("Nothing is dropped on a locked track."));
}

void testPatch() {
    Fixture app;
    using Part = TrackHeaders::Part;
    const auto audioTarget = [&] { return app.timeline.targetTrack(Audio); };
    require(app.timeline.targetTrack(Video) == idAt(app.model(), Video, 1) && audioTarget() == idAt(app.model(), Audio, 1),
            text("V1 and A1 at the start"));
    app.clickHeader(Video, 3, Part::Name);
    require(app.timeline.targetTrack(Video) == idAt(app.model(), Video, 3) && audioTarget() == idAt(app.model(), Audio, 3),
            text("The sound follows the picture."));

    // The badge is dragged from A3 to A2 and stays there.
    QTest::mousePress(app.canvas, Qt::LeftButton, Qt::NoModifier, app.headerPoint(Audio, 3, Part::Patch));
    QTest::mouseMove(app.canvas, app.headerPoint(Audio, 2, Part::Patch));
    QMouseEvent move(QEvent::MouseMove, QPointF(app.headerPoint(Audio, 2, Part::Patch)),
                     QPointF(app.canvas->mapToGlobal(app.headerPoint(Audio, 2, Part::Patch))), Qt::NoButton, Qt::LeftButton,
                     Qt::NoModifier);
    QApplication::sendEvent(app.canvas, &move);
    QTest::mouseRelease(app.canvas, Qt::LeftButton, Qt::NoModifier, app.headerPoint(Audio, 2, Part::Patch));
    require(audioTarget() == idAt(app.model(), Audio, 2), text("The badge was dragged."));
    app.clickHeader(Video, 4, Part::Patch);
    require(app.timeline.targetTrack(Video) == idAt(app.model(), Video, 4) && audioTarget() == idAt(app.model(), Audio, 2),
            text("A patch of its own stays."));

    SourceSelection selection;
    selection.path = "C:/shots/av.mov";
    selection.in = FrameRate(24, 1).timeOfFrame(10);
    selection.out = FrameRate(24, 1).timeOfFrame(40);
    require(app.timeline.placeSource(SourceEdit::Insert, selection) && clipOn(app.model(), Video, 4) &&
                clipOn(app.model(), Audio, 2) && app.model().clips().size() == 2,
            text("F9 goes through the patch."));
    app.clickHeader(Audio, 4, Part::Patch); // paired again
    app.timeline.addTrack(Video);
    app.clickHeader(Video, 5, Part::Name);
    require(audioTarget() == -1, text("A5 is not there yet."));
    app.timeline.seekToFrame(0);
    require(app.timeline.placeSource(SourceEdit::Overwrite, selection) && app.model().trackCount(Audio) == 5 &&
                clipOn(app.model(), Video, 5) && clipOn(app.model(), Audio, 5) && audioTarget() == idAt(app.model(), Audio, 5),
            text("F10 makes it."));
    app.timeline.undo();
    require(app.model().trackCount(Audio) == 4 && app.model().clips().size() == 2, text("One undo takes both back."));
    require(app.timeline.removeTrack(idAt(app.model(), Video, 5)) &&
                app.timeline.targetTrack(Video) == idAt(app.model(), Video, 1),
            text("The patch of a removed track goes to the first one."));
}

void testHeaders() {
    Fixture app;
    using Part = TrackHeaders::Part;
    AudioMix mix;
    app.timeline.setMixChangedHandler([&](const AudioMix& changed) { mix = changed; });
    app.drop("av.mov", Video, 1, 0);
    app.drop("av.mov", Video, 2, 0);
    const int v1 = idAt(app.model(), Video, 1);
    const int a2 = idAt(app.model(), Audio, 2);
    app.clickHeader(Video, 1, Part::Mute);
    require(app.timeline.isTrackSwitched(v1, TrackSwitch::Muted) && app.model().topVideoClipAt(5)->trackId != v1,
            text("A hidden track shows what lies below."));
    app.clickHeader(Video, 1, Part::Solo);
    app.clickHeader(Video, 1, Part::Mute);
    require(app.model().topVideoClipAt(5)->trackId == v1 && app.model().videoStackAt(5).size() == 1, text("Solo"));
    app.clickHeader(Audio, 2, Part::Solo);
    app.clickHeader(Audio, 1, Part::Mute);
    require(mix.track(a2).solo && mix.track(idAt(app.model(), Audio, 1)).mute, text("Audio tracks have it in the mix."));
    app.clickHeader(Audio, 2, Part::Lock);
    require(app.model().isTrackLocked(a2) && !app.timeline.removeTrack(a2), text("The lock"));
    app.clickHeader(Audio, 2, Part::Lock);

    // The strip goes with the track, or its solo would silence the others.
    require(app.timeline.removeTrack(a2) && mix.tracks().count(a2) == 0, text("Track and strip are gone."));
    app.timeline.undo();
    require(app.model().trackById(a2) && mix.track(a2).solo && clipOn(app.model(), Audio, 2),
            text("One undo: track, clips and strip."));

    // A clip that is off, with its sound.
    app.timeline.selectClips({clipOn(app.model(), Video, 1)->id});
    app.timeline.toggleSelectionDisabled();
    require(clipOn(app.model(), Video, 1)->disabled && clipOn(app.model(), Audio, 1)->disabled &&
                !app.model().topVideoClipAt(5),
            text("Neither picture nor sound"));
}

void testProject() {
    Fixture app;
    for (int number = 5; number <= 64; ++number) {
        app.timeline.addTrack(Video);
        app.timeline.addTrack(Audio);
    }
    app.timeline.moveTrack(idAt(app.model(), Video, 1), 63);
    app.timeline.removeTrack(idAt(app.model(), Audio, 7));
    app.drop("four.mov", Video, 60, 0);
    app.timeline.selectClips({clipOn(app.model(), Video, 60)->id});
    app.timeline.toggleSelectionDisabled();
    app.timeline.setTrackSwitch(idAt(app.model(), Video, 60), TrackSwitch::Locked, true);
    app.timeline.setTrackSwitch(idAt(app.model(), Video, 3), TrackSwitch::Muted, true);
    app.timeline.setTargetTrack(idAt(app.model(), Video, 12));
    app.timeline.setTargetTrack(idAt(app.model(), Audio, 20));

    TimelineWidget loaded;
    QString error;
    require(loaded.loadClips(TimelineJson::clips(app.timeline.timeline()), &error, app.timeline.frameRate(), TimelineJson::editing(app.timeline.timeline(), app.timeline.targets())), error);
    require(loaded.timeline().tracks() == app.model().tracks() && TimelineJson::clips(loaded.timeline()) == TimelineJson::clips(app.timeline.timeline()) &&
                TimelineJson::editing(loaded.timeline(), loaded.targets()) == TimelineJson::editing(app.timeline.timeline(), app.timeline.targets()) &&
                loaded.targetTrack(Audio) == app.timeline.targetTrack(Audio),
            text("A project keeps its tracks."));

    // From before there was a track list.
    const QJsonObject old{{QStringLiteral("lockedTracks"), QJsonArray{2}}, {QStringLiteral("videoTarget"), 3},
                          {QStringLiteral("audioTarget"), 6}};
    require(loaded.loadClips({}, &error, FrameRate(24, 1), old) && loaded.timeline().tracks().size() == 8 &&
                loaded.timeline().isTrackLocked(2) && loaded.targetTrack(Video) == 3 && loaded.targetTrack(Audio) == 6,
            text("An older project opens."));
    for (const QJsonArray& damaged :
         {QJsonArray{}, QJsonArray{QJsonObject{{QStringLiteral("id"), 1}, {QStringLiteral("type"), QStringLiteral("video")}}},
          QJsonArray{QJsonObject{{QStringLiteral("id"), 1}, {QStringLiteral("type"), QStringLiteral("video")}},
                     QJsonObject{{QStringLiteral("id"), 1}, {QStringLiteral("type"), QStringLiteral("audio")}}}}) {
        require(!loaded.loadClips({}, &error, FrameRate(24, 1), {{QStringLiteral("tracks"), damaged}}) &&
                    loaded.timeline().tracks().size() == 8,
                text("A damaged track list is refused and changes nothing."));
    }
}

// Scrolled down and to the right: ruler and headers stay where they are.
void testScrolling() {
    Fixture app;
    for (int number = 5; number <= 64; ++number) {
        app.timeline.addTrack(Video);
        app.timeline.addTrack(Audio);
    }
    app.timeline.seekToFrame(0);
    QCoreApplication::processEvents();
    const VisualRowMap& rows = app.timeline.rowMap();
    const TrackRowRange shown = rows.visible(2000 - RulerHeight, 2400 - RulerHeight);
    require(rows.count() == 128 && shown.first == 40 && shown.last == 50 && rows.at(-1) == -1 && rows.at(0) == 0 &&
                rows.at(rows.height()) == -1 && rows.at(rows.height() - 1) == 127,
            text("Rows on screen"));
    app.timeline.setZoom(12.0); // wider than the window
    QCoreApplication::processEvents();
    app.scroll->verticalScrollBar()->setValue(40 * TrackHeight);
    app.scroll->horizontalScrollBar()->setValue(300);
    QCoreApplication::processEvents();
    require(app.canvas->pos() == QPoint(0, 0) && app.canvas->size() == app.scroll->viewport()->size(), text("The canvas is the window."));
    // The header of the row under the sticky ruler's lower edge.
    const TimelineTrack& track = app.model().tracks()[41];
    QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier,
                      QPoint(0, RulerHeight + TrackHeight) + TrackHeaders::rectOf(TrackHeaders::Part::Lock, HeaderHeight).center());
    require(app.model().isTrackLocked(track.id), text("The header is hit where it is seen."));
    // The ruler lies over the tracks.
    QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier, QPoint(142 + 30, 10));
    require(app.model().playheadFrame() == 0 && app.model().totalFrames() == 0, text("Empty timeline"));
    const QImage picture = app.scroll->viewport()->grab().toImage();
    const double scale = picture.devicePixelRatio();
    require(picture.pixelColor(static_cast<int>(100 * scale), static_cast<int>(4 * scale)) == QColor(43, 45, 50),
            text("The corner of ruler and headers stays in place."));
}

// --- Files with several sounds -----------------------------------------------------------

void testStreams(const QTemporaryDir& directory) {
    QStringList parts;
    QString error;
    const double tones[] = {300.0, 900.0, 2100.0};
    for (int index = 0; index < 3; ++index) {
        fxtest::ToneFileSpec spec;
        spec.container = QStringLiteral("mov");
        spec.audioCodec = QStringLiteral("pcm_s16le");
        spec.withVideo = index == 0;
        spec.leftHz = spec.rightHz = tones[index];
        parts.append(directory.filePath(QStringLiteral("part%1.mov").arg(index)));
        require(fxtest::writeToneFile(parts.back(), spec, &error), error);
    }
    const QString path = directory.filePath(QStringLiteral("three.mov"));
    require(fxtest::joinStreams(path, parts, &error), error);
    require(AudioFileDecoder::probe(path).audioStreams == 3, text("Three sounds in the file"));
    for (int stream = 0; stream < 3; ++stream) {
        const DecodedAudio sound = AudioFileDecoder::decode({path, stream}, 48000);
        const fxtest::ToneAnalysis tone =
            fxtest::analyseChannel(sound.samples, 2, 0, 48000, tones[stream], tones[(stream + 1) % 3]);
        check(sound.ok() && tone.expectedToneRatio > 0.95 && tone.otherToneRatio < 0.01,
              QStringLiteral("Stream %1 is not the one that was asked for.").arg(stream));
    }
    check(AudioFileDecoder::decode(path, 48000).ok(), text("Without a choice the main one plays."));
    check(!AudioFileDecoder::decode({path, 3}, 48000).ok(), text("A stream that is not there is an error."));
}

// --- Channels one by one ------------------------------------------------------------------

// Speaker positions of the usual files.
SourceChannels sourceOf(std::initializer_list<int> maskBits) {
    SourceChannels source;
    source.count = static_cast<int>(maskBits.size());
    std::transform(maskBits.begin(), maskBits.end(), source.maskBits.begin(), [](int bit) { return static_cast<std::uint8_t>(bit); });
    return source;
}
const SourceChannels Bed91 = sourceOf({0, 1, 2, 3, 4, 5, 9, 10, 31, 32});
const SourceChannels Bed712 = sourceOf({0, 1, 2, 3, 4, 5, 9, 10, 12, 14});

QStringList labelsOf(const ChannelLayoutDescriptor& layout) {
    QStringList labels;
    for (int channel = 0; channel < layout.count; ++channel) {
        labels.append(QString::fromLatin1(layout.label(channel)));
    }
    return labels;
}

// Every channel its own steady level: channel n has (n + 1) / 16.
std::shared_ptr<AudioPeaks> peaksOf(const QString& path, const SourceChannels& source) {
    auto peaks = std::make_shared<AudioPeaks>();
    peaks->path = path;
    peaks->sampleRate = 48000;
    peaks->frames = 4 * 48000;
    peaks->source = source;
    peaks->width = source.count;
    for (qint64 index = 0; index < peaks->frames / AudioPeaks::FramesPerPeak; ++index) {
        for (int channel = 0; channel < source.count; ++channel) {
            peaks->values.push_back(AudioPeaks::encoded(static_cast<float>(channel + 1) / 16.0F));
        }
    }
    return peaks;
}

// "V1" .. "Vn", "A1" .. "Am" without a gap, except for names of their own.
bool numbered(const TimelineModel& model) {
    int counted[2] = {0, 0};
    return std::all_of(model.tracks().begin(), model.tracks().end(), [&](const TimelineTrack& track) {
        const bool audio = track.type == Audio;
        const std::string place = (audio ? "A" : "V") + std::to_string(++counted[audio ? 1 : 0]);
        return track.name == (track.customName.empty() ? place : track.customName);
    });
}

void testDescriptors() {
    const auto labels = [](const SourceChannels& source, MultichannelKind kind = MultichannelKind::Automatic) {
        return labelsOf(ChannelLayoutDescriptor::of(source, kind)).join(QLatin1Char(' '));
    };
    check(labels(Bed91) == text("L R C LFE Lrs Rrs Ls Rs Lw Rw"), labels(Bed91));
    check(labels(Bed712) == text("L R C LFE Lrs Rrs Ls Rs Ltf Rtf"), labels(Bed712));
    check(labels(sourceOf({0, 1, 2, 3, 4, 5})) == text("L R C LFE Ls Rs"), text("5.1"));
    SourceChannels field = sourceOf({0, 1, 2, 3});
    field.ambisonicOrder = 1;
    check(labels(field) == text("W Y Z X") && labels(field, MultichannelKind::Speakers) != text("W Y Z X"), text("First order"));
    check(ChannelLayoutDescriptor::of(Bed91).lowFrequency == 1U << 3, text("The LFE channel is known."));
    check(AudioTrackMix::channelMuteMask(0b101, 0, 10) == 0b101 && AudioTrackMix::channelMuteMask(0, 0b10, 4) == 0b1101 &&
              AudioTrackMix::channelMuteMask(0b10, 0b10, 4) == 0b1111,
          text("Muted channels, and all that are not soloed"));
}

// Ten channels of one stream: one clip on one track, ten rows when it is open.
void testChannelRows() {
    for (const auto& [file, source] : {std::pair(text("nine.mov"), Bed91), std::pair(text("atmos.mov"), Bed712)}) {
        Fixture app;
        app.timeline.resize(1100, 1000);
        QCoreApplication::processEvents();
        const QString path = text("C:/shots/") + file;
        app.timeline.registerVideoMedia(path, FrameRate(24, 1), 96, 1);
        app.timeline.setAudioPeaksForTesting(path, peaksOf(path, source));
        app.drop(file.toUtf8().constData(), Video, 3, 0);
        const TimelineModel& model = app.model();
        require(model.clips().size() == 2 && clipOn(model, Video, 3) && clipOn(model, Audio, 3) &&
                    model.trackCount(Audio) == 4 && numbered(model),
                text("Ten channels are one clip, on the track of the picture's number."));

        const int a3 = idAt(model, Audio, 3);
        const VisualRowMap& rows = app.timeline.rowMap();
        const int main = app.rowOf(Audio, 3);
        const QImage closed = app.canvas->grab().toImage();
        const TimelineTracks before = model.tracks();
        app.clickHeader(Audio, 3, TrackHeaders::Part::Expand);
        require(app.timeline.isTrackExpanded(a3) && rows.count() == 18 && model.tracks() == before,
                text("A click opens the track and changes nothing in the project."));
        for (int channel = 0; channel < 10; ++channel) {
            const int row = main + 1 + channel;
            require(rows.channelOf(row) == channel && rows.trackIndexOf(row) == rows.trackIndexOf(main) &&
                        rows.heightOf(row) == VisualRowMap::channelHeight(TrackHeight) && rows.at(rows.topOf(row)) == row,
                    QStringLiteral("Row of channel %1").arg(channel));
        }
        require(rows.channelOf(main) == VisualRowMap::MainRow && rows.channelOf(main + 11) == VisualRowMap::MainRow &&
                    rows.trackIndexOf(main + 11) != rows.trackIndexOf(main),
                text("The next track follows below."));
        app.canvas->repaint();
        const QImage open = app.canvas->grab().toImage();
        check(open != closed, text("The channels are drawn."));
        // Each channel's own waveform: louder ones are taller.
        const auto extent = [&](int channel) {
            const int row = main + 1 + channel;
            const int x = 142 + 30 * 3 + 1;
            int lines = 0;
            const int top = RulerHeight + rows.topOf(row);
            const QRgb ground = open.pixel(x, top + 3);
            for (int y = top + 3; y < top + rows.heightOf(row) - 5; ++y) {
                lines += open.pixel(x, y) != ground ? 1 : 0;
            }
            return lines;
        };
        check(extent(9) > extent(4) && extent(4) > extent(0), QStringLiteral("Waveforms: %1 %2 %3 px").arg(extent(0)).arg(extent(4)).arg(extent(9)));

        // Mute the LFE and solo the last one, as a user does it.
        AudioMix mix;
        app.timeline.setMixChangedHandler([&](const AudioMix& changed) { mix = changed; });
        const auto press = [&](int channel, TrackHeaders::Part part) {
            const int row = main + 1 + channel;
            QTest::mouseClick(app.canvas, Qt::LeftButton, Qt::NoModifier,
                              QPoint(0, RulerHeight + rows.topOf(row)) +
                                  TrackHeaders::channelRectOf(part, rows.heightOf(row) - 2).center());
        };
        const auto mask = [&] {
            AudioMixdownClip clip;
            clip.trackId = a3;
            clip.endSample = 1000;
            const AudioMixPlan plan = AudioMixPlan::build({clip}, mix, FrameRate(24, 1), 48000);
            return static_cast<int>(plan.tracks.front().channelMuteMask(10));
        };
        press(3, TrackHeaders::Part::Mute);
        require(mask() == 1 << 3, QStringLiteral("Muted LFE: %1").arg(mask()));
        press(9, TrackHeaders::Part::Solo);
        require(mask() == 0x1FF, QStringLiteral("Solo of the last channel: %1").arg(mask()));
        app.timeline.undo();
        app.timeline.undo();
        require(mask() == 0, text("Undo gives the channels back."));

        app.clickHeader(Audio, 3, TrackHeaders::Part::Expand);
        require(rows.count() == 8 && !app.timeline.isTrackExpanded(a3), text("Closed again"));
    }
}

void testNames() {
    Fixture app;
    const TimelineModel& model = app.model();
    const int v2 = idAt(model, Video, 2);
    const int a1 = idAt(model, Audio, 1);
    require(app.timeline.renameTrack(v2, text("Titel")) && app.timeline.renameTrack(a1, text("Dialog")), text("Renaming"));
    app.timeline.addTrack(Video, 0);
    app.timeline.addTrack(Audio, 0);
    require(numbered(model) && model.trackById(v2)->name == "Titel" && idAt(model, Video, 3) == v2 && idAt(model, Audio, 2) == a1,
            text("Names go with their tracks."));
    require(app.timeline.removeTrack(idAt(model, Video, 1)) && app.timeline.moveTrack(v2, 3) && numbered(model) &&
                model.trackById(v2)->name == "Titel",
            text("Removed and moved"));
    app.drop("av.mov", Video, 4, 0);
    app.drop("four.mov", Video, 1, 0);
    require(numbered(model), text("After drops"));
    TimelineWidget loaded;
    QString error;
    require(loaded.loadClips(TimelineJson::clips(app.timeline.timeline()), &error, app.timeline.frameRate(), TimelineJson::editing(app.timeline.timeline(), app.timeline.targets())) && loaded.timeline().trackById(v2)->name == "Titel", error);
    app.timeline.renameTrack(v2, QString());
    require(numbered(model) && model.trackById(v2)->customName.empty(), text("Without a name it has its number again."));
}

// --- Cost -----------------------------------------------------------------------------

void testCost() {
    constexpr int Tracks = 64;
    constexpr int ClipsPerTrack = 150;
    TimelineTracks tracks;
    std::vector<TimelineClip> clips;
    for (int index = 0; index < 2 * Tracks; ++index) {
        TimelineTrack track;
        track.id = index + 1;
        track.type = index < Tracks ? Video : Audio;
        tracks.push_back(track);
        for (int place = 0; place < ClipsPerTrack; ++place) {
            TimelineClip clip;
            clip.id = static_cast<int>(clips.size()) + 1;
            clip.sourcePath = index < Tracks ? "a.mov" : "a.wav";
            clip.trackId = track.id;
            clip.startFrame = place * 40 + index % 7;
            clip.durationFrames = 30;
            clips.push_back(std::move(clip));
        }
    }
    const TimelineModel model = TimelineModel::of(std::move(clips), tracks);
    const TimelineLanes& lanes = model.lanes();
    const int length = model.totalFrames();
    const auto microseconds = [](int rounds, const auto& work) {
        QElapsedTimer timer;
        timer.start();
        for (int round = 0; round < rounds; ++round) {
            work(round);
        }
        return static_cast<double>(timer.nsecsElapsed()) / 1e3 / rounds;
    };
    std::int64_t sum = 0;
    const double playhead = microseconds(20000, [&](int round) {
        const int frame = round * 37 % length;
        for (const TimelineLanes::Lane& lane : lanes.lanes()) { // what lies at the playhead on every track
            sum += lanes.slotAt(lane, frame);
        }
        sum += model.layersAt(frame).primary ? 1 : 0;
    });
    TimelineSnapEngine engine;
    const double collect = microseconds(200, [&](int) { engine.collect(model, std::nullopt, {}); });
    const TimelineSnapEngine::View view{3.0, 0, length};
    const double snap = microseconds(20000, [&](int round) { sum += engine.snap({round * 31 % length, round * 17 % length}, view).offset; });
    TimelineLanes built;
    const double rebuild = microseconds(200, [&](int) { built.rebuild(model.tracks(), model.clips()); });
    std::printf("%d tracks, %d clips: playhead on all tracks %.2f us, snap %.2f us, targets of a drag %.0f us, "
                "lanes built again %.0f us (%zu KB) [%lld]\n",
                2 * Tracks, lanes.slotCount(), playhead, snap, collect, rebuild, lanes.bytes() / 1024,
                static_cast<long long>(sum % 10));
    check(playhead < 100.0, QStringLiteral("The playhead takes %1 us.").arg(playhead));
    check(snap < 100.0, QStringLiteral("Snapping takes %1 us.").arg(snap));

    // The rows of 128 tracks, eight of them open.
    std::vector<VisualRowMap::Below> below(static_cast<std::size_t>(2 * Tracks));
    std::fill(below.end() - 8, below.end(), VisualRowMap::Below{6, 4});
    VisualRowMap rows;
    const double rowsTime = microseconds(20000, [&](int round) {
        rows.rebuild(model.tracks(), std::nullopt, below, 22 + round % 100);
        sum += rows.height();
    });
    std::printf("%d rows of %d tracks: %.2f us\n", rows.count(), rows.trackCount(), rowsTime);
    check(rows.count() == 2 * Tracks + 80 && rowsTime < 10.0, QStringLiteral("The rows take %1 us.").arg(rowsTime));

    // Drawing: what is on screen counts, not what there is.
    const auto paintMs = [](int perType, int clipsPerTrack) {
        TimelineWidget timeline;
        timeline.resize(1200, 460);
        QJsonArray saved;
        QJsonArray list;
        for (int index = 0; index < 2 * perType; ++index) {
            list.append(QJsonObject{{QStringLiteral("id"), index + 1},
                                    {QStringLiteral("type"), index < perType ? QStringLiteral("video") : QStringLiteral("audio")}});
            for (int place = 0; place < clipsPerTrack; ++place) {
                saved.append(QJsonObject{{QStringLiteral("source"), QStringLiteral("C:/x/clip%1_%2.mov").arg(index).arg(place)},
                                         {QStringLiteral("trackId"), index + 1},
                                         {QStringLiteral("startFrame"), place * 40},
                                         {QStringLiteral("durationFrames"), 30}});
            }
        }
        QString error;
        require(timeline.loadClips(saved, &error, FrameRate(24, 1), {{QStringLiteral("tracks"), list}}), error);
        timeline.show();
        QCoreApplication::processEvents();
        auto* viewport = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"))->viewport();
        QImage image(viewport->size(), QImage::Format_ARGB32_Premultiplied);
        viewport->render(&image);
        QElapsedTimer timer;
        timer.start();
        for (int round = 0; round < 20; ++round) {
            viewport->render(&image);
        }
        return static_cast<double>(timer.nsecsElapsed()) / 20e6;
    };
    const double few = paintMs(4, 12);
    const double many = paintMs(Tracks, 40);
    std::printf("painting the timeline: %.2f ms with 8 tracks and 96 clips, %.2f ms with 128 tracks and 5120 clips\n", few, many);
    check(many < 3.0 * few + 1.0, text("Drawing depends on what is not on screen."));
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), text("No temporary directory."));
    testManyTracks();
    testLocks();
    testRandomEdits();
    testPairing();
    testDrops();
    testPatch();
    testHeaders();
    testProject();
    testScrolling();
    testDescriptors();
    testChannelRows();
    testNames();
    testStreams(directory);
    testCost();
    return fxtest::finish("dynamic_tracks_tests");
}
