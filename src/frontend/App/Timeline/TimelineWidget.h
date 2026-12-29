#pragma once

#include "CaptionLane.h"
#include "TimelineEffectRules.h"
#include "ClipSet.h"
#include "TimelineJson.h"
#include "TimelineModel.h"
#include "TimelineHistory.h"
#include "Tools/CutTool.h"
#include "Tools/TimelineSnapEngine.h"
#include "PlaybackClock.h"
#include "VisualRowMap.h"
#include "backend/Audio/Spatial/ChannelLayoutDescriptor.h"

#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

#include <array>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <utility>

class QLabel;
class QButtonGroup;
class QPushButton;
class QSlider;
class QTimer;
class QMenu;
class TimelineView;
class TimelineCanvas;
class AudioPeakCache;
struct AudioPeaks;
struct LaneBin;
struct LiveTake;
struct MulticamGroup;
class MulticamGroups;

class TimelineWidget final : public QWidget {
public:
    using FrameChangedHandler = std::function<void(const QImage&, int, bool)>;
    using StatusHandler = std::function<void(const QString&)>;
    using AudioPlaybackHandler =
        std::function<void(const std::vector<TimelineClip>&, int, bool)>;
    // Which source frame(s) to show: exact mapping of the playhead into the
    // clip's own timebase (see FrameRateConversion).
    struct SourceFrameRequest {
        SourceFrameMapping mapping;
        FrameRate sourceRate;
    };
    using VideoPlaybackHandler =
        std::function<void(const QString&, const SourceFrameRequest&, double speed)>; // 0 = still
    using ProjectChangedHandler = std::function<void()>;
    // What was edited in a clip whose place stayed.
    enum class ClipPart { Look, Graph, Grade, Fades };
    using ClipEditedHandler = std::function<void(const std::vector<int>& clipIds, ClipPart part)>;
    // A clip was clicked: the selection for editing and VFX.
    using ClipActivatedHandler = std::function<void(int clipId)>;

    explicit TimelineWidget(QWidget* parent = nullptr);

