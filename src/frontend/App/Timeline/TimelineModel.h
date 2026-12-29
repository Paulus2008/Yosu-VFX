#pragma once

#include "TimelineEdits.h"
#include "TimelineLanes.h"
#include "TimelineTrack.h"

#include "backend/Effects/Composition/TransitionKind.h"
#include "backend/Animation/LevelAutomation.h"
#include "backend/Geometry/PictureWindow.h"
#include "backend/Time/ClipRetime.h"
#include "backend/Captions/CaptionTrack.h"
#include "backend/Time/TimeText.h"

#include <QHash>
#include <QSize>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct EffectInstance; // the same header
class EffectStack; // backend/Effects/EffectStack.h (Qt); the model only holds it
struct ColorGrade;  // backend/Effects/Grading/ColorGrade.h (Qt); held the same way
struct TimelineChange; // TimelineChange.h

// What a clip marker points at. Note: set by the editor; Tracking: the
// tracker's analysis had low confidence there (the motion is interpolated);
// SceneCut: the tracker found a cut (the motion holds across it).
enum class ClipMarkerKind { Note, Tracking, SceneCut };

// A marker on a clip, on the keyframe grid: `sourceFrame` is a frame of the
// timeline rate counted from the start of the clip's source (like
// EffectContext::sourceFrame), so it stays on its picture when the clip is
// trimmed, moved or split; `frames` (>= 1) is the length of the range.
// Markers outside the clip's range are kept but not shown. Markers of the
// timeline itself (TimelineModel::markers) count timeline frames instead.
struct ClipMarker {
    std::int64_t sourceFrame = 0;
    std::int64_t frames = 1;
    ClipMarkerKind kind = ClipMarkerKind::Note;
    std::string label;
    // Markers written by an analysis carry its node id (0 = the editor's),
    // so a new analysis replaces only its own.
    int ownerNode = 0;
    // Chosen colour (MarkerDialog: 1 ..), 0 = by kind.
    int colour = 0;

    bool operator==(const ClipMarker& other) const {
        return sourceFrame == other.sourceFrame && frames == other.frames && kind == other.kind &&
               label == other.label && ownerNode == other.ownerNode && colour == other.colour;
    }
};

// The source of a Composition clip (TimelineWidget::CompositionSource): a
// transparent picture of the timeline format, no footage.
inline constexpr const char* CompositionSourcePath = "composition://";
inline bool isCompositionSource(const std::string& sourcePath) {
    return sourcePath == CompositionSourcePath;
}

struct ClipRetimeOrigin;

// A clip that shows one angle of a multicam group (Multicam/MulticamGroup.h):
// its sourcePath is the angle. Several recordings of one event, so what they
// have in common is the time of the group: frame of the source + offset.
struct MulticamRef {
    int group = 0;  // 0: an ordinary clip
    int offset = 0; // frames of the timeline

    bool operator==(const MulticamRef& other) const noexcept { return group == other.group && offset == other.offset; }
};

// One clip as edits, project and inspector see it. What playback and painting
// ask for on every frame is kept apart (TimelineLanes).
struct TimelineClip {
    int id = -1;
    std::string sourcePath;
    int trackId = 1;
    int startFrame = 0;
    int durationFrames = 0;
    // Source in-point, counted in timeline frames from the source start.
    // Edits happen on the timeline grid, so this stays exact; the source
    // frame is derived from it with sourceTimeAt() + mapToSourceFrame().
    int sourceStartFrame = 0;
    int linkGroupId = 0;
    MulticamRef multicam;
    // Audio clips: which audio stream of the source, counted from 0; -1: its
    // main one (sources with one stream).
    int audioStream = -1;
    // Neither seen nor heard, but still in its place.
    bool disabled = false;
    // Of its box on the timeline (timelinePaints(): 1 ..), 0 = by kind.
    int colour = 0;
    // Source timebase: the media's own frame rate (audio: sample ticks).
    // Invalid (0) for stills, which have no time axis.
    FrameRate sourceRate{0, 1};
    // Source length in source frames; 0 = unbounded (stills) or unknown.
    std::int64_t sourceFrameCount = 0;
    // Speed and direction (pictures only: sound keeps its pace).
    // sourceStartFrame counts frames of the retimed source.
    ClipRetime retime;
    // Null: the speed was not changed since the project was opened.
    std::shared_ptr<const ClipRetimeOrigin> retimeOrigin;
    // Transform, cropping and compositing, or the volume (ClipLook); shared
    // like the effects. Null = as it is.
    std::shared_ptr<const EffectInstance> look;
    // Clip effects, immutable and shared by copies (both halves of a split
    // keep the stack). Null = none. Evaluated with the clip-relative frame.
    std::shared_ptr<const EffectStack> effects;
    // Grade of the Color page: its own stage on top of the effects (not a
    // node of them), shared like the effects. Null = neutral.
    std::shared_ptr<const ColorGrade> grade;
    // Transition from the clip that ends where this one starts on the same
    // track: style and length in frames, centred on the cut (0 = hard cut).
    // Inactive without that neighbour; shortened to what both clips cover
    // (TimelineModel::transitionWindow). Checked by TimelineEffectRules.
    TransitionStyle transition;
    int transitionFrames = 0;
    // Fades at the clip's start and end, in frames (0 = none), clamped to
    // the clip length. DipToBlack: from / to black, after the clip effects.
    // Every other kind is a transition with what lies below the clip: the
    // next video track with a clip there, else nothing (transparent).
    int fadeInFrames = 0;
    int fadeOutFrames = 0;
    TransitionStyle fadeIn{TransitionKind::DipToBlack};
    TransitionStyle fadeOut{TransitionKind::DipToBlack};
    // Markers (sorted by sourceFrame); both halves of a split keep them.
    std::vector<ClipMarker> markers;