    // `seeThrough`: the picture has transparent parts; clips below show there.
    // `shape`: of its format; unknown = the whole image.
    void registerImageMedia(const QString& path, const QImage& image, bool seeThrough = false, const PictureShape& shape = {});
    // Composition clips (the Composition tool of the Effects library dropped
    // onto a video track): a generator clip with the source CompositionSource,
    // a transparent picture of the timeline format (setCompositionSize), so
    // viewer, transitions and export treat it like a still. Its node graph
    // (the clip effects, Media In = that transparent picture) makes the
    // picture. Not a Media Bin item; the project keeps it as a clip.
    static constexpr const char* CompositionSource = CompositionSourcePath;
    static bool isComposition(const std::string& sourcePath);
    // Name shown for a clip source: the file name, "Composition" for one.
    static QString sourceName(const std::string& sourcePath);
    void setCompositionSize(const QSize& size);
    // What a clip is called: a title its words, else sourceName().
    static QString clipName(const TimelineClip& clip);
    // The new clip id, or -1 (not a video track, no room there). `title`: a
    // StackTemplates id whose stack the clip starts with.
    int addCompositionClip(int trackId, int startFrame, const QString& title = {});
    // A title or template: onto the clip at that place, on top of what it shows, or as
    // a composition clip of its own where there is none.
    void dropTemplate(int trackId, int frame, const QString& preset);
    // `audioStreams`: separate streams of the file, each a clip of its own.
    void registerAudioMedia(const QString& path, qint64 durationMs, int audioStreams = 1);
    // Waveforms of the audio clips: the peak cache of the music editor
    // (requested per source on first paint, drawn per pixel column with
    // AudioPeaks::peakBetween, so the detail follows the zoom).
    void setPeakCache(AudioPeakCache* cache);
    // Peaks of `path` without a cache. Tests.
    void setAudioPeaksForTesting(const QString& path, std::shared_ptr<const AudioPeaks> peaks);
    // sourceRate/sourceFrameCount: the media's own timebase and length
    // (count 0 = unknown). Clips are clamped to the source length.
    void registerVideoMedia(const QString& path, const FrameRate& sourceRate,
                            std::int64_t sourceFrameCount, int audioStreams = 0, bool seeThrough = false,
                            const PictureShape& shape = {});
    // Timeline timebase and the rule for sources with another rate.
    void setFrameRate(const FrameRate& rate);
    const FrameRate& frameRate() const noexcept;
    // TimelineModel::timecode().
    void setTimecode(bool dropFrame, const QString& start);
    void setFrameRateConversion(FrameRateConversion conversion);
    FrameRateConversion frameRateConversion() const noexcept;
    // Exact source request for `clip` at `timelineFrame`.
    SourceFrameRequest sourceFrameRequest(const TimelineClip& clip, int timelineFrame) const;
    // The video shown right after the next cut, when that cut is at most
    // `withinFrames` after the playhead (decoder prefetch); path empty if none.
    struct UpcomingVideo {
        QString path;
        SourceFrameRequest request;
        int cutFrame = -1;
    };
    UpcomingVideo upcomingVideo(int withinFrames) const;
    void clearMediaRegistry();
    void removeMedia(const QString& path);
    // Media under another name, old to new: clips and media nodes follow (the
    // same pictures under other settings, or in another folder). Undo starts anew.
    void replaceMedia(const QHash<QString, QString>& names);
    const std::vector<TimelineClip>& clips() const noexcept;
    int totalFrames() const noexcept;
    // Frame under the playhead (the cursor of the timeline).
    int playheadFrame() const noexcept;
    // Moves the playhead (keyframe jumps of the Effects page).
    void seekToFrame(int frame) { setPlayheadFrame(frame); }
    QHash<QString, QImage> stillMedia() const;
    // Own rate and length of every registered video (media nodes map their
    // time onto it, TimelineComposer::mediaFrame).
    QHash<QString, MediaTimebase> mediaTimebases() const;
    // Everything an edit of the timeline changes, and where it is looked at.
    struct State {
        TimelineModel model;
        TimelineHistory::Mix mix = std::make_shared<const AudioMix>();
        TimelineJson::Targets targets;
        std::optional<TimelineHistory> history; // none: undo starts here
        double zoom = 0.0;                      // px per frame, 0: all of it is shown
        QPoint scroll;
    };
    // Shows another timeline and hands back the one that was there. Clips and
    // steps of undo are moved, not copied. The registered media stay; what is
    // known about them is told to the clips that come in.
    State exchange(State next);
    // As a project saves it.
    TimelineJson::Targets targets() const noexcept { return {videoPatch_, audioPatch_}; }
    // Clips of a saved timeline (TimelineJson); without `editing` on the
    // starting tracks. Clip frames are in `frameRate`; an invalid one keeps
    // the current rate. On success the timeline adopts it.
    bool loadClips(const QJsonArray& clips, QString* errorMessage = nullptr,
                   const FrameRate& frameRate = FrameRate(0, 1), const QJsonObject& editing = {});
    // Above the tools: the tabs of the timelines. Taken over.
    void setHeader(QWidget* header);
    void setFrameChangedHandler(FrameChangedHandler handler);
    void setStatusHandler(StatusHandler handler);
    void setAudioPlaybackHandler(AudioPlaybackHandler handler);
    void setVideoPlaybackHandler(VideoPlaybackHandler handler);
    void setVideoPlaybackReady(bool ready);
    // Asks the handlers for the frame at the playhead again.
    void requestCurrentFrame() { notifyFrameChanged(); }
    // Stops picture, sound and clock where they are (true) and goes on from
    // there (false) while playback stays on: the host waits for something.
    // isPlaying() is false meanwhile.
    void setPlaybackHeld(bool held);
    bool isPlaybackHeld() const noexcept { return playbackHeld_; }
    // Playing, held or still buffering: until someone stops it or it is over.
    bool isPlaybackActive() const noexcept { return playbackActive_; }
    void setProjectChangedHandler(ProjectChangedHandler handler);
    // Instead of the project handler for setClipLook(), -Effects(), -Grade()
    // and -FadeFrames(): every value of a dragged slider comes through here, so
    // the host refreshes what shows this part and nothing else.
    void setClipEditedHandler(ClipEditedHandler handler) { clipEditedHandler_ = std::move(handler); }
    void setClipActivatedHandler(ClipActivatedHandler handler);
    // A clip or the header of its track was clicked (audio: the track to be
    // shown in the room).
    void setTrackActivatedHandler(std::function<void(int trackId)> handler) {
        trackActivatedHandler_ = std::move(handler);
    }
    // A file dropped onto a track that is not in the project yet (dragged in
    // from the file manager): the owner imports it (bin, timebase, length)
    // and returns its name there, empty if it is no media; the clip is then
    // placed like one from the bin.
    using MediaImportHandler = std::function<QString(const QString& path)>;
    void setMediaImportHandler(MediaImportHandler handler);
    // Installs the master clock (nullptr = internal wall clock). Not owned.
    void setPlaybackClock(PlaybackClock* clock);
    bool isAudioClockMaster() const;
    bool isPlaying() const noexcept;
    // Source time (µs) of the video clip under the playhead, derived from
    // the master clock. -1 while not playing or without a video clip.
    qint64 videoSourceClockUs();
    void setFormatSummary(const QString& summary);
    void stepFrames(int amount);

    // --- Selected clips (TimelineWidgetClips.cpp). Every edit takes all of
    // them and is one step of undo; with the link button on the clips linked
    // to them go along, except for removeSelection(). A selected fade or
    // transition is what that removes, and only it.
    // One step of Undo from outside (a script): `edit` changes a copy; false, and
    // nothing has happened. Not while something is dragged.
    bool applyEdit(const QString& name, const std::function<bool(TimelineModel&)>& edit);
    // All of a file of the bin; none: unknown, or its length is.
    std::optional<SourceRange> sourceOf(const QString& path) const;
    void removeSelection();
    // One right after the other, in the order they begin.
    void packSelection();
    void setSelectionColour(int colour); // TimelineClip::colour
    void selectClips(std::vector<int> ids);
    void selectAllClips();
    // Everything from the selected clip at the playhead on, else from the
    // playhead on.
    void selectForward();
    void copySelection();
    void cutSelection();
    // What is on the clipboard, at the playhead, onto the tracks it came from.
    // Insert moves what follows, Overwrite replaces what is there.
    bool pasteClips(SourceEdit edit);
    // Behind the selection; what is in the way moves.
    void duplicateSelection();
    // Of the first copied clip to the selected ones.
    void pasteAttributes(const ClipAttributes& which);
    void askPasteAttributes();
    // The project whose multicam groups the clips refer to; copied clips keep
    // the reference only within it.
    void setProjectKey(std::uint64_t key) noexcept { projectKey_ = key; }
    // Whether a video that turns out to have sound gives it to its clips that
    // have none beside them: those placed before the file was read, and those
    // of projects older than separate sound. Off where the clips are complete;
    // a sound the user removed would come back.
    void setCompletesSound(bool on) noexcept { completesSound_ = on; }
    // --- Multicam (TimelineWidgetMulticam.cpp).
    // The group from its first angle on, with the sound of the chosen one.
    bool placeMulticam(const MulticamGroup& group);
    // The topmost clip at the playhead that shows an angle, also below a title,
    // and one that came from the bin: its file is in a group, which is enough.
    struct MulticamClip {
        const TimelineClip* clip = nullptr; // null: none
        MulticamRef of;
        qint64 timeUs = 0; // of the group, at the playhead
    };
    MulticamClip multicamClipAtPlayhead(const MulticamGroups& groups) const;
    // It shows another angle, from the playhead on or all of it. While playing
    // the playback goes on. One step of undo.
    bool switchAngle(const MulticamClip& at, const MulticamGroup& group, int index, bool wholeClip);
    // TimelineModel::shiftAngle(), one step of undo.
    void shiftAngle(const MulticamClip& at, const QString& path, int frames);

    // A clip that is off is neither shown, heard nor exported.
    void toggleSelectionDisabled();
    // A mouse drag is going on.
    bool isDragging() const;