    int endFrame() const noexcept {
        return startFrame + durationFrames;
    }
    // Linked clips show the same material: one source, or angles of one group.
    // Their common time is that of the source or of the group.
    bool sharesMaterial(const TimelineClip& other) const noexcept {
        return multicam.group == other.multicam.group && (multicam.group != 0 || sourcePath == other.sourcePath);
    }
    int materialFrame() const noexcept { return sourceStartFrame + multicam.offset; }
    // Exact source time shown at `timelineFrame` (may lie outside the clip).
    RationalTime sourceTimeAt(int timelineFrame, const FrameRate& timelineRate) const {
        return sourceTimeAt(timelineRate.timeOfFrame(static_cast<std::int64_t>(timelineFrame) - startFrame), timelineRate);
    }
    // The same at `time` since the start of the clip.
    RationalTime sourceTimeAt(const RationalTime& time, const FrameRate& timelineRate) const {
        const RationalTime at = time + timelineRate.timeOfFrame(sourceStartFrame);
        return retime.isNeutral() ? at : retime.sourceTime(at, timelineRate.frameDuration(), sourceLength());
    }
    // How loud a clip with sound is; keys at timeline frames.
    LevelAutomation volume() const;
    RationalTime sourceLength() const {
        return sourceRate.isValid() ? sourceRate.timeOfFrame(sourceFrameCount) : RationalTime();
    }
};

// A transition on the timeline: `frames` frames from `start`, from the
// outgoing to the incoming clip. Empty (frames 0) = none.
struct TransitionWindow {
    const TimelineClip* outgoing = nullptr;
    const TimelineClip* incoming = nullptr;
    int start = 0;
    int frames = 0;

    bool contains(int frame) const noexcept {
        return frames > 0 && frame >= start && frame < start + frames;
    }
    // Share of the incoming clip: (i + 1) / (frames + 1) for the i-th frame,
    // so neither end shows one clip alone and the cut sits at one half.
    float incomingWeight(int frame) const noexcept {
        return static_cast<float>(frame - start + 1) / static_cast<float>(frames + 1);
    }
    // Change of that share per frame.
    float step() const noexcept { return 1.0F / static_cast<float>(frames + 1); }
};

// The pictures of one timeline frame: the clip at the frame on the first
// shown video track that has one, and its transition partner with its share.
struct TimelineFrameLayers {
    const TimelineClip* primary = nullptr;
    const TimelineClip* secondary = nullptr;
    float secondaryWeight = 0.0F;
    TransitionStyle transition;
    float transitionStep = 0.0F; // progress per frame
    // The secondary is the incoming clip (the frame is before the cut).
    bool secondaryIncoming = false;
    // What shows where they leave room, from the top down; ends with the first
    // clip that covers everything. Empty as long as the clips above do.
    struct Below {
        const TimelineClip* clip = nullptr;
        // Of its source, in frames of the timeline rate.
        std::int64_t sourceFrame = 0;
    };
    std::vector<Below> below;
    // A fade with no clip below: the primary meets a transparent picture
    // (`secondary` is null).
    bool overNothing = false;
    // The captions that show in the picture (null: none), and the one of the frame.
    const CaptionTrack* captions = nullptr;
    int caption = -1;

    bool hasTransition() const noexcept { return secondary || overNothing; }
};

// A move of several clips at once: along the timeline, and by whole tracks for
// those on tracks of `type`.
struct ClipsMove {
    int distance = 0;
    TimelineTrackType type = TimelineTrackType::Video;
    int trackSteps = 0;
};

struct ClipSet; // TimelineClipboard.h
struct ClipAttributes;

// The timeline: any number of tracks, the clips on them, markers, selection,
// playhead and In/Out. Copies are independent. Not thread-safe; a copy that is
// only read may be read by several threads once lanes() was called on it.
class TimelineModel final {
public:
    // Default length of clips without a known duration (stills).
    static constexpr int DefaultClipSeconds = 5;

    TimelineModel();
    // A timeline of these clips (ids below 0 get one), e.g. for an export.
    static TimelineModel of(std::vector<TimelineClip> clips, TimelineTracks tracks = startingTracks(),
                            const FrameRate& rate = FrameRate(24, 1));
    // What a new project starts with. Projects from before tracks could be
    // added have exactly these, with these ids.
    static TimelineTracks startingTracks();

    // --- Tracks. Positions count from 0 within one type, from the top.
    const TimelineTracks& tracks() const noexcept { return tracks_; }
    void setTracks(TimelineTracks tracks); // names and order are put right
    const TimelineTrack* trackById(int id) const noexcept;
    const TimelineTrack* trackAt(TimelineTrackType type, int position) const noexcept;
    int trackCount(TimelineTrackType type) const noexcept;
    int trackPosition(int id) const noexcept; // -1: unknown
    bool isVideoTrack(int id) const noexcept;
    bool isVideoClip(const TimelineClip& clip) const noexcept { return isVideoTrack(clip.trackId); }
    // The new track's id. Position -1: behind the last one of its type.
    int addTrack(TimelineTrackType type, int position = -1);
    // Makes tracks until there are `count` of the type; how many were made.
    int ensureTracks(TimelineTrackType type, int count);
    // With its clips. Not a locked one, nor the last one of its type.
    bool removeTrack(int id);
    bool moveTrack(int id, int position);
    bool setTrackSwitch(int id, TrackSwitch which, bool on) noexcept;
    // A name of its own, which it keeps wherever it goes; empty: back to its
    // place ("V3").
    bool renameTrack(int id, const std::string& name);
    bool isTrackLocked(int trackId) const noexcept;

    // The hot arrays (TimelineLanes), built again here after an edit.
    const TimelineLanes& lanes() const;

    // Timeline timebase; all frame positions are frames of this rate.
    const FrameRate& frameRate() const noexcept;
    // Changes the timebase and rescales every clip, the playhead and the
    // in/out points to the nearest frame of the new rate (boundaries shared
    // by neighbouring clips stay shared). Invalid rates are ignored.
    void setFrameRate(const FrameRate& rate);
    int defaultClipDuration() const noexcept;
    // Timeline frames covered by `duration` (rounded up, at least 1).
    int framesForDuration(const RationalTime& duration) const noexcept;
    // Frames the (retimed) source of `clip` offers; stills and unknown lengths
    // are endless (INT_MAX).
    int availableFrames(const TimelineClip& clip) const noexcept;
    // Another speed or direction: the clip keeps the stretch of the source it
    // shows, from its start on, as far as the next clip leaves room; keys and
    // markers stay on their pictures. Sound keeps its pace, so the clip is
    // no longer linked to it.
    bool setClipRetime(int id, const ClipRetime& retime);

    bool setClipLook(int id, std::shared_ptr<const EffectInstance> look) noexcept;
    // The whole picture of a file (as shown), and whether it has transparent
    // parts: what lies below shows there and beside it.
    void setSourcePicture(const std::string& sourcePath, const PictureShape& shape, bool seeThrough);
    bool setClipSource(int id, const FrameRate& sourceRate,
                       std::int64_t sourceFrameCount) noexcept;