    // Edits inside one clip. The model has them at once; the undo step is made
    // when the edit is over (holdEdit), so a drag costs no look at the history.
    bool setClipEffects(int clipId, std::shared_ptr<const EffectStack> effects);
    // Grade of the Color page; null = neutral.
    bool setClipGrade(int clipId, std::shared_ptr<const ColorGrade> grade);
    // Of any number of clips, each with its new value: one step of undo. False
    // if none changed.
    template<typename Value>
    using PerClip = std::vector<std::pair<int, Value>>;
    struct FadeFrames {
        int in = 0;
        int out = 0;
    };
    bool setClipLooks(const PerClip<std::shared_ptr<const EffectInstance>>& looks);
    bool setClipRetimes(const PerClip<ClipRetime>& retimes);
    bool setClipFadeFrames(const PerClip<FadeFrames>& fades); // clamped to what fits
    // Another clip was clicked, or more is known about a sound (its channels).
    void setClipSelectionHandler(std::function<void()> handler) { clipSelectionHandler_ = std::move(handler); }
    ChannelLayoutDescriptor trackChannels(int trackId) const;
    // Markers of a clip (tracking results, notes); shown on the clip.
    bool setClipMarkers(int clipId, std::vector<ClipMarker> markers);
    // The captions of the timeline. `merges`: with the step before, if that has the
    // same name (typing, a slider).
    const CaptionTrack& captions() const noexcept { return *model_.captions(); }
    void setCaptions(CaptionTrack captions, const QString& edit, bool merges = false);
    int selectedCaption() const noexcept { return selectedCaption_; } // -1: none
    void selectCaption(int index);
    struct CaptionHandlers {
        std::function<void()> changed; // other captions, or another one is selected
        std::function<void()> opened;  // one was double-clicked
    };
    void setCaptionHandlers(CaptionHandlers handlers) { captionHandlers_ = std::move(handlers); }
    // Markers at the playhead: of the timeline, or on the selected clip. A
    // second one at the same frame is not made; the playback goes on.
    const std::vector<ClipMarker>& markers() const noexcept { return model_.markers(); }
    void addMarker(bool onClip);
    // Asks for note, colour and duration of the marker at the playhead (the
    // selected clip's first).
    void editMarker();
    // The playhead to the next (1) / previous (-1) marker of the timeline or
    // of a clip.
    void jumpToMarker(int direction);
    // Typed timecode (parseTimecode): goes there or moves the selected clip.
    // The text being typed is shown in place of the position; null = over.
    void enterTimecode(const QString& text, bool moveClip);
    void showTimecodeEntry(const QString& text);

    // Undo and redo (Ctrl+Z, Ctrl+Y) of every edit of the timeline, the node
    // graphs, the grades and the audio mix, in one order.
    void undo() { stepHistory(false); }
    void redo() { stepHistory(true); }
    // With the edit in hand, which is over by this.
    const TimelineHistory& history() {
        finishEdit();
        return history_;
    }
    // The edit in hand is over and a step of its own: the next one of its kind
    // does not join it, however soon it comes (a drag in the 3D view).
    void endEdit();
    // What is there now is where undo ends (a project was opened).
    void clearHistory();

    // The mix of the project, whose keys are shown on the audio tracks. The
    // host sets it whenever it changes; `edited`: by the user, recorded for
    // undo. The handler: an edit here moved keys, or undo brought back a mix.
    void setAudioMix(const AudioMix& mix, bool edited);
    void setMixChangedHandler(std::function<void(const AudioMix&)> handler) {
        mixChangedHandler_ = std::move(handler);
    }

    // --- Tracks. Each change is one step of undo.
    const TimelineModel& timeline() const noexcept { return model_; }
    // Lock; mute and solo: a video track is hidden (viewer and export), an
    // audio track has them in its strip of the mix.
    bool isTrackSwitched(int trackId, TrackSwitch which) const;
    void setTrackSwitch(int trackId, TrackSwitch which, bool on);
    // A name of its own; empty: named by its place again ("A2").
    bool renameTrack(int trackId, const QString& name);
    // The channels of an audio track one by one below it. A matter of this
    // view: neither saved nor an edit.
    void setTrackExpanded(int trackId, bool expanded);
    bool isTrackExpanded(int trackId) const;
    // Mutes (or solos) channel `channel` of the sources of a track, or takes
    // it back: an edit of the mix.
    void toggleChannel(int trackId, int channel, bool solo);
    // Peaks since the last call, for the meters of open tracks.
    void showChannelLevels(const std::map<int, std::array<float, MaxSourceChannels>>& levels);
    // The open tracks whose speakers have rows, for AudioMixer, and what it
    // measured on them since the last call; once per picture, also without.
    std::vector<int> outputTracks() const;
    void showOutputs(const std::vector<LaneBin>& bins, int sampleRate);