    int addClip(std::string sourcePath, int trackId, int startFrame,
                int durationFrames = -1); // -1 = defaultClipDuration()
    // --- Selection: any number of clips, one of which is the primary (what
    // inspector and pages show). These set it to one clip or none.
    bool selectClip(int id) noexcept;
    void clearSelection() noexcept;
    // Ids, sorted; the primary is one of them.
    const std::vector<int>& selection() const noexcept { return selection_; }
    bool isSelected(int id) const noexcept;
    // Unknown ids are left out. The primary: `primary` if it is among them,
    // else the one before, else the first.
    void setSelection(std::vector<int> ids, int primary = -1);
    void toggleSelected(int id);
    // The clips that reach into [from, to) on these tracks.
    std::vector<int> clipsWithin(int from, int to, const std::vector<int>& trackIds) const;
    // These and the clips linked to them that show the same time.
    std::vector<int> withLinked(const std::vector<int>& ids) const;
    // All of them (sorted ids) or none; clips that are not moved stay as they
    // are. Costs a binary search per clip.
    bool canMoveClips(const std::vector<int>& ids, const ClipsMove& move) const;
    bool moveClips(const std::vector<int>& ids, const ClipsMove& move);
    // What of the selection is on tracks that are not locked.
    bool removeSelection();
    // One right after the other, in the order they begin and from where the
    // first one does; linked clips stay together. All of them (sorted ids) or
    // none: something else is in the way, or a track is locked.
    bool packClips(const std::vector<int>& ids);

    // --- Copies of clips (TimelineClipboard.h). Onto the tracks they came
    // from, by position; missing ones are made. The copies are selected.
    EditResult pasteClips(const ClipSet& clips, SourceEdit edit, int frame);
    // Number of clips that got something.
    int pasteAttributes(const std::vector<int>& ids, const ClipSet& from, const ClipAttributes& which);
    // Pasting them there would neither cut nor cover anything.
    bool hasRoomFor(const ClipSet& clips, int frame) const;

    const TimelineClip* clipAtFrame(int frame, int trackId) const noexcept;
    // On any track, the first one from the top.
    const TimelineClip* clipAtFrame(int frame) const noexcept;
    int selectClipAtFrame(int frame, int trackId) noexcept;
    const TimelineClip* clipById(int id) const noexcept;
    const TimelineClip* selectedClip() const noexcept;
    const std::vector<TimelineClip>& clips() const noexcept;

    bool trimLeft(int id, int newStartFrame) noexcept;
    bool trimRight(int id, int newEndFrame) noexcept;
    bool trimLinkedLeft(int id, int newStartFrame) noexcept;
    bool trimLinkedRight(int id, int newEndFrame) noexcept;
    bool moveClip(int id, int trackId, int newStartFrame) noexcept;
    bool moveLinkedClip(int id, int trackId, int newStartFrame);
    bool setClipSourceStartFrame(int id, int sourceStartFrame) noexcept;
    bool setClipEffects(int id, std::shared_ptr<const EffectStack> effects) noexcept;
    bool setClipGrade(int id, std::shared_ptr<const ColorGrade> grade) noexcept;
    // Stored as given (>= 0); the window is clamped when it is evaluated.
    bool setClipTransition(int id, const TransitionStyle& style, int frames) noexcept;
    // Fade in / out of a clip (>= 0, stored as given).
    bool setClipFades(int id, int fadeInFrames, int fadeOutFrames) noexcept;
    bool setClipFadeStyles(int id, const TransitionStyle& in, const TransitionStyle& out) noexcept;
    // Replaces the markers of a clip (sorted by source frame; frames >= 1).
    bool setClipMarkers(int id, std::vector<ClipMarker> markers);
    // How the frames are numbered for the user and in files; of the project's
    // settings, no edit.
    TimecodeCount timecode() const { return TimecodeCount::of(frameRate_, dropFrame_, timecodeStart_); }
    void setTimecode(bool dropFrame, const QString& start) {
        dropFrame_ = dropFrame;
        timecodeStart_ = start;
    }
    void setTimecode(const TimelineModel& other) { setTimecode(other.dropFrame_, other.timecodeStart_); }
    // Never null. An edit replaces the track; copies of the timeline share it.
    const std::shared_ptr<const CaptionTrack>& captions() const noexcept { return captions_; }
    void setCaptions(CaptionTrack captions);
    // Markers of the timeline, sorted. An edit that moves everything behind it
    // (Insert, Ripple) takes them and the captions along.
    const std::vector<ClipMarker>& markers() const noexcept { return markers_; }
    void setMarkers(std::vector<ClipMarker> markers);
    bool setClipDisabled(int id, bool disabled) noexcept;
    bool setClipColour(int id, int colour) noexcept;

    // Markers of `clip` inside its current range, as timeline frames:
    // (timeline frame of the start, visible length).
    static std::vector<std::pair<int, int>> visibleMarkerRanges(const TimelineClip& clip);
    // Longest transition into `id` that both clips cover; 0 without a
    // neighbour that ends where `id` starts.
    int maximumTransition(int id) const noexcept;
    // Longest transition of which no more than `outgoing` frames lie before
    // the cut and `incoming` behind it.
    static int longestTransition(int outgoing, int incoming,
                                 TransitionAlignment alignment = TransitionAlignment::Center) noexcept;
    // Clip on the same track that ends where `clip` starts / starts where it
    // ends, or null.
    const TimelineClip* previousAdjacentClip(const TimelineClip& clip) const noexcept;
    const TimelineClip* nextAdjacentClip(const TimelineClip& clip) const noexcept;
    // The window of `incoming` (clamped), empty if inactive.
    TransitionWindow transitionWindow(const TimelineClip& incoming) const noexcept;
    // Layers of `frame` over the shown video tracks (export and viewer share
    // this rule).
    TimelineFrameLayers layersAt(int frame) const;
    // Hit test at a timeline frame (the playhead): the shown video clips that
    // cover `frame`, in stacking order from the top, i.e. the clip the
    // viewer shows first, then the ones hidden below it. Empty if none.
    std::vector<const TimelineClip*> videoStackAt(int frame) const;
    // The first of videoStackAt(), or null: the one to edit.
    const TimelineClip* topVideoClipAt(int frame) const noexcept;
    // The one the viewer and the export start from: the topmost that can be
    // seen (LayerLook::isHidden), null if none can.
    const TimelineClip* shownVideoClipAt(int frame) const;
    // The first frame after `frame`, up to `last`, where a clip at `frame`
    // comes into sight or goes by its keys and the shown one changes; else -1.
    int nextShownByKeys(int frame, int last) const;
    // The timeline format, which decides what lies outside the picture.
    void setCanvas(const QSize& canvas) { canvas_ = canvas; }
    // Two clips of one source and range: picture and sound, or two of its
    // audio streams. A clip that has no group joins the other one's.
    bool linkClips(int firstId, int secondId) noexcept;
    bool setClipLinkGroupId(int id, int linkGroupId) noexcept;
    // The linked clips on the other tracks that show this
    // TimelineClip::materialFrame().
    std::vector<int> linkedClipsAt(int id, int materialFrame) const;
    int splitSelectedAt(int frame);

    // Places a source at `frame` (TimelineEdits.h) on the patched tracks;
    // tracks that are missing are made. Nothing changes if there is a problem.
    EditResult placeSource(SourceEdit edit, const SourceRange& source, const SourcePatch& patch, int frame);
    // Starts a trim of the clip (its start or end; Slip and Slide: the whole
    // clip), with its linked partner. Nothing if that trim is not possible
    // there. applyTrim moves it to a distance from where it began, clamped,
    // with the timeline markers behind a Ripple, and returns that; only the
    // model's other edits end a session.
    std::optional<TrimSession> beginTrim(TrimTool tool, int clipId, bool atStart, bool linked) const;
    int applyTrim(TrimSession& session, int distance) noexcept;
    bool removeClipsFromSourcePath(const std::string& sourcePath) noexcept;
    // Another angle of a multicam group.
    struct Angle {
        std::string sourcePath;
        int offset = 0; // group time of its first frame, in frames of the timeline
        FrameRate sourceRate{0, 1};
        std::int64_t sourceFrameCount = 0;
        int duration = 0; // in frames of the timeline
    };
    enum class AngleProblem { None, Locked, Retimed, NotRecording };
    // An ordinary clip becomes one of the group (`of` its file), with the clips
    // linked to it that show the same file.
    void joinMulticam(int id, const MulticamRef& of);
    // The clip shows it from `frame` on, at the same time of the group; a cut
    // there unless the clip begins with it. If the recording ends before the
    // clip, the rest keeps the angle it had.
    AngleProblem switchAngle(int id, int frame, const Angle& angle);
    // The recording `sourcePath` of the group began `frames` later than was
    // thought: its clips keep their place and show that much earlier frames.
    struct AngleShift {
        int shifted = 0;
        int stuck = 0; // no such frames in the file, or a locked track
    };
    AngleShift shiftAngle(int group, const std::string& sourcePath, int frames);
    // Media under another name, old to new: clips and media nodes in their
    // effects follow. False: none of them is used here.
    bool replaceSources(const QHash<QString, QString>& names);
    void clear() noexcept;