    // --- Recording (RecordController). The switch of an audio track and its
    // menu; the armed track (-1: none) with the peaks of its input.
    void setArmHandlers(std::function<void(int trackId)> toggle, std::function<void(int trackId, const QPoint&)> menu);
    void showArmed(int trackId, const std::array<float, 2>& input, bool recording);
    void showTake(const LiveTake* take); // null: over
    // Plays from `fromFrame`, also behind the last clip; what lies on the track
    // from `punchFrame` on is not heard. Until stopRecording().
    void startRecording(int trackId, int fromFrame, int punchFrame);
    void stopRecording();
    // An audio file as a clip in place of what was there.
    bool addRecording(const QString& path, int trackId, int startFrame, int duration);
    // Also while the picture is still loading.
    bool isPlaybackWanted() const noexcept { return playbackActive_; }

    // Zoom in px per frame (TimelineScale), around the playhead.
    void setZoom(double pixelsPerFrame);
    double zoom() const noexcept;
    void zoomToFit();
    // px, VisualRowMap::MinimumTrackHeight .. MaximumTrackHeight.
    void setTrackHeight(int pixels);
    int trackHeight() const noexcept;
    const VisualRowMap& rowMap() const noexcept;
    // The new track's id; position -1: the last of its type.
    int addTrack(TimelineTrackType type, int position = -1);
    bool removeTrack(int trackId); // with its clips and its strip
    bool moveTrack(int trackId, int position);
    // Tracks came, went or changed places (also by a drop, undo or a project).
    // Called at once, too.
    void setTracksChangedHandler(std::function<void()> handler) {
        tracksChangedHandler_ = std::move(handler);
        tracksChangedHandler_();
    }

    // Track the edits of the source monitor go to. Audio: the one with the
    // number of the video track unless another was chosen; -1: that track is
    // made by the edit.
    int targetTrack(TimelineTrackType type) const noexcept;
    void setTargetTrack(int trackId);
    // Fades and transitions of the Effects library (TimelineEffectRules):
    // what a drop on `edge` of `clipId` would do; applying it (if allowed)
    // moves the playhead onto the edge, so the viewer previews it, and
    // reports the verdict; removing takes the fade or transition off an edge.
    TimelineEffectDrop evaluateTimelineEffect(const TimelineEffect& effect, int clipId,
                                              ClipEdge edge) const;
    TimelineEffectDrop applyTimelineEffect(const TimelineEffect& effect, int clipId,
                                           ClipEdge edge);
    bool removeEdgeEffect(int clipId, ClipEdge edge);
    // Length of a dropped fade or transition: one second.
    int defaultEffectFrames() const noexcept;

    // A fade or transition on the timeline, selected by clicking it (its
    // parameters are edited in the Inspector).
    struct EdgeEffectSelection {
        int clipId = -1; // fades: the clip; transitions: the incoming clip
        ClipEdge edge = ClipEdge::Start;
        bool transition = false;
        bool valid() const noexcept { return clipId >= 0; }
        bool operator==(const EdgeEffectSelection& other) const noexcept {
            return clipId == other.clipId && edge == other.edge && transition == other.transition;
        }
        bool operator!=(const EdgeEffectSelection& other) const noexcept { return !(*this == other); }
    };
    struct EdgeEffectState {
        TimelineEffect effect;
        TransitionStyle style; // fades: DipToBlack or how the clip meets what is below
        int frames = 0;
        int maximumFrames = 0; // longest length that fits (TimelineEffectRules)
    };
    using EdgeEffectSelectionHandler = std::function<void()>;
    void setEdgeEffectSelectionHandler(EdgeEffectSelectionHandler handler);
    void selectEdgeEffect(const EdgeEffectSelection& selection);
    EdgeEffectSelection selectedEdgeEffect() const noexcept { return selectedEdgeEffect_; }
    // Kind and length of the effect at `selection`; nullopt if there is none.
    std::optional<EdgeEffectState> edgeEffectState(const EdgeEffectSelection& selection) const;
    // Changes the style and the length, clamped to 1 ..
    // maximumFrames. While dragging (finished = false) the project is not
    // yet marked changed. Returns the applied length, 0 if there is no effect.
    int setEdgeEffect(const EdgeEffectSelection& selection, const TransitionStyle& style, int frames,
                      bool finished = true);
    // Only tracks of `type` are shown (Audio page); nullopt = all.
    void setTrackFilter(std::optional<TimelineTrackType> type);
    // Selected clip, or -1.
    int selectedClipId() const noexcept;
    void toggleCutTool();
    // Snapping (N); the magnet button shows it.
    void toggleSnapping();
    // The next trim tool (T): Ripple, Roll, Slip, Slide. While one is active
    // a drag on a cut or clip trims with it; Escape during a drag undoes it.
    void cycleTrimTool();
    void setTrimTool(std::optional<TrimTool> tool);
    std::optional<TrimTool> trimTool() const noexcept { return trimTool_; }
    // The two pictures at the edit while a trim is dragged (trim viewer).
    struct TrimPreview {
        struct Picture {
            const TimelineClip* clip = nullptr; // null = no clip on this side
            int frame = 0;
        };
        TrimTool tool = TrimTool::Ripple;
        Picture outgoing;
        Picture incoming;
        int distance = 0; // frames dragged
    };
    // Null: the drag is over.
    using TrimPreviewHandler = std::function<void(const TrimPreview*)>;
    void setTrimPreviewHandler(TrimPreviewHandler handler) { trimPreviewHandler_ = std::move(handler); }

    // What a file offers (source monitor); nothing for unknown paths.
    struct MediaInfo {
        FrameRate rate{0, 1};        // invalid for stills
        std::int64_t frameCount = 0; // 0 = still or unknown
        bool video = false;
        bool audio = false;
        QImage still;
    };
    std::optional<MediaInfo> mediaInfo(const QString& path) const;
    // Insert, overwrite or replace at the playhead, into the target tracks.
    // The playhead ends behind the new clip, so the next edit continues there.
    bool placeSource(SourceEdit edit, const SourceSelection& selection);
    void setInPoint();
    void setOutPoint();
    void togglePlayback();
    void stopAndReset();
    // J-K-L: starts in `direction` (1, -1) or doubles the speed, up to 16x.
    static constexpr double MaximumShuttleSpeed = 16.0;
    void shuttle(int direction);
    // Stops where the playhead is.
    void pausePlayback() { stopPlayback(); }
    double playbackSpeed() const noexcept { return isPlaying() ? playbackSpeed_ : 0.0; }
    // Sound of the place the playhead is moved to (Shift+S).
    void setAudioScrubbing(bool enabled) noexcept { audioScrubbing_ = enabled; }
    bool audioScrubbing() const noexcept { return audioScrubbing_; }
    // The sound at the playhead, while nothing plays: it was moved by hand, or
    // the mix was changed there.
    void scrubAudio();

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    // Fade dragged at a clip handle (finished = mouse released).
    void dragClipFades(int clipId, int fadeInFrames, int fadeOutFrames, bool finished);
    // Start frame for a clip of `duration` dropped at `startFrame` on
    // `trackId`: the frame itself if free; dropped onto a clip, the first
    // place after it (and the clips right behind it) that fits; else -1.
    int freeStartFrame(int trackId, int startFrame, int duration) const;
    // Keeps the playhead visible while playing (page flip).
    void followPlayhead();
    void addMediaClip(const QString& path, int trackId, int startFrame);
    // What the registry knows about their media, told to all clips; true: some changed.
    bool informClips();
    bool fitClip(int clipId); // into the length of its media; true: it was too long
    // Registers the transparent picture of CompositionSource (format size).
    void registerComposition();
    void registerCompositionOfClips(); // if there are any
    void setPlayheadFrame(int frame, int trackId = -1);
    // The marker at the playhead, as (clip id or -1 = timeline, index).
    std::optional<std::pair<int, std::size_t>> markerAtPlayhead() const;
    const std::vector<ClipMarker>& markersOf(int clipId) const;
    void setMarkersOf(int clipId, std::vector<ClipMarker> markers);
    void dragCaption(const CaptionLane::Hit& hit, int distance);
    const QImage& captionGround();
    CaptionHandlers captionHandlers_;
    int selectedCaption_ = -1;
    std::shared_ptr<const CaptionTrack> shownCaptions_;
    std::shared_ptr<const CaptionTrack> draggedCaptions_; // before the drag
    QImage captionGround_;
    void refreshTimeline();
    void updateFrameDisplay();
    void updateTransportControls();
    void updateInOutDisplay();
    void notifyFrameChanged();
    // Top-most video clip at `frame` (the one the viewer shows), or null.
    const TimelineClip* videoClipAtFrame(int frame) const;
    bool isVideoMedia(const QString& path) const;
    void notifyAudioPlayback(bool playing);
    // The project changed; with a name it was an edit, recorded for undo.
    // `playheadBefore`: the edit moved the playhead itself.
    void notifyProjectChanged(const QString& edit = {}, bool merges = false, int playheadBefore = -1);
    bool recordEdit(const QString& edit, bool merges = false, int playheadBefore = -1);
    // An edit inside one clip that may go on: kept as the clip after it and
    // recorded by finishEdit() - TimelineHistory::MergeWindowMs after the last
    // value once no mouse button is held, or before anything else is recorded,
    // undone or shown of the history. `goesOn` false: a step of its own, now.
    void holdEdit(const std::vector<int>& clipIds, ClipPart part, const QString& label, bool goesOn = true);
    void finishEdit();
    void stepHistory(bool forward);
    void replaceMix(TimelineHistory::Mix mix);
    // The mix with the keys of these tracks moved along.
    AudioMix shiftedMix(const std::vector<TrackShift>& shifts) const;
    void dragAudioKey(int trackId, AudioTrackMix::Keys keys, int from, int to);
    // A drag on the canvas: it works on the model, its end records one edit.
    // The clips a drag takes along: the selection if it is on one of it.
    struct Grabbed {
        std::vector<int> ids; // sorted
        bool several = false; // more than one was selected
        int before = 0;       // frames from the first of them to the one held
        int after = 0;        // and from its start to the end of the last one
    };
    Grabbed grabClips(int clipId) const;
    void moveGrabbed(const TimelineClip& held, const TimelineTrack& target, int startFrame, bool finished);
    bool isLinkedEditing() const;
    // Sorted; with the linked ones if that is on.
    std::vector<int> linkedClips(const std::vector<int>& ids) const;
    void selectionEdited(); // shows it and tells the host
    void fillClipMenu(QMenu& menu, bool onClip, int frame);
    bool placeClips(ClipSet clips, SourceEdit edit, int frame, const QString& name);
    TimelineModel::Angle angleOf(const MulticamGroup& group, int index) const; // empty: not in the bin
    // Keys of the audio tracks go with an insert.
    void shiftMix(const TimeShift& shift);
    void beginDrag(const TimelineSnapEngine::Moving& moving, std::optional<TimelineTrackType> only,
                   const QString& name);
    void endDrag();
    void cancelDrag();
    // How far dragged edges are from a target; shows the guide there.
    int snapOffset(std::initializer_list<int> edges);
    // Where the edges ended up: the guide goes if none is on it.
    void confirmSnap(std::initializer_list<int> edges);
    void notifyStatus(const QString& message);
    void startPlayback(double speed);
    void stopPlayback();
    void startPlaybackClock();
    // Hands the clock everything on the audio tracks.
    void prepareClock();
    // The clips on the audio tracks that are not disabled.
    std::vector<TimelineClip> audioClips(bool atPlayhead) const;
    // Patch and track list to canvas and host after any change of the tracks.
    void showTracks();
    void tracksEdited(const QString& name);
    void openTrackMenu(int trackId, const QPoint& globalPosition); // -1: no track
    SourcePatch sourcePatch() const noexcept;
    void updatePlayButton();
    void advancePlayback();
    void trimClipLeft(int clipId, int frame);
    void trimClipRight(int clipId, int frame);
    void moveClip(int clipId, int trackId, int startFrame, bool finished);
    void cutAtFrame(int frame, int trackId);
    void setCutToolActive(bool active);
    // Scroll bars, zoom slider and its label after the canvas.
    void showView();
    void askTrackName(int trackId);
    bool beginTrim(int clipId, bool atStart);
    void moveTrim(int distance);
    void endTrim();
    void previewTrim();