    int totalFrames() const noexcept;
    int playheadFrame() const noexcept;
    void setPlayheadFrame(int frame) noexcept;
    // While something is recorded the playhead may go on behind the last clip,
    // up to `frame`; 0: no further than the clips.
    void setOpenEnd(int frame) noexcept;
    int stepFrames(int amount) noexcept;
    void stop() noexcept;
    int inPointFrame() const noexcept;
    int outPointFrame() const noexcept;
    void setInPointFrame(int frame) noexcept;
    void setOutPointFrame(int frame) noexcept;
    TimelineMarks marks() const noexcept { return {inPointFrame_, outPointFrame_}; }

    // Does a recorded edit again (forward) or takes it back. Defined with
    // TimelineChange.
    void apply(const TimelineChange& change, bool forward);

private:
    TimelineClip* mutableClipById(int id) noexcept;
    // The clip if its track is not locked: what edits start from.
    TimelineClip* editableClipById(int id) noexcept;
    // Around every change of clips or tracks: the lanes are outdated from its
    // begin on, and what is asked before its end is built from scratch.
    class Edit;
    // Clips on other, unlocked tracks linked to exactly this range.
    // (`samePlace` false: of the source, they may lie elsewhere).
    std::vector<const TimelineClip*> linkedPeers(const TimelineClip& clip, bool samePlace = true) const;
    const TimelineClip* clipOfSlot(int slot) const noexcept {
        return slot < 0 ? nullptr : &clips_[static_cast<std::size_t>(lanes_.clipIndex(slot))];
    }
    void fadeOverBelow(int frame, TimelineFrameLayers* layers) const;
    bool showsBelow(const TimelineClip& clip) const;
    // The topmost clip from this lane on that can be seen.
    const TimelineClip* shownFrom(int frame, int lane) const;
    bool isHidden(const TimelineClip& clip, int frame) const;
    void addBelow(int frame, TimelineFrameLayers* layers) const;
    TimelineFrameLayers clipLayersAt(int frame) const;
    void moveCaptions(const std::shared_ptr<const CaptionTrack>& from, const TimeShift& shift);
    // Ends every edit of the tracks: puts the video tracks first, names each
    // by its place and checks the rules everything else relies on (ids of
    // their own, a name for each, "V1" .. "Vn" without a gap). A broken one is
    // a mistake in this class: std::logic_error.
    void settleTracks();
    // The new right half, or -1.
    int splitClip(int id, int frame);
    void setAngle(TimelineClip& clip, const Angle& angle);
    struct TrackRange {
        int trackId;
        int from;
        int to;
    };
    // Empties these ranges, which do not overlap; clips across an end keep
    // the rest. One pass over the clips.
    void clearRanges(std::vector<TrackRange> ranges);
    // Time for an insert: what lies behind `frame` on the unlocked tracks
    // moves, with timeline markers and captions.
    void openGap(int frame, int duration);
    // The one selected clip; -1: none.
    void selectOnly(int id) noexcept;
    // Clips that went away are no longer selected.
    void settleSelection() noexcept;
    EditResult replaceClip(const SourceRange& source, int trackId, int frame);
    bool canPlaceClip(int id, int trackId, int startFrame, int endFrame) const noexcept;

    TimelineTracks tracks_;
    std::vector<TimelineClip> clips_;
    mutable TimelineLanes lanes_;
    mutable bool lanesOutdated_ = true;
    int openEdits_ = 0;
    std::vector<ClipMarker> markers_;
    std::shared_ptr<const CaptionTrack> captions_ = std::make_shared<const CaptionTrack>();
    struct SourcePicture {
        std::string path;
        PictureShape shape;
        bool seeThrough = false;
    };
    const SourcePicture* sourcePicture(const std::string& path) const noexcept;
    std::vector<SourcePicture> sourcePictures_; // sorted by path
    QSize canvas_{1920, 1080};
    int selectedClipId_ = -1;    // the primary
    std::vector<int> selection_; // sorted, holds the primary
    int nextTrackId_ = 1;
    int nextClipId_ = 1;
    int nextLinkGroupId_ = 1;
    int playheadFrame_ = 0;
    int openEnd_ = 0;
    int inPointFrame_ = 0;
    int outPointFrame_ = 0;
    FrameRate frameRate_{24, 1};
    bool dropFrame_ = true;
    QString timecodeStart_;
};