    TimelineModel model_;
    struct MediaAsset {
        QImage image;
        TimelineTrackType type = TimelineTrackType::Video;
        FrameRate sourceRate{0, 1};        // invalid for stills
        std::int64_t sourceFrameCount = 0; // 0 = still or unknown
        int audioStreams = 0;
        PictureShape shape; // of the whole picture, as shown
        bool seeThrough = false;
    };
    // Length in timeline frames: exact source length on the timeline grid
    // (rounded up); default length for stills; 0 for audio still loading.
    int mediaDurationFrames(const MediaAsset& media) const;
    FrameRateConversion frameRateConversion_ = FrameRateConversion::Hold;

    QHash<QString, MediaAsset> mediaAssets_;
    QSize compositionSize_{1920, 1080};
    TimelineCanvas* canvas_ = nullptr;
    QTimer* playbackTimer_ = nullptr;
    TimelineView* view_ = nullptr;
    QButtonGroup* toolButtonGroup_ = nullptr;
    QPushButton* playButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
    QPushButton* selectButton_ = nullptr;
    QPushButton* cutButton_ = nullptr;
    QPushButton* trimButton_ = nullptr;
    QPushButton* magnetButton_ = nullptr;
    QPushButton* keysButton_ = nullptr;
    QPushButton* linkButton_ = nullptr;
    QPushButton* removeButton_ = nullptr;
    QPushButton* inButton_ = nullptr;
    QPushButton* outButton_ = nullptr;
    QLabel* frameLabel_ = nullptr;
    QLabel* zoomLabel_ = nullptr;
    QSlider* zoomSlider_ = nullptr;
    QSlider* heightSlider_ = nullptr;
    FrameChangedHandler frameChangedHandler_;
    StatusHandler statusHandler_;
    MediaImportHandler mediaImportHandler_;
    AudioPlaybackHandler audioPlaybackHandler_;
    VideoPlaybackHandler videoPlaybackHandler_;
    ProjectChangedHandler projectChangedHandler_;
    ClipEditedHandler clipEditedHandler_;
    ClipActivatedHandler clipActivatedHandler_;
    EdgeEffectSelectionHandler edgeEffectSelectionHandler_;
    std::function<void()> clipSelectionHandler_;
    EdgeEffectSelection selectedEdgeEffect_;
    CutTool cutTool_;
    std::optional<TrimTool> trimTool_;
    std::optional<TrimSession> trim_; // while dragging
    TrimPreviewHandler trimPreviewHandler_;
    // End of the last placed source if the playhead could not go there (it
    // stops on the last frame): the next one is appended. -1 = none.
    int appendFrame_ = -1;
    std::pair<int, int> trimEdges_; // before the drag, what snaps
    TimelineSnapEngine snapEngine_;
    Grabbed grabbed_;
    std::uint64_t projectKey_ = 1;
    bool completesSound_ = true;
    TimelineHistory history_;
    struct HeldEdit {
        std::vector<TimelineClip> clips; // after the last value
        QString label;
        bool goesOn = true;
    };
    std::optional<HeldEdit> held_;
    QTimer* heldTimer_ = nullptr;
    int shownClipId_ = -1; // the picture the handlers were last told of
    QString dragName_;
    TimelineHistory::Mix mix_ = std::make_shared<const AudioMix>();
    TimelineHistory::Mix draggedMix_; // while an audio key is dragged
    std::optional<TimelineTrackType> trackFilter_;
    std::function<void(const AudioMix&)> mixChangedHandler_;
    std::function<void(int)> trackActivatedHandler_;
    std::function<void(int)> armHandler_;
    std::function<void()> tracksChangedHandler_;
    TimelineTracks shownTracks_; // as last reported
    int videoPatch_ = -1; // track ids; showTracks() keeps them valid
    int audioPatch_ = -1; // -1: follows the video patch
    bool playbackActive_ = false;
    double playbackSpeed_ = 1.0; // while active; negative = backward
    bool audioScrubbing_ = true;
    bool playbackHeld_ = false; // setPlaybackHeld, only while active
    int recordingTrack_ = -1;   // startRecording
    int punchFrame_ = 0;
    bool playbackWaitingForVideo_ = false;
    // Playback clock: the playhead is derived from clock_->positionUs(),
    // never counted per timer tick. With the audio mixer installed this is
    // the number of samples the audio device has played; otherwise a wall
    // clock. Late or missed ticks therefore cannot accumulate drift.
    WallPlaybackClock wallClock_;
    PlaybackClock* clock_ = &wallClock_;
    bool clockRunning_ = false;
    int lastClockFrame_ = -1;
    QLabel* formatLabel_ = nullptr;
};
