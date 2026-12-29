#include "TimelineWidget.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "LiveLanes.h"
#include "LiveTake.h"
#include "MarkerDialog.h"
#include "TimelineEffectRules.h"
#include "TimelineJson.h"
#include "TrackHeaders.h"
#include "TrackPairing.h"
#include "TimelineScale.h"
#include "TimelineView.h"
#include "VisualRowMap.h"

#include "backend/Audio/Spatial/ChannelLayoutDescriptor.h"
#include "backend/Audio/Stream/AudioDetailCache.h"
#include "backend/Audio/Stream/AudioPeakCache.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/History/GraphEditName.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Time/TimeText.h"

#include <QApplication>
#include <QButtonGroup>
#include <QEvent>
#include <QCursor>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeyEvent>
#include <QSignalBlocker>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QContextMenuEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QJsonObject>
#include <QScrollBar>
#include <QSlider>
#include <QSet>
#include <QToolTip>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

namespace {

constexpr int PlaybackSampleIntervalMs = 10;
constexpr int TimelineOriginX = TrackHeaders::Width + 2;
constexpr int RulerHeight = 36;
constexpr int RowGap = 2; // below each row
constexpr int ZoomSliderSteps = 1000;
constexpr int ClipHandleHitWidth = 6;
constexpr int PlayheadBadgeWidth = 64;
// Empty room after the last clip, so a clip can always be dropped behind it.
constexpr int TailSeconds = 10;
constexpr int MinimumTailPixels = 480;
// Fade handle: a white dot on the top edge of a video clip.
constexpr int FadeHandleRadius = 5;
constexpr int FadeHandleHitRadius = 8;
constexpr int FadeHandleInset = 8;
constexpr int SmallestDetailedClip = 5; // px; narrower ones have neither frame nor name

enum class DragMode {
    None,
    Scrub,
    PressBand, // beside the clips, not moved yet
    Band,      // a frame around clips
    SelectOrMove,
    Move,
    TrimLeft,
    TrimRight,
    FadeIn,
    FadeOut,
    TransitionLength,
    Trim, // with the trim tool
    Caption,  // or an end of it
    PressCaption,
    PressKey, // on a key of an audio track, not moved yet
    AudioKey
};

// Keys of the audio tracks: small diamonds at the bottom of the track, one row
// per kind of key it has.
constexpr int KeyRowHeight = 9;
constexpr int KeyRadius = 3;
constexpr int KeyHitRadius = 5;

struct KeyRow {
    int trackId = -1;
    AudioTrackMix::Keys kind = AudioTrackMix::Keys::Room;
    int place = 0; // counted from the bottom of the track
    std::vector<std::int64_t> frames;
};

QColor keyColour(AudioTrackMix::Keys kind) {
    return kind == AudioTrackMix::Keys::Room   ? QColor(90, 214, 230)
           : kind == AudioTrackMix::Keys::Gain ? QColor(150, 220, 110)
                                               : QColor(240, 150, 70);
}

// Grab width of the left / right border of a transition on the timeline.
constexpr int TransitionBorderHitWidth = 5;

} // namespace

class TimelineCanvas final : public QWidget {
public:
    explicit TimelineCanvas(const TimelineModel& model, QWidget* parent = nullptr)
        : QWidget(parent), model_(model) {
        setObjectName(QStringLiteral("timelineCanvas"));
        setMouseTracking(true);
        setAcceptDrops(true);
        setFocusPolicy(Qt::StrongFocus);
        details_.setReadyHandler([this] { update(); });
        refresh();
    }

    // The part that is shown or the zoom has changed.
    void setViewCallback(std::function<void()> changed) { viewChanged_ = std::move(changed); }
    // The height of the tracks was changed here (wheel).
    void setTrackHeightCallback(std::function<void(int)> changed) { trackHeightChanged_ = std::move(changed); }

    // `seek`: frame, track, whether the playhead is dragged there.
    void setCallbacks(std::function<void(int, int, bool)> seek,
                      std::function<void(int)> select,
                      std::function<void(int, int)> cut,
                      std::function<void(int, int)> trimLeft,
                      std::function<void(int, int)> trimRight,
                      std::function<void(int, int, int, bool)> move,
                      std::function<void(const QString&, int, int)> drop) {
        seek_ = std::move(seek);
        select_ = std::move(select);
        cut_ = std::move(cut);
        trimLeft_ = std::move(trimLeft);
        trimRight_ = std::move(trimRight);
        move_ = std::move(move);
        drop_ = std::move(drop);
    }

    // Trim tool on (cursor) or off. Drag: begin (clip, at its start; false =
    // no trim there), distance in frames, end.
    void setTrimActive(bool active) {
        trimActive_ = active;
        refreshPointerState();
    }
    void setTrimCallbacks(std::function<bool(int, bool)> begin, std::function<void(int)> move,
                          std::function<void()> end) {
        trimBegin_ = std::move(begin);
        trimMove_ = std::move(move);
        trimEnd_ = std::move(end);
    }

    // Around every drag that edits: begin (what, which clip, -1: none), end,
    // and cancel (Escape) in place of end.
    void setDragCallbacks(std::function<void(DragMode, int)> begin, std::function<void()> end,
                          std::function<void()> cancel) {
        dragBegin_ = std::move(begin);
        dragEnd_ = std::move(end);
        dragCancel_ = std::move(cancel);
    }
    bool isDragging() const noexcept { return dragMode_ != DragMode::None; }
    // Alt or Ctrl is held: the drag does not snap.
    bool isSnappingBypassed() const noexcept { return bypassSnapping_; }

    // The line across all tracks where something has snapped, -1: none.
    void setSnapGuide(int frame) {
        for (const int each : {snapGuide_, frame}) {
            if (each >= 0 && frame != snapGuide_) {
                update(frameToX(each) - 2, 0, 5, height());
            }
        }
        snapGuide_ = frame;
    }
    int snapGuide() const noexcept { return snapGuide_; }

    TimelineSnapEngine::View snapView() const {
        return width() <= TimelineOriginX
            ? TimelineSnapEngine::View{scale_.pixelsPerFrame}
            : TimelineSnapEngine::View{scale_.pixelsPerFrame, frameAtX(TimelineOriginX), frameAtX(width() - 1)};
    }

    // Keys, mute and solo of the audio tracks; a drag of a key reports track,
    // kind, from, to.
    void showMix(const AudioMix& mix) {
        keyRows_.clear();
        strips_.clear();
        anySolo_ = false;
        if (bus_ != mix.layout()) {
            bus_ = mix.layout();
            outputs_.clear();
        }
        for (const auto& [trackId, strip] : mix.tracks()) {
            strips_[trackId] = {strip.mute, strip.solo, strip.mode != AudioTrackMode::Stereo,
                                strip.channelMutes, strip.channelSolos, strip.multichannel};
            anySolo_ = anySolo_ || strip.solo;
            int place = 0;
            for (const AudioTrackMix::Keys kind : AudioTrackMix::AllKeys) {
                std::vector<std::int64_t> frames = strip.keyFrames(kind);
                if (!frames.empty()) {
                    keyRows_.push_back({trackId, kind, place++, std::move(frames)});
                }
            }
        }
        rebuildRows(); // what a file is taken for names its channels
        update();
    }
    void setKeysVisible(bool visible) {
        keysVisible_ = visible;
        update();
    }
    void setKeyCallback(std::function<void(int, AudioTrackMix::Keys, int, int)> drag) { keyDrag_ = std::move(drag); }

    // A part of a track header was clicked, or the patch badge dropped on it.
    void setHeaderCallback(std::function<void(int, TrackHeaders::Part)> pressed) { headerPressed_ = std::move(pressed); }
    // Mute or solo of a channel was clicked: track, channel.
    void setChannelCallback(std::function<void(int, int, TrackHeaders::Part)> pressed) {
        channelPressed_ = std::move(pressed);
    }
    // The menu of a track, -1: of the corner above the headers.
    void setRenameCallback(std::function<void(int)> rename) { headerRename_ = std::move(rename); }
    void setHeaderMenu(std::function<void(int, const QPoint&)> open) { headerMenu_ = std::move(open); }
    // Enable or disable a clip.
    // Another selection (`finished`: not while the band is still drawn), and
    // the entries of the menu on a clip or beside the clips.
    void setSelectionCallbacks(std::function<void(std::vector<int>, bool)> set, std::function<void(int)> toggle,
                               std::function<void(QMenu&, bool, int)> menu) {
        setSelection_ = std::move(set);
        toggle_ = std::move(toggle);
        clipMenu_ = std::move(menu);
    }

    // Tracks with the badges of the source monitor. Audio -1: the partner
    // track is made with the next edit.
    void setPatch(int video, int audio) {
        patch_ = {video, audio};
        update();
    }

    // The Composition tool or a title dropped onto a video track:
    // (trackId, frame, title id).
    void setCompositionDrop(std::function<void(int, int, const QString&)> drop) { compositionDrop_ = std::move(drop); }

    // Timeline effects (fades, transitions) dragged from the Effects
    // library: checked while hovering, applied on drop; removed from the
    // context menu.
    using EffectEvaluator = std::function<TimelineEffectDrop(const TimelineEffect&, int, ClipEdge)>;
    void setEffectCallbacks(EffectEvaluator evaluate,
                            std::function<void(const TimelineEffect&, int, ClipEdge)> apply,
                            std::function<void(int, ClipEdge)> remove) {
        evaluateEffect_ = std::move(evaluate);
        applyEffect_ = std::move(apply);
        removeEdgeEffect_ = std::move(remove);
    }

    // A fade or transition was clicked (clip -1: none): clip, edge,
    // transition. A transition border dragged: incoming clip, wanted
    // frames, released; returns the frames that were applied.
    void setEdgeEffectCallbacks(std::function<void(int, ClipEdge, bool)> clicked,
                                std::function<int(int, int, bool)> transitionLength) {
        edgeEffectClicked_ = std::move(clicked);
        transitionLength_ = std::move(transitionLength);
    }

    // The fade or transition the timeline shows as selected.
    void setSelectedEdgeEffect(int clipId, ClipEdge edge, bool transition) {
        selectedEffectClipId_ = clipId;
        selectedEffectEdge_ = edge;
        selectedEffectIsTransition_ = transition;
        update();
    }

    // Fade handle dragged: clip, fade in, fade out (frames), released.
    void setFadeCallback(std::function<void(int, int, int, bool)> fade) {
        fade_ = std::move(fade);
    }

    ~TimelineCanvas() override {
        if (peakCache_) {
            peakCache_->removeReadyHandler(peakHandler_);
        }
    }

    // Waveforms of the audio clips come from `cache` (shared with the music
    // editor): requested on first paint, repainted when they arrive.
    void setPeakCache(AudioPeakCache* cache) {
        if (peakCache_) {
            peakCache_->removeReadyHandler(peakHandler_);
        }
        peakCache_ = cache;
        peaks_.clear();
        requestedPeaks_.clear();
        if (cache) {
            peakHandler_ = cache->addReadyHandler(
                [this](const AudioSourceRef& source, const AudioPeakCache::Result& peaks) {
                    peaks_.insert(source, peaks);
                    refresh(); // now its channels are known
                    if (channelsHandler_) {
                        channelsHandler_();
                    }
                });
        }
    }

    void setPeaks(const QString& path, std::shared_ptr<const AudioPeaks> peaks) {
        peaks_.insert(path, std::move(peaks));
        refresh();
    }

    // The source was imported again: ask the cache again (it re-analyses a
    // file whose size or modification time changed).
    void forgetPeaks(const QString& path) {
        for (auto peaks = peaks_.begin(); peaks != peaks_.end();) {
            peaks = peaks.key().path == path ? peaks_.erase(peaks) : std::next(peaks);
        }
        for (auto source = requestedPeaks_.begin(); source != requestedPeaks_.end();) {
            source = source->path == path ? requestedPeaks_.erase(source) : std::next(source);
        }
        details_.forget(path);
        update();
    }

    // Source frames (at `sampleRate`) under the pixel column `x` of `clip`:
    // [first, last). The column covers 1 / pixelsPerFrame timeline frames, so
    // the waveform resolution follows the zoom.
    std::pair<qint64, qint64> sourceSamplesAtColumn(const TimelineClip& clip, int x,
                                                    int sampleRate) const {
        const FrameRate& rate = model_.frameRate();
        const double samplesPerFrame =
            static_cast<double>(sampleRate) * static_cast<double>(rate.den) /
            static_cast<double>(rate.num);
        const double frame = clip.sourceStartFrame - clip.startFrame + scale_.frameAt(x - TimelineOriginX);
        const qint64 first = static_cast<qint64>(std::floor(frame * samplesPerFrame));
        const qint64 last = static_cast<qint64>(
            std::ceil((frame + 1.0 / scale_.pixelsPerFrame) * samplesPerFrame));
        return {first, std::max(first + 1, last)};
    }

    void setCutToolActive(bool active, const QCursor& cursor) {
        cutToolActive_ = active;
        if (active) {
            setCursor(cursor);
        } else {
            clearCutPreview();
            unsetCursor();
        }
        refreshPointerState();
    }

    const TimelineScale& scale() const noexcept { return scale_; }
    double minimumZoom() const { return TimelineScale::minimum(width() - TimelineOriginX, model_.totalFrames()); }
    // Zooms with what lies at `x` staying in place.
    void setZoom(double pixelsPerFrame, int x) {
        scale_.zoomTo(std::clamp(pixelsPerFrame, minimumZoom(), TimelineScale::Maximum), x - TimelineOriginX);
        refresh();
        refreshPointerState();
    }
    // The same around the playhead, or the middle when it is not in view.
    void setZoom(double pixelsPerFrame) {
        const int playhead = frameToX(model_.playheadFrame());
        setZoom(pixelsPerFrame, playhead >= TimelineOriginX && playhead < width() ? playhead
                                                                                  : (TimelineOriginX + width()) / 2);
    }
    void zoomToFit() {
        scale_.scroll = 0.0;
        setZoom(TimelineScale::fit(width() - TimelineOriginX, model_.totalFrames()), TimelineOriginX);
    }
    void scrollTo(const QPoint& position) {
        scale_.scroll = position.x();
        scrollY_ = position.y();
        refreshPointerState();
        update(); // ruler and headers stay in place
    }

    int trackHeight() const noexcept { return trackHeight_; }
    // The row under `y` stays there.
    void setTrackHeight(int height, int y) {
        height = std::clamp(height, VisualRowMap::MinimumTrackHeight, VisualRowMap::MaximumTrackHeight);
        if (height == trackHeight_) {
            return;
        }
        const int inside = y - headHeight() + scrollY_;
        const int row = rowMap_.at(inside);
        const double share = row < 0 ? 0.0 : static_cast<double>(inside - rowMap_.topOf(row)) / rowMap_.heightOf(row);
        trackHeight_ = height;
        rebuildRows();
        if (row >= 0) {
            scrollY_ = rowMap_.topOf(row) + static_cast<int>(std::lround(share * rowMap_.heightOf(row))) - (y - headHeight());
        }
        refresh();
        refreshPointerState();
    }

    // Shows a row for each channel below an audio track, or hides them.
    void setExpanded(int trackId, bool expanded) {
        const auto place = std::lower_bound(expanded_.begin(), expanded_.end(), trackId);
        const bool is = place != expanded_.end() && *place == trackId;
        if (is == expanded) {
            return;
        }
        if (expanded) {
            expanded_.insert(place, trackId);
        } else {
            expanded_.erase(place);
        }
        refresh();
        refreshPointerState();
    }
    bool isExpanded(int trackId) const { return std::binary_search(expanded_.begin(), expanded_.end(), trackId); }
    const VisualRowMap& rowMap() const noexcept { return rowMap_; }
    // What the channels of an open track are called; unknown until a sound on
    // it was read, then two.
    const ChannelLayoutDescriptor& channelsOf(int trackId) const {
        static const ChannelLayoutDescriptor stereo = ChannelLayoutDescriptor::of(SourceChannels());
        const auto found = channels_.find(trackId);
        return found == channels_.end() ? stereo : found->second;
    }
    // The same whether the track is open or not, on screen or not; what is not
    // analysed yet gets so (setChannelsHandler reports it).
    ChannelLayoutDescriptor analysedChannelsOf(int trackId) {
        const TimelineLanes::Lane* lane = model_.lanes().laneOf(trackId);
        if (!lane || lane->video) {
            return ChannelLayoutDescriptor::of(SourceChannels());
        }
        for (int slot = lane->begin(); slot < lane->end(); ++slot) {
            const TimelineClip& clip = clipOfSlot(slot);
            if (const AudioSourceRef source{QString::fromStdString(clip.sourcePath), clip.audioStream}; !peaks_.contains(source)) {
                requestPeaks(source);
            }
        }
        const ChannelLayoutDescriptor widest = widestOn(*lane, trackId);
        return widest.count > 0 ? widest : ChannelLayoutDescriptor::of(SourceChannels());
    }
    // Called when a sound has been analysed: its channels are known.
    void setChannelsHandler(std::function<void()> handler) { channelsHandler_ = std::move(handler); }
    // Peaks of the channels since the last call, by track.
    void showChannelLevels(const std::map<int, std::array<float, MaxSourceChannels>>& levels) {
        if (expanded_.empty()) {
            return;
        }
        for (const int trackId : expanded_) {
            std::array<float, MaxSourceChannels>& shown = channelLevels_[trackId];
            const auto now = levels.find(trackId);
            bool changed = false;
            for (std::size_t channel = 0; channel < shown.size(); ++channel) {
                // Falls evenly, rises at once.
                const float next = std::max(now == levels.end() ? 0.0F : now->second[channel],
                                            shown[channel] < 0.001F ? 0.0F : shown[channel] * 0.86F);
                changed = changed || next != shown[channel];
                shown[channel] = next;
            }
            if (const int row = trackIndex(trackId); changed && row >= 0) {
                const int below = rowTop(row) + rowHeight(row);
                update(0, below, TimelineOriginX, channelsOf(trackId).count * VisualRowMap::channelHeight(trackHeight_));
            }
        }
    }

    std::vector<int> outputTracks() const {
        std::vector<int> tracks;
        for (const int trackId : expanded_) {
            if (outputCount(trackId) > 0) {
                tracks.push_back(trackId);
            }
        }
        return tracks;
    }

    // Draws again only what the bins reach, and the meters.
    void showOutputs(const std::vector<LaneBin>& bins, int sampleRate) {
        outputs_.tick();
        std::map<int, std::pair<std::int64_t, std::int64_t>> reached; // samples, by track
        for (const LaneBin& bin : bins) {
            outputs_.add(bin, sampleRate);
            const std::int64_t from = bin.bin * LaneBin::Frames;
            const auto [place, first] = reached.try_emplace(bin.trackId, from, from + LaneBin::Frames);
            if (!first) {
                place->second.first = std::min(place->second.first, from);
                place->second.second = std::max(place->second.second, from + LaneBin::Frames);
            }
        }
        for (const int trackId : expanded_) {
            const int count = outputCount(trackId);
            const int row = trackIndex(trackId);
            if (count == 0 || row < 0) {
                continue;
            }
            const int low = VisualRowMap::channelHeight(trackHeight_);
            const int top = rowTop(row) + rowHeight(row) + channelsOf(trackId).count * low;
            update(0, top, TimelineOriginX, count * low);
            if (const auto found = reached.find(trackId); found != reached.end()) {
                const auto x = [&](std::int64_t sample) {
                    return TimelineOriginX + pixels(scale_.at(static_cast<double>(sample) / samplesPerFrame(sampleRate)));
                };
                const int left = x(found->second.first) - 2;
                update(left, top, x(found->second.second) + 3 - left, count * low);
            }
        }
    }
    // What was measured belongs to clips that are not there any more.
    void forgetOutputs() { outputs_.clear(); }

    void setArmCallbacks(std::function<void(int, const QPoint&)> menu) { armMenu_ = std::move(menu); }
    void showArmed(int trackId, const std::array<float, 2>& input, bool recording) {
        for (const int each : {std::exchange(armedTrack_, trackId), trackId}) {
            if (const int row = each < 0 ? -1 : trackIndex(each); row >= 0) {
                update(0, rowTop(row), TimelineOriginX, rowHeight(row));
            }
        }
        for (std::size_t channel = 0; channel < input.size(); ++channel) {
            input_[channel] = std::max(input[channel], input_[channel] * 0.86F);
        }
        recording_ = recording;
    }
    void showTake(const LiveTake* take) {
        const bool counting = (take_ && take_->countdown > 0) || (take && take->countdown > 0);
        take_ = take ? std::optional(*take) : std::nullopt;
        if (counting || !take_) {
            update();
        } else if (const int row = trackIndex(take_->trackId); row >= 0) {
            update(TimelineOriginX, rowTop(row), width(), rowHeight(row));
        }
    }

    void refreshPointerState() {
        const QPoint position = mapFromGlobal(QCursor::pos());
        if (!rect().contains(position)) {
            if (cutToolActive_) {
                clearCutPreview();
            }
            return;
        }
        if (cutToolActive_) {
            updateCutPreview(position);
        } else {
            updateCursor(position);
        }
    }

    // On screen. What lies far outside is only put outside: no drawing
    // engine takes the millions of pixels a zoomed film is long.
    int frameToX(int frame) const { return TimelineOriginX + pixels(scale_.at(frame)); }
    int widthOf(int frames) const { return pixels(frames * scale_.pixelsPerFrame); }

    // Last frame the canvas shows: the timeline plus an empty tail (at
    // least TailSeconds and MinimumTailPixels), so there is always room to
    // drop a clip behind the last one.
    int contentEndFrame() const {
        const int fps = model_.frameRate().nominalFramesPerSecond();
        const int tailPixels = static_cast<int>(std::ceil(MinimumTailPixels / scale_.pixelsPerFrame));
        const int tail = std::max(fps * TailSeconds, tailPixels);
        return std::max(std::max(model_.totalFrames(), model_.playheadFrame()) + tail, fps * 10);
    }

    void refresh() {
        rebuildRows();
        scale_.pixelsPerFrame = std::clamp(scale_.pixelsPerFrame, minimumZoom(), TimelineScale::Maximum);
        const QSize content = contentSize();
        scale_.scroll = std::clamp(scale_.scroll, 0.0, static_cast<double>(std::max(0, content.width() - width())));
        scrollY_ = std::clamp(scrollY_, 0, std::max(0, content.height() - height()));
        if (viewChanged_) {
            viewChanged_();
        }
        update();
    }
    // All there is to scroll over, ruler and headers included.
    QSize contentSize() const {
        const double wide = TimelineOriginX + contentEndFrame() * scale_.pixelsPerFrame + 48.0;
        return {static_cast<int>(std::min(wide, 2.0e9)), headHeight() + rowMap_.height() + 8};
    }
    QPoint scrollPosition() const { return {static_cast<int>(std::lround(scale_.scroll)), scrollY_}; }

    // Shows only tracks of `type` (Audio page); nullopt = all tracks.
    void setTrackFilter(std::optional<TimelineTrackType> type) {
        trackFilter_ = type;
        refresh();
    }

    const TimelineTrack& trackOfRow(int row) const {
        return model_.tracks()[static_cast<std::size_t>(rowMap_.trackIndexOf(row))];
    }
    const TimelineLanes::Lane& laneOfRow(int row) const {
        return model_.lanes().lanes()[static_cast<std::size_t>(rowMap_.trackIndexOf(row))];
    }
    bool hasCaptions() const { return !model_.captions()->captions.empty(); }
    QRect captionArea() const { return {0, RulerHeight, width(), hasCaptions() ? CaptionLane::Height : 0}; }
    CaptionLane::Hit captionAt(const QPoint& position) const {
        return captionArea().contains(position) && !inHeader(position)
            ? CaptionLane::hit(*model_.captions(), position.x(), frameAtX(position.x()), captionToX()) : CaptionLane::Hit();
    }
    CaptionLane::FrameToX captionToX() const {
        return [this](std::int64_t frame) { return frameToX(static_cast<int>(frame)); };
    }
    // Ruler and captions: they stay while the tracks scroll.
    int headHeight() const { return RulerHeight + captionArea().height(); }
    int rowTop(int row) const { return headHeight() + rowMap_.topOf(row) - scrollY_; }
    int rowHeight(int row) const { return rowMap_.heightOf(row); }
    int rowAt(int y) const { return y < headHeight() ? -1 : rowMap_.at(y - headHeight() + scrollY_); }
    TrackRowRange rowsIn(const QRect& area) const {
        return rowMap_.visible(area.top() - headHeight() + scrollY_, area.bottom() + 1 - headHeight() + scrollY_);
    }
    const TimelineClip& clipOfSlot(int slot) const {
        return model_.clips()[static_cast<std::size_t>(model_.lanes().clipIndex(slot))];
    }

    // The slots of a lane that show anything in the pixels [left, right]: the
    // ends come from a binary search, whatever the timeline is long.
    std::pair<int, int> slotsIn(const TimelineLanes::Lane& lane, int left, int right) const {
        const TimelineLanes& lanes = model_.lanes();
        const auto frame = [this](int x) {
            return static_cast<int>(std::floor(scale_.frameAt(x - TimelineOriginX)));
        };
        return {lanes.firstEndingAfter(lane, frame(left) - 1), lanes.firstStartingAt(lane, frame(right) + 1)};
    }

    static bool inRuler(const QPoint& position) { return position.y() < RulerHeight; }
    static bool inHeader(const QPoint& position) { return position.x() < TimelineOriginX; }

    void updatePlayhead(int oldFrame, int newFrame, bool selectionChanged) {
        if (selectionChanged) {
            update();
            return;
        }
        if (oldFrame != newFrame) {
            // Line plus the frame badge in the ruler.
            for (const int frame : {oldFrame, newFrame}) {
                update(QRect(badgeLeft(frameToX(frame)) - 2, 0, PlayheadBadgeWidth + 4, RulerHeight));
            }
            update(QRect(frameToX(oldFrame) - 6, 0, 13, height()));
            update(QRect(frameToX(newFrame) - 6, 0, 13, height()));
        }
    }

    void updateClipArea(const TimelineClip& clip) {
        const int row = trackIndex(clip.trackId);
        if (row < 0) {
            return;
        }
        const int left = frameToX(clip.startFrame) - 2;
        const int right = frameToX(clip.endFrame()) + 2;
        update(QRect(left, rowTop(row), std::max(5, right - left), rowHeight(row)));
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        refresh();
    }

    // Ctrl: zoom at the pointer. Ctrl and Shift: height of the tracks. Shift:
    // along the timeline. Alone: over the tracks (TimelineView).
    void wheelEvent(QWheelEvent* event) override {
        const double notches = (event->angleDelta().y() != 0 ? event->angleDelta().y() : event->angleDelta().x()) / 120.0;
        const Qt::KeyboardModifiers keys = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
        const QPoint at = event->position().toPoint();
        if (keys == (Qt::ControlModifier | Qt::ShiftModifier)) {
            const int step = static_cast<int>(std::lround(trackHeight_ * 0.12 * notches));
            setTrackHeight(trackHeight_ + (step != 0 ? step : notches > 0 ? 1 : -1), at.y());
            if (trackHeightChanged_) {
                trackHeightChanged_(trackHeight_);
            }
        } else if (keys == Qt::ControlModifier) {
            setZoom(scale_.pixelsPerFrame * std::pow(TimelineScale::Step, notches), std::max(at.x(), TimelineOriginX));
        } else if (keys == Qt::ShiftModifier) {
            scale_.scroll -= notches * 0.15 * width();
            refresh();
        } else {
            QWidget::wheelEvent(event);
            return;
        }
        event->accept();
    }

    // Asks once for the envelope of a sound.
    void requestPeaks(const AudioSourceRef& source) {
        if (!peakCache_ || requestedPeaks_.contains(source)) {
            return;
        }
        requestedPeaks_.insert(source);
        // Not from within the paint: a cached envelope reports at once.
        QTimer::singleShot(0, this, [this, source] {
            if (peakCache_) {
                peakCache_->request(source);
            }
        });
    }

    // The clip's waveform, one line per exposed pixel column: the largest
    // peak of the source samples under it, mirrored around the middle. The
    // row of a track stacks its channels (as long as there is room), the row
    // of a channel shows that one. Zoomed in further than the envelope of the
    // source goes, the peaks come from AudioDetailCache.
    void paintWaveform(QPainter& painter, const TimelineClip& clip, const QRect& clipRect,
                       const QRect& exposed, int channel) {
        const AudioSourceRef source{QString::fromUtf8(clip.sourcePath.c_str()), clip.audioStream};
        const auto found = peaks_.constFind(source);
        if (found == peaks_.cend()) {
            requestPeaks(source);
            return;
        }
        const AudioPeaks* peaks = found.value().get();
        if (!peaks || !peaks->ok() || peaks->sampleRate <= 0 || peaks->values.empty() || channel >= peaks->width) {
            return;
        }
        const int first = std::max({clipRect.left() + 1, exposed.left(), TimelineOriginX});
        const int last = std::min({clipRect.right() - 1, exposed.right(), width() - 1});
        if (first > last) {
            return;
        }
        // Blocks of the visible part, if the envelope is too coarse for it.
        std::vector<AudioDetailCache::Block> blocks;
        const qint64 begin = std::max<qint64>(0, sourceSamplesAtColumn(clip, first, peaks->sampleRate).first);
        const qint64 end = std::min(peaks->frames, sourceSamplesAtColumn(clip, last, peaks->sampleRate).second);
        const qint64 firstBlock = begin / AudioDetailCache::BlockFrames;
        if (peakCache_ && end > begin && (end - begin) / (last - first + 1) < AudioPeaks::FramesPerPeak) {
            for (qint64 block = firstBlock; block <= (end - 1) / AudioDetailCache::BlockFrames; ++block) {
                blocks.push_back(details_.find(source, block, peaks->sampleRate));
            }
        }
        const auto peakOf = [&](qint64 from, qint64 to, int which) {
            const auto index = static_cast<std::size_t>(from / AudioDetailCache::BlockFrames - firstBlock);
            const bool fine = from >= begin && index < blocks.size() && blocks[index] && blocks[index]->ok() &&
                              which < blocks[index]->width;
            return (fine ? *blocks[index] : *peaks).peakBetween(from, to, which);
        };
        constexpr int SmallestBand = 6;
        const int bands = channel >= 0 || clipRect.height() < SmallestBand * peaks->width ? 1 : peaks->width;
        waveLines_.clear();
        for (int band = 0; band < bands; ++band) {
            const int which = bands > 1 ? band : channel;
            const int top = clipRect.top() + clipRect.height() * band / bands;
            const int height = clipRect.top() + clipRect.height() * (band + 1) / bands - top;
            const int centre = top + height / 2;
            const int half = std::max(1, height / 2 - (bands > 1 ? 1 : 2));
            for (int x = first; x <= last; ++x) {
                const auto [from, to] = sourceSamplesAtColumn(clip, x, peaks->sampleRate);
                const int extent = static_cast<int>(std::lround(std::min(1.0F, peakOf(from, to, which)) * static_cast<float>(half)));
                if (extent > 0) {
                    waveLines_.append(QLine(x, centre - extent, x, centre + extent));
                }
            }
        }
        painter.setPen(QColor(186, 152, 223, 190));
        painter.drawLines(waveLines_);
    }

    double samplesPerFrame(int sampleRate) const {
        const FrameRate& rate = model_.frameRate();
        return static_cast<double>(sampleRate) * static_cast<double>(rate.den) / static_cast<double>(rate.num);
    }

    // Lines from `low` to `high` around the middle of `area`, one per column;
    // `extent(from, to)` of the samples under it. What is over full scale is red.
    template<typename Extent>
    void paintEnvelope(QPainter& painter, const QRect& area, const QRect& exposed, int sampleRate, const QColor& colour,
                       const Extent& extent) {
        const double perFrame = samplesPerFrame(sampleRate);
        const float half = static_cast<float>(area.height()) / 2.0F - 2.0F;
        const int centre = area.top() + area.height() / 2;
        const int last = std::min({area.right(), exposed.right(), width() - 1});
        waveLines_.clear();
        overLines_.clear();
        for (int x = std::max({area.left(), exposed.left(), TimelineOriginX}); x <= last; ++x) {
            const auto sampleAt = [&](int column) {
                return static_cast<std::int64_t>(scale_.frameAt(column - TimelineOriginX) * perFrame);
            };
            const std::int64_t from = sampleAt(x);
            const LiveLanes::Extent value = extent(from, std::max(from + 1, sampleAt(x + 1)));
            if (value.measured) {
                const auto y = [&](float level) { return centre - static_cast<int>(std::lround(std::clamp(level, -1.0F, 1.0F) * half)); };
                (value.clipped ? overLines_ : waveLines_).append(QLine(x, y(value.high), x, y(value.low)));
            }
        }
        painter.setPen(colour);
        painter.drawLines(waveLines_);
        painter.setPen(QColor(255, 72, 64));
        painter.drawLines(overLines_);
    }

    void paintTake(QPainter& painter, const QRect& exposed) {
        const int row = take_ ? trackIndex(take_->trackId) : -1;
        if (row < 0) {
            return;
        }
        if (take_->countdown > 0) {
            QFont large = font();
            large.setPointSizeF(large.pointSizeF() * 2.6);
            large.setBold(true);
            const QString text = QString::number(take_->countdown);
            const int side = QFontMetrics(large).height() + 10;
            const QRect box((width() + TimelineOriginX - side) / 2, std::max(RulerHeight + 2, (height() - side) / 2), side, side);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(190, 40, 40, 225));
            painter.drawEllipse(box);
            painter.setPen(Qt::white);
            painter.setFont(large);
            painter.drawText(box, Qt::AlignCenter, text);
            painter.restore();
            return;
        }
        const int left = frameToX(take_->startFrame);
        const QRect area(left, rowTop(row) + 2, std::max(2, frameToX(model_.playheadFrame()) - left), rowHeight(row) - RowGap - 4);
        painter.fillRect(area, QColor(116, 40, 44));
        painter.setPen(QColor(255, 96, 88));
        painter.drawRect(area.adjusted(0, 0, -1, -1));
        if (take_->peaks) {
            const std::int64_t offset = take_->peaksUs * AudioRecorder::FileRate / 1000000;
            const std::vector<AudioRecorder::Peak>& peaks = *take_->peaks;
            paintEnvelope(painter, area, exposed, AudioRecorder::FileRate, QColor(255, 176, 168), [&](std::int64_t from, std::int64_t to) {
                LiveLanes::Extent extent;
                const std::int64_t end = std::min((to - offset - 1) / AudioRecorder::PeakFrames + 1, static_cast<std::int64_t>(peaks.size()));
                for (std::int64_t place = std::max<std::int64_t>(0, from - offset) / AudioRecorder::PeakFrames; place < end; ++place) {
                    const AudioRecorder::Peak& peak = peaks[static_cast<std::size_t>(place)];
                    extent.low = std::min(extent.low, peak.low);
                    extent.high = std::max(extent.high, peak.high);
                    extent.measured = true;
                }
                extent.clipped = extent.low <= -1.0F || extent.high >= 1.0F; // the file ends there
                return extent;
            });
        }
        painter.setPen(Qt::white);
        painter.drawText(area.adjusted(6, 0, -4, 0), Qt::AlignVCenter | Qt::TextSingleLine, tr("● REC"));
    }

    // Zoomed in to the samples: a line every so many of them.
    void paintSampleGrid(QPainter& painter, int row, const QRect& exposed) const {
        const FrameRate& rate = model_.frameRate();
        const double pixelsPerSample =
            scale_.pixelsPerFrame * static_cast<double>(rate.num) / (static_cast<double>(rate.den) * AudioPeakCache::AnalysisRate);
        const int step = sampleGridStep(pixelsPerSample);
        if (step == 0) {
            return;
        }
        const double spacing = step * pixelsPerSample;
        const int left = std::max(exposed.left(), TimelineOriginX);
        painter.setPen(QColor(255, 255, 255, 22));
        for (auto line = static_cast<qint64>(std::ceil((left - TimelineOriginX + scale_.scroll) / spacing));; ++line) {
            const int x = TimelineOriginX + static_cast<int>(std::lround(static_cast<double>(line) * spacing - scale_.scroll));
            if (x > exposed.right()) {
                break;
            }
            painter.drawLine(x, rowTop(row), x, rowTop(row) + rowHeight(row) - RowGap - 1);
        }
    }

    // Bottom to top: rows, clips with what lies on them, the lines across all
    // tracks, then ruler and headers, which stay where they are when the clips
    // scroll below them. Only what is exposed is looked at.
    void paintEvent(QPaintEvent* event) override {
        QPainter painter(this);
        const QRect exposed = event ? event->rect() : rect();
        painter.fillRect(exposed, QColor(29, 31, 35));

        const TrackRowRange shown = rowsIn(exposed);
        const int inX = frameToX(model_.inPointFrame());
        const int outX = frameToX(model_.outPointFrame());
        for (int row = shown.first; row < shown.last; ++row) {
            const QRect area(TimelineOriginX, rowTop(row), width() - TimelineOriginX, rowHeight(row) - RowGap);
            painter.fillRect(area, rowMap_.channelOf(row) >= 0 ? QColor(26, 28, 32)
                                   : row % 2 == 0              ? QColor(35, 37, 41)
                                                               : QColor(31, 33, 37));
            if (trackOfRow(row).locked) {
                painter.fillRect(area, QBrush(QColor(240, 180, 60, 26), Qt::BDiagPattern));
            }
            painter.setPen(QColor(57, 60, 66));
            painter.drawLine(area.left(), area.bottom() + 1, area.right(), area.bottom() + 1);
            if (!laneOfRow(row).video) {
                paintSampleGrid(painter, row, exposed);
            }
        }
        const int rowsTop = headHeight() - scrollY_;
        const int rowsBottom = rowsTop + rowMap_.height();
        painter.fillRect(QRect(inX, rowsTop, std::max(0, outX - inX), rowsBottom - rowsTop),
                         QColor(49, 119, 190, 24));
        painter.setPen(QColor(87, 92, 101));
        forEachSecond(exposed, [&](int frame, std::int64_t) {
            painter.drawLine(frameToX(frame), rowsTop, frameToX(frame), rowsBottom);
        });

        for (int row = shown.first; row < shown.last; ++row) {
            paintLane(painter, row, exposed);
        }
        if (dragMode_ == DragMode::Band) {
            painter.fillRect(band_, QColor(150, 203, 246, 40));
            painter.setPen(QColor(150, 203, 246));
            painter.drawRect(band_);
        }
        paintTake(painter, exposed);

        painter.setPen(QPen(QColor(69, 181, 222), 2));
        painter.drawLine(inX, 0, inX, height());
        painter.setPen(QPen(QColor(237, 167, 73), 2));
        painter.drawLine(outX, 0, outX, height());
        if (keysVisible_) {
            paintKeys(painter, exposed);
        }

        paintRuler(painter, exposed);
        if (const QRect lane = captionArea(); lane.intersects(exposed)) {
            const auto [first, last] = framesIn(exposed);
            CaptionLane::paint(painter, *model_.captions(), lane, TimelineOriginX, exposed, first, last, selectedCaption_, captionToX());
        }
        const int playheadX = frameToX(model_.playheadFrame());
        painter.setPen(QPen(QColor(245, 82, 82), 2));
        painter.drawLine(playheadX, 0, playheadX, height());
        paintPlayheadBadge(painter, playheadX);
        if (snapGuide_ >= 0) { // over the playhead, which is a target too
            painter.setPen(QPen(QColor(255, 224, 64), 1));
            painter.drawLine(frameToX(snapGuide_), 0, frameToX(snapGuide_), height());
        }
        if (cutToolActive_ && cutPreviewFrame_ >= 0) {
            painter.setPen(QPen(QColor(255, 224, 120), 1, Qt::DashLine));
            const int cutX = frameToX(cutPreviewFrame_);
            painter.drawLine(cutX, RulerHeight, cutX, height());
        }
        if (const int row = trackIndex(dropTrackId_); row >= 0) {
            painter.setPen(QPen(QColor(255, 255, 255, 180), 1, Qt::DashLine));
            painter.drawLine(frameToX(dropFrame_), rowTop(row), frameToX(dropFrame_),
                             rowTop(row) + rowHeight(row) - RowGap);
        }

        if (exposed.left() < TimelineOriginX) {
            paintHeaders(painter, shown);
        }
        paintEffectPreview(painter);
    }

    // The smallest of a rising row of steps that are at least `room` px long.
    template<std::size_t Count>
    static int stepFor(const std::array<int, Count>& steps, double pixelsPerUnit, double room) {
        const auto step = std::find_if(steps.begin(), steps.end(), [&](int each) { return each * pixelsPerUnit >= room; });
        return step == steps.end() ? steps.back() : *step;
    }
    // Samples between two lines, 0: too close to be seen as samples.
    static int sampleGridStep(double pixelsPerSample) {
        constexpr std::array<int, 7> Steps{1, 2, 5, 10, 20, 50, 100};
        const int step = stepFor(Steps, pixelsPerSample, 8.0);
        return step * pixelsPerSample >= 7.5 ? step : 0;
    }

    // Calls visit(frame, second) for the timecode seconds in the exposed part
    // that have room for a label, as the position display counts them
    // (drop-frame: a minute starts two frames earlier). A label reaches into
    // it from the one before.
    template<typename Visit>
    void forEachSecond(const QRect& exposed, const Visit& visit) const {
        const TimecodeCount count = model_.timecode();
        const auto [first, last] = framesIn(exposed);
        constexpr std::array<int, 13> Steps{1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600, 7200};
        const int step = stepFor(Steps, count.rate.nominalFramesPerSecond() * scale_.pixelsPerFrame, 62.0);
        for (std::int64_t second = std::max<std::int64_t>(0, count.secondAt(first) / step - 1) * step;; second += step) {
            const auto frame = static_cast<int>(count.frameOfSecond(second));
            if (frame > last) {
                break;
            }
            if (frame >= 0) {
                visit(frame, second);
            }
        }
    }

    // The frames of the timeline that reach into `area`.
    std::pair<int, int> framesIn(const QRect& area) const {
        const auto frame = [this](int x) {
            return std::clamp(static_cast<int>(scale_.frameAt(x - TimelineOriginX)), 0, contentEndFrame());
        };
        return {frame(area.left()), std::min(contentEndFrame(), frame(area.right()) + 1)};
    }

    void paintRuler(QPainter& painter, const QRect& exposed) const {
        const int top = 0;
        if (exposed.top() > top + RulerHeight) {
            return;
        }
        painter.fillRect(QRect(exposed.left(), top, exposed.width(), RulerHeight), QColor(29, 31, 35));
        painter.setPen(QColor(132, 138, 147));
        painter.drawLine(TimelineOriginX, top + RulerHeight - 1, width(), top + RulerHeight - 1);
        const auto [first, last] = framesIn(exposed);
        // Minor ticks: every frame when there is room; none when only the
        // seconds have some. Far in, every frame has its number.
        constexpr std::array<int, 3> Steps{1, 5, 10};
        const int minorStep = stepFor(Steps, scale_.pixelsPerFrame, 6.0);
        const bool numbered = scale_.pixelsPerFrame >= 48.0;
        painter.setPen(QColor(78, 82, 90));
        for (int frame = (first / minorStep) * minorStep; frame <= last && minorStep * scale_.pixelsPerFrame >= 3.0;
             frame += minorStep) {
            painter.drawLine(frameToX(frame), top + RulerHeight - 4, frameToX(frame), top + RulerHeight - 1);
            if (numbered && frame % model_.frameRate().nominalFramesPerSecond() != 0) {
                painter.drawText(frameToX(frame) + 4, top + 28, QString::number(frame));
            }
        }
        forEachSecond(exposed, [&](int frame, std::int64_t second) {
            const int x = frameToX(frame);
            painter.setPen(QColor(87, 92, 101));
            painter.drawLine(x, top + RulerHeight - 9, x, top + RulerHeight - 1);
            painter.setPen(QColor(210, 214, 220));
            painter.drawText(x + 4, top + 15, timeLabel(second));
            painter.setPen(QColor(130, 137, 146));
            painter.drawText(x + 4, top + 28, QString::number(frame));
        });
        painter.setPen(QPen(QColor(69, 181, 222), 2));
        painter.drawLine(frameToX(model_.inPointFrame()), top, frameToX(model_.inPointFrame()), top + RulerHeight);
        painter.setPen(QPen(QColor(237, 167, 73), 2));
        painter.drawLine(frameToX(model_.outPointFrame()), top, frameToX(model_.outPointFrame()), top + RulerHeight);
        paintTimelineMarkers(painter);
    }

    // Arrow and running frame number on the ruler.
    // Over the playhead, but not under the headers as long as it is in view.
    int badgeLeft(int x) const {
        const int left = x - PlayheadBadgeWidth / 2;
        return x >= TimelineOriginX ? std::max(left, TimelineOriginX) : left;
    }

    void paintPlayheadBadge(QPainter& painter, int x) const {
        const int top = 0;
        painter.setBrush(QColor(245, 82, 82));
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(QPolygon{QPoint(x - 5, top + RulerHeight - 8), QPoint(x + 5, top + RulerHeight - 8),
                                     QPoint(x, top + RulerHeight - 1)});
        const QRect badge(badgeLeft(x), top + 1, PlayheadBadgeWidth, 17);
        painter.setBrush(QColor(200, 60, 60));
        painter.drawRoundedRect(badge, 3, 3);
        painter.setPen(Qt::white);
        painter.drawText(badge, Qt::AlignCenter, QString::number(model_.playheadFrame()));
        painter.setBrush(Qt::NoBrush);
    }

    // Mute and solo of an audio track are those of its strip in the mix.
    TrackHeaders::State headerState(const TimelineTrack& track) const {
        TrackHeaders::State state{track.muted, track.solo};
        if (track.type == TimelineTrackType::Audio) {
            const auto strip = strips_.find(track.id);
            state.muted = strip != strips_.end() && strip->second.muted;
            state.solo = strip != strips_.end() && strip->second.solo;
            state.expandable = true;
            state.expanded = isExpanded(track.id);
            state.armed = track.id == armedTrack_;
            state.recording = state.armed && recording_;
            state.input = input_;
        }
        state.patched = track.id == patch_.first || track.id == patch_.second;
        state.patchHover = patchDrag_ && patchDrag_->trackId == track.id;
        state.highlighted = track.id == dropTrackId_;
        return state;
    }

    // Which channels of an open track are not heard.
    std::uint16_t silentChannels(int trackId) const {
        const auto strip = strips_.find(trackId);
        return strip == strips_.end() ? std::uint16_t{0}
                                      : AudioTrackMix::channelMuteMask(strip->second.channelMutes, strip->second.channelSolos,
                                                                       channelsOf(trackId).count);
    }
    TrackHeaders::Channel channelState(int trackId, int channel) const {
        TrackHeaders::Channel state;
        state.label = QString::fromLatin1(channelsOf(trackId).label(channel));
        if (const auto strip = strips_.find(trackId); strip != strips_.end()) {
            state.muted = (strip->second.channelMutes >> channel & 1U) != 0;
            state.solo = (strip->second.channelSolos >> channel & 1U) != 0;
        }
        state.silent = isSilent(trackId) || (silentChannels(trackId) >> channel & 1U) != 0;
        if (const auto levels = channelLevels_.find(trackId); levels != channelLevels_.end()) {
            state.level = levels->second[static_cast<std::size_t>(channel)];
        }
        return state;
    }

    TrackHeaders::Output outputState(int trackId, int speaker) const {
        const LiveLanes::Meter meter = outputs_.meter(trackId, speaker);
        return {QString::fromLatin1(speakerLayoutInfo(bus_).speakers[static_cast<std::size_t>(speaker)].label),
                meter.level, meter.hold, meter.clipped};
    }

    void paintHeaders(QPainter& painter, const TrackRowRange& shown) const {
        painter.fillRect(QRect(0, 0, TimelineOriginX, height()), QColor(29, 31, 35));
        painter.save();
        painter.setClipRect(QRect(0, headHeight(), TimelineOriginX, height()), Qt::IntersectClip);
        for (int row = shown.first; row < shown.last; ++row) {
            const TimelineTrack& track = trackOfRow(row);
            const QRect area(0, rowTop(row), TrackHeaders::Width, rowHeight(row) - RowGap);
            if (const int speaker = rowMap_.outputOf(row); speaker >= 0) {
                TrackHeaders::paintOutput(painter, area, outputState(track.id, speaker));
            } else if (const int channel = rowMap_.channelOf(row); channel >= 0) {
                TrackHeaders::paintChannel(painter, area, channelState(track.id, channel));
            } else {
                TrackHeaders::paint(painter, area, track, headerState(track));
            }
        }
        painter.restore();
        const QRect box(0, 0, TrackHeaders::Width, RulerHeight - 1);
        painter.fillRect(box, QColor(43, 45, 50));
        painter.setPen(QColor(170, 176, 185));
        painter.drawText(box.adjusted(10, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, tr("+ Track"));
    }

    // The clips of one row in the exposed part, with the transitions on top.
    void paintLane(QPainter& painter, int row, const QRect& exposed) {
        const TimelineLanes& lanes = model_.lanes();
        const TimelineLanes::Lane& lane = laneOfRow(row);
        if (const int speaker = rowMap_.outputOf(row); speaker >= 0) {
            if (outputs_.sampleRate() > 0) {
                paintEnvelope(painter, QRect(TimelineOriginX, rowTop(row), width() - TimelineOriginX, rowHeight(row) - RowGap), exposed,
                              outputs_.sampleRate(), QColor(96, 200, 212), [&](std::int64_t from, std::int64_t to) {
                                  return outputs_.between(lane.trackId, speaker, from, to);
                              });
            }
            return;
        }
        const auto [first, last] = slotsIn(lane, exposed.left() - 3, exposed.right() + 3);
        const int channel = rowMap_.channelOf(row);
        const bool hidden = lane.video ? (lane.flags & TimelineLanes::Hidden) != 0
                                       : isSilent(lane.trackId) ||
                                             (channel >= 0 && (silentChannels(lane.trackId) >> channel & 1U) != 0);
        int smallUntil = -1; // right end of the last small clip, and its colour
        QColor smallColor;
        for (int slot = first; slot < last; ++slot) {
            const TimelineClip& clip = clipOfSlot(slot);
            const QRect clipRect = clipRectOf(clip, row);
            const bool selected = model_.isSelected(clip.id);
            const bool off = (lanes.flags(slot) & TimelineLanes::Disabled) != 0;
            const QColor clipColor = off ? (selected ? QColor(82, 86, 94) : QColor(52, 54, 59))
                : clip.colour > 0 && clip.colour <= static_cast<int>(timelinePaints().size())
                              ? QColor::fromRgb(timelinePaints()[static_cast<std::size_t>(clip.colour - 1)].colour).darker(selected ? 165 : 230)
                : !lane.video ? (selected ? QColor(91, 73, 132) : QColor(71, 61, 93))
                              : (selected ? QColor(50, 105, 154) : QColor(57, 78, 96));
            if (channel >= 0) { // the clip again, one of its channels
                painter.fillRect(clipRect, clipColor.darker(125));
                paintWaveform(painter, clip, clipRect, exposed, channel);
                continue;
            }
            if (clipRect.width() < SmallestDetailedClip) {
                // A whole film in one window: thousands of clips a few pixels
                // wide, often several on one pixel. Their colour says it all.
                if (clipRect.right() > smallUntil || clipColor != smallColor) {
                    painter.fillRect(clipRect, clipColor);
                    smallUntil = clipRect.right();
                    smallColor = clipColor;
                }
                continue;
            }
            painter.fillRect(clipRect, clipColor);
            painter.setPen(selected ? QColor(150, 203, 246) : QColor(91, 123, 149));
            painter.drawRect(clipRect);
            const QColor handleColor = lane.video ? QColor(116, 176, 222) : QColor(186, 152, 223);
            painter.fillRect(QRect(clipRect.left(), clipRect.top(), 4, clipRect.height()), handleColor);
            painter.fillRect(QRect(clipRect.right() - 3, clipRect.top(), 4, clipRect.height()), handleColor);
            if (!lane.video) {
                paintWaveform(painter, clip, clipRect, exposed, VisualRowMap::MainRow);
            }
            painter.setPen(off ? QColor(150, 154, 162) : QColor(Qt::white));
            // The name stays in view as long as something of the clip does.
            QRect label = clipRect.adjusted(8, 0, -7, 0);
            label.setLeft(std::max(label.left(), TimelineOriginX + 4));
            painter.drawText(label, Qt::AlignVCenter | Qt::TextSingleLine,
                             painter.fontMetrics().elidedText(clipLabel(clip, lane.video), Qt::ElideRight, label.width()));
            paintFades(painter, clip, clipRect);
            paintFadeHandles(painter, clip, clipRect);
            if ((lanes.flags(slot) & TimelineLanes::HasMarkers) != 0) {
                paintMarkers(painter, clip, clipRect);
            }
        }
        // A transition reaches over the cut: the clip behind the exposed part
        // may have one that reaches into it.
        for (int slot = first; lane.video && channel < 0 && slot < std::min(last + 1, lane.end()); ++slot) {
            paintTransition(painter, clipOfSlot(slot), row);
        }
        if (hidden) {
            painter.fillRect(QRect(exposed.left(), rowTop(row), exposed.width(), rowHeight(row) - RowGap),
                             QColor(20, 22, 26, 130));
        }
    }

    QString clipLabel(const TimelineClip& clip, bool video) const {
        const QString name = TimelineWidget::clipName(clip);
        return video ? name
               : clip.audioStream < 0
                   ? QStringLiteral("♪ ") + name
                   : QStringLiteral("♪%1 ").arg(clip.audioStream + 1) + name;
    }

    // Muted, or another strip is solo.
    bool isSilent(int trackId) const {
        const auto strip = strips_.find(trackId);
        return strip != strips_.end() ? strip->second.muted || (anySolo_ && !strip->second.solo) : anySolo_;
    }

    void paintTransition(QPainter& painter, const TimelineClip& clip, int row) const {
        const TransitionWindow window = model_.transitionWindow(clip);
        if (window.frames <= 0) {
            return;
        }
        const QRect area = transitionRect(window, row);
        QLinearGradient ramp(area.topLeft(), area.topRight());
        ramp.setColorAt(0.0, QColor(240, 200, 90, 40));
        ramp.setColorAt(1.0, QColor(240, 200, 90, 150));
        painter.fillRect(area, ramp);
        const bool selected = selectedEffectIsTransition_ && selectedEffectClipId_ == clip.id;
        painter.setPen(QPen(selected ? QColor(255, 244, 200) : QColor(240, 200, 90), selected ? 2 : 1));
        painter.drawRect(area.adjusted(0, 0, -1, -1));
        painter.drawLine(area.bottomLeft(), area.topRight());
        if (selected) {
            // Grips on both borders: drag to lengthen or shorten.
            painter.fillRect(QRect(area.left(), area.top(), 3, area.height()), QColor(255, 244, 200));
            painter.fillRect(QRect(area.right() - 2, area.top(), 3, area.height()), QColor(255, 244, 200));
        }
        transitionLabel(painter, area,
                        tr("%1 %2f")
                            .arg(TimelineEffect::transitionName(window.incoming->transition.kind))
                            .arg(window.frames));
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }

        setFocus();
        bypassSnapping_ = event->modifiers() & (Qt::AltModifier | Qt::ControlModifier);
        pressPosition_ = event->position().toPoint();
        const int frame = frameAtX(pressPosition_.x());
        const int trackId = trackIdAtY(pressPosition_.y());
        if (const int row = rowAt(pressPosition_.y());
            inHeader(pressPosition_) && row >= 0 && rowMap_.outputOf(row) >= 0) {
            outputs_.clearClip(trackId, rowMap_.outputOf(row));
            update();
            return;
        } else if (inHeader(pressPosition_) && row >= 0 && rowMap_.channelOf(row) >= 0) {
            const TrackHeaders::Part part = TrackHeaders::channelPartAt(pressPosition_ - QPoint(0, rowTop(row)), rowHeight(row) - RowGap);
            if (part != TrackHeaders::Part::Name) {
                channelPressed_(trackId, rowMap_.channelOf(row), part);
            }
            return;
        }
        if (captionArea().contains(pressPosition_)) {
            draggedCaption_ = captionAt(pressPosition_);
            captionPressed_(draggedCaption_.index);
            dragMode_ = draggedCaption_.index >= 0 ? DragMode::PressCaption : DragMode::None;
            return;
        }
        if (inHeader(pressPosition_)) {
            if (inRuler(pressPosition_)) {
                headerMenu_(-1, event->globalPosition().toPoint());
            } else if (trackId >= 0) {
                const TrackHeaders::Part part = headerPartAt(pressPosition_);
                if (part == TrackHeaders::Part::Patch) { // taken along until the button is released
                    patchDrag_ = {trackId, model_.isVideoTrack(trackId)};
                    update();
                } else {
                    headerPressed_(trackId, part);
                }
            }
            return;
        }
        if (cutToolActive_) {
            if (trackId >= 0 && cut_) {
                cut_(frame, trackId);
            }
            return;
        }
        if (trimActive_ && trackId >= 0) {
            const TimelineClip* clip = clipAt(pressPosition_);
            const bool atStart = clip && pressPosition_.x() * 2 < frameToX(clip->startFrame) + frameToX(clip->endFrame());
            if (clip && trimBegin_ && trimBegin_(clip->id, atStart)) {
                dragMode_ = DragMode::Trim;
            }
            return;
        }
        if (const KeyHit key = keyAt(pressPosition_); key.row) {
            pressedKey_ = {key.row->trackId, key.row->kind, static_cast<int>(key.frame)};
            dragMode_ = DragMode::PressKey;
            return;
        }
        // Fade handles first: they sit on top of the clip body and its trims.
        if (const FadeHit fade = fadeHandleAt(pressPosition_); fade.clipId >= 0) {
            const TimelineClip* clip = model_.clipById(fade.clipId);
            if (select_) {
                select_(fade.clipId);
            }
            if (edgeEffectClicked_) {
                edgeEffectClicked_(fade.clipId, fade.fadeIn ? ClipEdge::Start : ClipEdge::End, false);
            }
            draggedClipId_ = fade.clipId;
            dragMode_ = fade.fadeIn ? DragMode::FadeIn : DragMode::FadeOut;
            fadeStartIn_ = clip ? clip->fadeInFrames : 0;
            fadeStartOut_ = clip ? clip->fadeOutFrames : 0;
            dragBegin_(dragMode_, draggedClipId_);
            update();
            return;
        }
        // Transitions over a cut: the border changes the length, the body
        // selects it (Inspector).
        if (const TransitionHit hit = transitionAt(pressPosition_); hit.clipId >= 0) {
            if (edgeEffectClicked_) {
                edgeEffectClicked_(hit.clipId, ClipEdge::Start, true);
            }
            if (hit.onBorder) {
                draggedClipId_ = hit.clipId;
                dragMode_ = DragMode::TransitionLength;
                dragBegin_(dragMode_, draggedClipId_);
            }
            return;
        }
        if (edgeEffectClicked_) {
            edgeEffectClicked_(-1, ClipEdge::Start, false);
        }
        pressToggles_ = false;
        if (const TimelineClip* clip = clipAt(pressPosition_)) {
            const int id = clip->id;
            const int left = frameToX(clip->startFrame);
            const int right = frameToX(clip->endFrame());
            if (event->modifiers() & Qt::ShiftModifier) {
                selectUpTo(*clip);
                return;
            }
            draggedClipId_ = id;
            dragFrameOffset_ = frame - clip->startFrame;
            dragMode_ = std::abs(pressPosition_.x() - left) <= ClipHandleHitWidth    ? DragMode::TrimLeft
                        : std::abs(pressPosition_.x() - right) <= ClipHandleHitWidth ? DragMode::TrimRight
                                                                                     : DragMode::SelectOrMove;
            // Ctrl adds the clip or takes it away; held in a drag it moves
            // without snapping, so that is known only when the button is up.
            pressToggles_ = event->modifiers() & Qt::ControlModifier;
            if (!pressToggles_) {
                select_(id);
            }
            if (dragMode_ != DragMode::SelectOrMove) {
                dragBegin_(dragMode_, draggedClipId_);
            }
            return;
        }

        // The click goes exactly there. On the tracks a drag puts a frame
        // around clips; in the ruler it takes the playhead along, and snaps.
        if (inRuler(pressPosition_)) {
            dragMode_ = DragMode::Scrub;
            scrubSnaps_ = false;
            seek_(frame, trackId, false);
            return;
        }
        dragMode_ = DragMode::PressBand;
        bandAnchor_ = QPointF(scale_.frameAt(pressPosition_.x() - TimelineOriginX), pressPosition_.y() + scrollY_);
        bandBase_.clear();
        if (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) {
            bandBase_ = model_.selection();
        } else {
            seek_(frame, trackId, false);
        }
    }

    // Shift: everything between the primary clip and this one, in time and
    // over the tracks.
    void selectUpTo(const TimelineClip& clip) {
        const TimelineClip* from = model_.selectedClip();
        const TimelineClip& other = from ? *from : clip;
        const int a = trackIndex(other.trackId);
        const int b = trackIndex(clip.trackId);
        setSelection_(model_.clipsWithin(std::min(other.startFrame, clip.startFrame), std::max(other.endFrame(), clip.endFrame()),
                                         tracksOfRows(std::min(a < 0 ? b : a, b), std::max(a, b) + 1)),
                      true);
    }
    std::vector<int> tracksOfRows(int first, int last) const {
        std::vector<int> tracks;
        for (int row = std::max(0, first); row < last; ++row) {
            if (tracks.empty() || tracks.back() != trackOfRow(row).id) {
                tracks.push_back(trackOfRow(row).id);
            }
        }
        return tracks;
    }
    // It stays on what it was put around when the timeline scrolls below it.
    void dragBand(const QPoint& position) {
        const QPoint anchor(TimelineOriginX + pixels(scale_.at(bandAnchor_.x())), static_cast<int>(bandAnchor_.y()) - scrollY_);
        band_ = QRect(anchor, position).normalized().intersected(QRect(TimelineOriginX, headHeight(), width(), height()));
        const TrackRowRange rows = rowsIn(band_);
        std::vector<int> ids = model_.clipsWithin(static_cast<int>(std::floor(scale_.frameAt(band_.left() - TimelineOriginX))),
                                                  static_cast<int>(std::ceil(scale_.frameAt(band_.right() - TimelineOriginX))),
                                                  tracksOfRows(rows.first, rows.last));
        ids.insert(ids.end(), bandBase_.begin(), bandBase_.end());
        setSelection_(std::move(ids), false);
        update();
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        const QPoint position = event->position().toPoint();
        if (event->button() == Qt::LeftButton && captionArea().contains(position)) {
            if (captionAt(position).index >= 0) {
                captionOpened_();
            }
            return;
        }
        const int row = inHeader(position) ? rowAt(position.y()) : -1;
        if (event->button() == Qt::LeftButton && row >= 0 && rowMap_.channelOf(row) < 0 &&
            headerPartAt(position) == TrackHeaders::Part::Name) {
            headerRename_(trackOfRow(row).id);
            return;
        }
        mousePressEvent(event); // a second click is a click
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        const QPoint position = event->position().toPoint();
        const int frame = frameAtX(position.x());
        if (patchDrag_) {
            const int trackId = trackIdAtY(position.y());
            if (trackId >= 0 && model_.isVideoTrack(trackId) == patchDrag_->video && trackId != patchDrag_->trackId) {
                patchDrag_->trackId = trackId;
                update();
            }
            return;
        }
        if (cutToolActive_) {
            updateCutPreview(position);
            return;
        }
        if (!(event->buttons() & Qt::LeftButton)) {
            updateCursor(position);
            return;
        }

        bypassSnapping_ = event->modifiers() & (Qt::AltModifier | Qt::ControlModifier);
        if ((position - pressPosition_).manhattanLength() >= QApplication::startDragDistance()) {
            if (pressToggles_) {
                pressToggles_ = false;
                select_(draggedClipId_);
            }
            if (dragMode_ == DragMode::PressBand) {
                dragMode_ = DragMode::Band;
            } else if (dragMode_ == DragMode::SelectOrMove) {
                dragMode_ = DragMode::Move;
                dragBegin_(dragMode_, draggedClipId_);
            } else if (dragMode_ == DragMode::PressKey) {
                dragMode_ = DragMode::AudioKey;
                dragBegin_(dragMode_, -1);
            } else if (dragMode_ == DragMode::PressCaption) {
                dragMode_ = DragMode::Caption;
                dragBegin_(dragMode_, -1);
            } else if (dragMode_ == DragMode::Scrub && !scrubSnaps_) {
                scrubSnaps_ = true;
                dragBegin_(dragMode_, -1);
            }
        }

        switch (dragMode_) {
        case DragMode::Scrub:
            if (seek_) {
                seek_(frame, trackIdAtY(position.y()), scrubSnaps_);
            }
            break;
        case DragMode::Band:
            dragBand(position);
            break;
        case DragMode::AudioKey:
            keyDrag_(pressedKey_.trackId, pressedKey_.kind, pressedKey_.frame,
                     std::max(0, pressedKey_.frame + frame - frameAtX(pressPosition_.x())));
            break;
        case DragMode::Caption:
            captionDragged_(draggedCaption_, frame - frameAtX(pressPosition_.x()));
            break;
        case DragMode::Move: {
            const int targetTrackId = trackIdAtY(position.y());
            if (targetTrackId >= 0 && move_) {
                move_(draggedClipId_, targetTrackId,
                      std::max(0, frame - dragFrameOffset_), false);
            }
            break;
        }
        case DragMode::TrimLeft:
            if (!pressToggles_) {
                trimLeft_(draggedClipId_, frame);
            }
            break;
        case DragMode::TrimRight:
            if (!pressToggles_) {
                trimRight_(draggedClipId_, frame);
            }
            break;
        case DragMode::FadeIn:
        case DragMode::FadeOut:
            dragFade(position, false);
            break;
        case DragMode::TransitionLength:
            dragTransitionLength(position, false);
            break;
        case DragMode::Trim:
            trimMove_(static_cast<int>(std::lround(static_cast<double>(position.x() - pressPosition_.x()) / scale_.pixelsPerFrame)));
            break;
        case DragMode::None:
        case DragMode::PressBand:
        case DragMode::SelectOrMove:
        case DragMode::PressKey:
        case DragMode::PressCaption:
            break;
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && patchDrag_) {
            const int trackId = std::exchange(patchDrag_, std::nullopt)->trackId;
            headerPressed_(trackId, TrackHeaders::Part::Patch);
            update();
        } else if (event->button() == Qt::LeftButton) {
            if (std::exchange(pressToggles_, false)) {
                toggle_(draggedClipId_);
                dragMode_ = dragMode_ == DragMode::SelectOrMove ? DragMode::None : dragMode_;
            }
            if (dragMode_ == DragMode::Trim) {
                trimEnd_();
            } else if (dragMode_ == DragMode::Band) {
                dragBand(event->position().toPoint());
                setSelection_(model_.selection(), true);
            } else if (dragMode_ == DragMode::FadeIn || dragMode_ == DragMode::FadeOut) {
                dragFade(event->position().toPoint(), true);
                QToolTip::hideText();
                if (edgeEffectClicked_) {
                    edgeEffectClicked_(draggedClipId_,
                                       dragMode_ == DragMode::FadeIn ? ClipEdge::Start : ClipEdge::End,
                                       false);
                }
            } else if (dragMode_ == DragMode::TransitionLength) {
                dragTransitionLength(event->position().toPoint(), true);
                QToolTip::hideText();
            } else if (dragMode_ == DragMode::SelectOrMove) {
                const int trackId = trackIdAtY(event->position().toPoint().y());
                if (seek_) {
                    seek_(frameAtX(event->position().toPoint().x()), trackId, false);
                }
                // A click into the ramp of a fade means the fade.
                if (const std::optional<ClipEdge> ramp = fadeAt(draggedClipId_, pressPosition_); ramp && edgeEffectClicked_) {
                    edgeEffectClicked_(draggedClipId_, *ramp, false);
                }
            } else if (dragMode_ == DragMode::PressKey) {
                seek_(pressedKey_.frame, pressedKey_.trackId, false);
            } else if (dragMode_ == DragMode::Move && move_) {
                const QPoint position = event->position().toPoint();
                const int trackId = trackIdAtY(position.y());
                if (trackId >= 0) {
                    move_(draggedClipId_, trackId,
                          std::max(0, frameAtX(position.x()) - dragFrameOffset_), true);
                }
            }
            const bool edited = dragMode_ != DragMode::None && dragMode_ != DragMode::SelectOrMove &&
                                dragMode_ != DragMode::PressBand && dragMode_ != DragMode::Band &&
                                dragMode_ != DragMode::PressKey && dragMode_ != DragMode::PressCaption && dragMode_ != DragMode::Trim;
            dragMode_ = DragMode::None;
            draggedClipId_ = -1;
            if (edited) {
                dragEnd_();
            }
            update();
            updateCursor(event->position().toPoint());
        }
        QWidget::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape && patchDrag_) {
            patchDrag_.reset();
            update();
            return;
        }
        if (event->key() == Qt::Key_Escape && dragMode_ != DragMode::None) {
            const DragMode was = std::exchange(dragMode_, DragMode::None);
            draggedClipId_ = -1;
            pressToggles_ = false;
            if (was == DragMode::Band) {
                setSelection_(std::move(bandBase_), true);
            } else if (was != DragMode::PressBand) {
                dragCancel_();
            }
            update();
            return;
        }
        QWidget::keyPressEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        clearCutPreview();
        QWidget::leaveEvent(event);
    }

    void enterEvent(QEnterEvent* event) override {
        QWidget::enterEvent(event);
        refreshPointerState();
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        if (draggedEffect(event->mimeData()) || hasLocalFile(event->mimeData()) ||
            isComposition(event->mimeData())) {
            event->acceptProposedAction();
        }
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (const std::optional<TimelineEffect> effect = draggedEffect(event->mimeData())) {
            // Valid (green / amber) or blocked (red) at the hovered edge.
            if (updateEffectPreview(*effect, event->position().toPoint())) {
                event->acceptProposedAction();
            } else {
                event->ignore();
            }
            return;
        }
        const int trackId = trackIdAtY(event->position().toPoint().y());
        const TimelineTrack* track = trackId >= 0 ? model_.trackById(trackId) : nullptr;
        const bool composition = isComposition(event->mimeData());
        if (track && (composition ? track->type == TimelineTrackType::Video : hasLocalFile(event->mimeData()))) {
            dropTrackId_ = trackId;
            dropFrame_ = frameAtX(event->position().toPoint().x());
            update();
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override {
        dropTrackId_ = -1;
        effectPreview_.reset();
        update();
        event->accept();
    }

    void dropEvent(QDropEvent* event) override {
        if (const std::optional<TimelineEffect> effect = draggedEffect(event->mimeData())) {
            const bool allowed = updateEffectPreview(*effect, event->position().toPoint());
            if (effectPreview_ && applyEffect_) {
                // Blocked drops are applied too: the widget reports why.
                applyEffect_(*effect, effectPreview_->clipId, effectPreview_->edge);
            }
            if (allowed) {
                event->acceptProposedAction();
            } else {
                event->ignore();
            }
            effectPreview_.reset();
            update();
            return;
        }
        const int trackId = trackIdAtY(event->position().toPoint().y());
        const auto urls = event->mimeData()->urls();
        if (isComposition(event->mimeData())) {
            if (trackId >= 0 && compositionDrop_) {
                compositionDrop_(trackId, frameAtX(event->position().toPoint().x()),
                                 QString::fromUtf8(event->mimeData()->data(QLatin1String(TimelineTemplateMimeType))));
                event->acceptProposedAction();
            } else {
                event->ignore();
            }
        } else if (trackId >= 0 && !urls.isEmpty() && urls.constFirst().isLocalFile() && drop_) {
            drop_(urls.constFirst().toLocalFile(), trackId,
                  frameAtX(event->position().toPoint().x()));
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
        dropTrackId_ = -1;
        update();
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        if (inHeader(event->pos())) {
            const int row = rowAt(event->pos().y());
            if (row >= 0 && rowMap_.channelOf(row) < 0 && armMenu_ && headerPartAt(event->pos()) == TrackHeaders::Part::Arm) {
                armMenu_(trackOfRow(row).id, event->globalPos());
                return;
            }
            headerMenu_(trackIdAtY(event->pos().y()), event->globalPos());
            return;
        }
        if (const TransitionHit hit = transitionAt(event->pos()); hit.clipId >= 0) {
            edgeEffectClicked_(hit.clipId, ClipEdge::Start, true);
            QMenu menu(this);
            menu.addAction(tr("Remove %1").arg(TimelineEffect::transitionName(model_.clipById(hit.clipId)->transition.kind)), this,
                           [this, id = hit.clipId] { removeEdgeEffect_(id, ClipEdge::Start); });
            menu.exec(event->globalPos());
            return;
        }
        const TimelineClip* clip = clipAt(event->pos());
        if (edgeEffectClicked_) {
            edgeEffectClicked_(-1, ClipEdge::Start, false);
        }
        if (clip) {
            select_(clip->id);
        }
        QMenu menu(this);
        clipMenu_(menu, clip != nullptr, frameAtX(event->pos().x()));
        const auto addRemoval = [&](ClipEdge edge) {
            const bool start = edge == ClipEdge::Start;
            QString text;
            if (TimelineEffectRules::transitionFramesInside(model_, *clip, edge) > 0) {
                const TimelineClip* incoming = start ? clip : model_.nextAdjacentClip(*clip);
                text = tr("Remove %1 at the clip %2")
                           .arg(TimelineEffect::transitionName(incoming->transition.kind),
                                start ? tr("start") : tr("end"));
            } else if ((start ? clip->fadeInFrames : clip->fadeOutFrames) > 0) {
                text = start ? tr("Remove Fade In") : tr("Remove Fade Out");
            }
            if (!text.isEmpty()) {
                const int clipId = clip->id;
                menu.addAction(text, this, [this, clipId, edge] { removeEdgeEffect_(clipId, edge); });
            }
        };
        if (clip && model_.isVideoClip(*clip)) {
            addRemoval(ClipEdge::Start);
            addRemoval(ClipEdge::End);
        }
        menu.exec(event->globalPos());
    }

private:
    struct EffectTarget {
        int clipId = -1;
        ClipEdge edge = ClipEdge::Start;
    };

    struct EffectPreview {
        int clipId = -1;
        ClipEdge edge = ClipEdge::Start;
        TimelineEffect effect;
        TimelineEffectDrop drop;
    };

    static std::optional<TimelineEffect> draggedEffect(const QMimeData* mimeData) {
        if (!mimeData || !mimeData->hasFormat(QLatin1String(TimelineEffectMimeType))) {
            return std::nullopt;
        }
        return TimelineEffect::fromId(
            QString::fromUtf8(mimeData->data(QLatin1String(TimelineEffectMimeType))));
    }

    struct KeyHit {
        const KeyRow* row = nullptr;
        std::int64_t frame = 0;
    };

    // Middle of a row of keys, from the bottom of the clips up.
    int keyRowY(const KeyRow& row) const {
        const int shown = trackIndex(row.trackId);
        return rowTop(shown) + rowHeight(shown) - RowGap - std::min(10, rowHeight(shown) / 5) - row.place * KeyRowHeight;
    }

    void paintKeys(QPainter& painter, const QRect& exposed) const {
        const std::int64_t first = frameAtX(exposed.left() - KeyRadius) - 1;
        const std::int64_t last = frameAtX(exposed.right() + KeyRadius) + 1;
        painter.setPen(QPen(QColor(18, 20, 24), 1));
        for (const KeyRow& row : keyRows_) {
            if (trackIndex(row.trackId) < 0) {
                continue;
            }
            const int y = keyRowY(row);
            painter.setBrush(keyColour(row.kind));
            for (auto frame = std::lower_bound(row.frames.begin(), row.frames.end(), first);
                 frame != row.frames.end() && *frame <= last; ++frame) {
                const int x = frameToX(static_cast<int>(*frame));
                painter.drawPolygon(QPolygon{QPoint(x, y - KeyRadius - 1), QPoint(x + KeyRadius + 1, y),
                                             QPoint(x, y + KeyRadius + 1), QPoint(x - KeyRadius - 1, y)});
            }
        }
        painter.setBrush(Qt::NoBrush);
    }

    KeyHit keyAt(const QPoint& position) const {
        const int trackId = trackIdAtY(position.y());
        if (!keysVisible_ || trackId < 0 || inHeader(position) || model_.isTrackLocked(trackId)) {
            return {};
        }
        for (const KeyRow& row : keyRows_) {
            if (row.trackId != trackId || std::abs(position.y() - keyRowY(row)) > KeyHitRadius) {
                continue;
            }
            const auto after = std::lower_bound(row.frames.begin(), row.frames.end(), frameAtX(position.x()));
            KeyHit nearest;
            int distance = KeyHitRadius + 1;
            for (const auto key : {after, after == row.frames.begin() ? row.frames.end() : after - 1}) {
                if (key != row.frames.end() &&
                    std::abs(frameToX(static_cast<int>(*key)) - position.x()) < distance) {
                    distance = std::abs(frameToX(static_cast<int>(*key)) - position.x());
                    nearest = {&row, *key};
                }
            }
            if (nearest.row) {
                return nearest;
            }
        }
        return {};
    }

    // Calls visit(clip) for the clips of the track under `position` within
    // `reach` pixels of it, from the left, until it returns true.
    template<typename Visit>
    void visitClipsAt(const QPoint& position, int reach, const Visit& visit) const {
        const int row = inHeader(position) ? -1 : rowAt(position.y());
        if (row < 0) {
            return;
        }
        const auto [first, last] = slotsIn(laneOfRow(row), position.x() - reach, position.x() + reach);
        for (int slot = first; slot < last && !visit(clipOfSlot(slot)); ++slot) {
        }
    }

    // The clip under `position`, null = none; at a cut the left one.
    const TimelineClip* clipAt(const QPoint& position) const {
        const TimelineClip* found = nullptr;
        visitClipsAt(position, 1, [&](const TimelineClip& clip) {
            if (position.x() >= frameToX(clip.startFrame) && position.x() <= frameToX(clip.endFrame())) {
                found = &clip;
            }
            return found != nullptr;
        });
        return found;
    }

    // The clip under `position` and its nearer edge.
    std::optional<EffectTarget> effectTargetAt(const QPoint& position) const {
        const TimelineClip* clip = clipAt(position);
        if (!clip) {
            return std::nullopt;
        }
        return EffectTarget{clip->id, position.x() * 2 < frameToX(clip->startFrame) + frameToX(clip->endFrame())
                                          ? ClipEdge::Start : ClipEdge::End};
    }

    // Evaluates the hovered drop; true if it is allowed.
    bool updateEffectPreview(const TimelineEffect& effect, const QPoint& position) {
        const std::optional<EffectTarget> target = effectTargetAt(position);
        if (!target || !evaluateEffect_) {
            if (effectPreview_) {
                effectPreview_.reset();
                update();
            }
            return false;
        }
        effectPreview_ = EffectPreview{target->clipId, target->edge, effect,
                                       evaluateEffect_(effect, target->clipId, target->edge)};
        update();
        return effectPreview_->drop.allowed();
    }

    // Drop feedback: the area the effect would take, or a red bar on the
    // blocked edge, plus the verdict as text.
    void paintEffectPreview(QPainter& painter) const {
        if (!effectPreview_) {
            return;
        }
        const TimelineClip* clip = model_.clipById(effectPreview_->clipId);
        const int row = clip ? trackIndex(clip->trackId) : -1;
        if (row < 0) {
            return;
        }
        const TimelineEffectDrop& drop = effectPreview_->drop;
        const QColor colour = drop.verdict == TimelineEffectDrop::Verdict::Allowed
            ? QColor(84, 200, 120)
            : drop.verdict == TimelineEffectDrop::Verdict::Warning ? QColor(240, 180, 60)
                                                                    : QColor(232, 80, 80);
        const int top = rowTop(row) + 3;
        const int height = rowHeight(row) - 8;
        const TimelineEffect::Kind kind = effectPreview_->effect.kind;
        const bool atStart = kind == TimelineEffect::Kind::FadeIn ||
            (kind == TimelineEffect::Kind::Transition && effectPreview_->edge == ClipEdge::Start);
        const int edgeX = frameToX(atStart ? clip->startFrame : clip->endFrame());
        if (drop.allowed()) {
            const int width = std::max(6, widthOf(drop.frames));
            int left = edgeX - width / 2; // transitions: centred on the cut
            if (kind == TimelineEffect::Kind::FadeIn) {
                left = edgeX;
            } else if (kind == TimelineEffect::Kind::FadeOut) {
                left = edgeX - width;
            }
            QColor fill = colour;
            fill.setAlpha(70);
            painter.fillRect(QRect(left, top, width, height), fill);
            painter.setPen(QPen(colour, 1));
            painter.drawRect(QRect(left, top, width, height).adjusted(0, 0, -1, -1));
        }
        painter.fillRect(QRect(edgeX - 2, top - 2, 4, height + 4), colour);
        const QFontMetrics metrics = painter.fontMetrics();
        const QString text =
            metrics.elidedText(drop.message, Qt::ElideRight, std::max(80, this->width() - 20));
        const int boxWidth = metrics.horizontalAdvance(text) + 12;
        const int boxLeft = std::clamp(edgeX - boxWidth / 2, TimelineOriginX,
                                       std::max(TimelineOriginX, this->width() - boxWidth - 4));
        const int boxTop = std::max(0, top - metrics.height() - 6);
        const QRect box(boxLeft, boxTop, boxWidth, metrics.height() + 4);
        painter.fillRect(box, QColor(24, 26, 30, 235));
        painter.setPen(QPen(colour, 1));
        painter.drawRect(box.adjusted(0, 0, -1, -1));
        painter.setPen(QColor(236, 238, 242));
        painter.drawText(box, Qt::AlignCenter, text);
    }

    // Fade dots only where no transition sits (they never meet at an edge).
    bool fadeHandleAllowed(const TimelineClip& clip, bool fadeIn) const {
        return TimelineEffectRules::transitionFramesInside(
                   model_, clip, fadeIn ? ClipEdge::Start : ClipEdge::End) == 0;
    }

    // Fade length from the horizontal drag distance since the press.
    void dragFade(const QPoint& position, bool finished) {
        const TimelineClip* clip = model_.clipById(draggedClipId_);
        if (!clip || !fade_) {
            return;
        }
        const int delta = static_cast<int>(std::lround(
            static_cast<double>(position.x() - pressPosition_.x()) / scale_.pixelsPerFrame));
        int fadeIn = std::min(clip->fadeInFrames, clip->durationFrames);
        int fadeOut = std::min(clip->fadeOutFrames, clip->durationFrames);
        if (dragMode_ == DragMode::FadeIn) {
            fadeIn = std::clamp(fadeStartIn_ + delta, 0,
                                TimelineEffectRules::fadeRoom(model_, *clip, ClipEdge::Start));
        } else {
            fadeOut = std::clamp(fadeStartOut_ - delta, 0,
                                 TimelineEffectRules::fadeRoom(model_, *clip, ClipEdge::End));
        }
        fade_(draggedClipId_, fadeIn, fadeOut, finished);
        if (const TimelineClip* changed = model_.clipById(draggedClipId_); changed && !finished) {
            const bool in = dragMode_ == DragMode::FadeIn;
            showLengthTip(position, in ? tr("Fade In") : tr("Fade Out"),
                          in ? changed->fadeInFrames : changed->fadeOutFrames);
        }
    }

    // Live length while dragging: frames and seconds.
    void showLengthTip(const QPoint& position, const QString& name, int frames) {
        const FrameRate& rate = model_.frameRate();
        const double seconds = static_cast<double>(frames) * rate.den / std::max<std::int64_t>(1, rate.num);
        QToolTip::showText(mapToGlobal(position + QPoint(12, -28)),
                           tr("%1: %2 frames (%3 s)").arg(name).arg(frames).arg(seconds, 0, 'f', 2),
                           this);
    }

    // Transition border dragged: the window stays centred on the cut, so
    // the length is twice the distance from the cut.
    void dragTransitionLength(const QPoint& position, bool finished) {
        const TimelineClip* clip = model_.clipById(draggedClipId_);
        if (!clip || !transitionLength_) {
            return;
        }
        const double distance = std::abs(position.x() - frameToX(clip->startFrame));
        const int wanted = std::max(1, static_cast<int>(std::lround(2.0 * distance / scale_.pixelsPerFrame)));
        const int frames = transitionLength_(draggedClipId_, wanted, finished);
        if (!finished && frames > 0) {
            showLengthTip(position, TimelineEffect::transitionName(clip->transition.kind), frames);
        }
    }

    struct TransitionHit {
        int clipId = -1; // incoming clip
        bool onBorder = false;
    };

    TransitionHit transitionAt(const QPoint& position) const {
        TransitionHit hit;
        const int row = rowAt(position.y());
        if (row < 0 || !laneOfRow(row).video) {
            return hit;
        }
        const auto check = [&](const TimelineClip& clip) {
            const TransitionWindow window = model_.transitionWindow(clip);
            if (window.frames <= 0) {
                return false;
            }
            const QRect area = transitionRect(window, row);
            const int left = area.left();
            const int right = area.left() + area.width();
            if (position.y() < area.top() || position.y() > area.bottom() + 1 || position.x() < left - TransitionBorderHitWidth || position.x() > right + TransitionBorderHitWidth) {
                return false;
            }
            const bool border = std::abs(position.x() - left) <= TransitionBorderHitWidth ||
                                std::abs(position.x() - right) <= TransitionBorderHitWidth;
            hit = {clip.id, border};
            return true;
        };
        // The window lies half on the clip before its own.
        visitClipsAt(position, TransitionBorderHitWidth, [&](const TimelineClip& clip) {
            const TimelineClip* next = model_.nextAdjacentClip(clip);
            return check(clip) || (next && check(*next));
        });
        return hit;
    }

    struct FadeHit {
        int clipId = -1;
        bool fadeIn = true;
    };

    QRect clipRectOf(const TimelineClip& clip, int row) const {
        const int left = frameToX(clip.startFrame);
        const int right = frameToX(clip.endFrame());
        const auto [top, height] = clipBand(row);
        return QRect(left, top, std::max(3, right - left), height);
    }
    // Top and height of the clips in a row: a little air, less in low rows.
    std::pair<int, int> clipBand(int row) const {
        const int air = rowHeight(row) >= 40 ? 5 : 2;
        return {rowTop(row) + air, rowHeight(row) - RowGap - 2 * air};
    }
    QRect transitionRect(const TransitionWindow& window, int row) const {
        const int left = frameToX(window.start);
        const auto [top, height] = clipBand(row);
        return QRect(left, top, std::max(4, frameToX(window.start + window.frames) - left), height);
    }

    // Centres of the fade in / fade out handles: on the top edge, at the end
    // of each fade (kept a little inside the clip). False if the clip is too
    // narrow for handles.
    bool fadeHandles(const TimelineClip& clip, const QRect& clipRect, QPoint* in,
                     QPoint* out) const {
        if (clipRect.width() < 3 * FadeHandleInset) {
            return false;
        }
        const int left = clipRect.left() + FadeHandleInset;
        const int right = clipRect.left() + clipRect.width() - FadeHandleInset;
        const int y = clipRect.top() + std::min(FadeHandleInset - 1, clipRect.height() / 2);
        *in = QPoint(std::clamp(frameToX(clip.startFrame + std::min(clip.fadeInFrames, clip.durationFrames)), left, right), y);
        *out = QPoint(std::clamp(frameToX(clip.endFrame() - std::min(clip.fadeOutFrames, clip.durationFrames)), left, right), y);
        return true;
    }

    FadeHit fadeHandleAt(const QPoint& position) const {
        const int row = rowAt(position.y());
        FadeHit best;
        if (row < 0) {
            return best;
        }
        int nearest = FadeHandleHitRadius * FadeHandleHitRadius;
        visitClipsAt(position, FadeHandleHitRadius, [&](const TimelineClip& clip) {
            QPoint in;
            QPoint out;
            if (!fadeHandles(clip, clipRectOf(clip, row), &in, &out)) {
                return false;
            }
            for (const bool fadeIn : {true, false}) {
                if (!fadeHandleAllowed(clip, fadeIn)) {
                    continue;
                }
                const QPoint delta = position - (fadeIn ? in : out);
                const int distance = delta.x() * delta.x() + delta.y() * delta.y();
                if (distance <= nearest) {
                    nearest = distance;
                    best = {clip.id, fadeIn};
                }
            }
            return false;
        });
        return best;
    }

    // Timeline markers: a flag in the ruler, its duration as a band.
    void paintTimelineMarkers(QPainter& painter) const {
        const int bottom = RulerHeight;
        for (const ClipMarker& marker : model_.markers()) {
            const int x0 = frameToX(static_cast<int>(marker.sourceFrame));
            const int x1 = frameToX(static_cast<int>(marker.sourceFrame + marker.frames));
            const QColor colour = markerColour(marker);
            if (marker.frames > 1) {
                QColor band = colour;
                band.setAlpha(110);
                painter.fillRect(QRect(x0, bottom - 8, x1 - x0, 7), band);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(colour);
            painter.drawPolygon(QPolygon{QPoint(x0 - 5, bottom - 14), QPoint(x0 + 5, bottom - 14),
                                         QPoint(x0 + 5, bottom - 7), QPoint(x0, bottom - 1),
                                         QPoint(x0 - 5, bottom - 7)});
            painter.setBrush(Qt::NoBrush);
        }
    }

    // Clip markers: a band along the clip's top edge per range with a tick
    // at its start.
    void paintMarkers(QPainter& painter, const TimelineClip& clip, const QRect& clipRect) const {
        if (clip.markers.empty()) {
            return;
        }
        const std::int64_t first = clip.sourceStartFrame;
        const std::int64_t last = first + clip.durationFrames;
        painter.save();
        painter.setClipRect(clipRect.adjusted(1, 1, 0, 0));
        for (const ClipMarker& marker : clip.markers) {
            const std::int64_t begin = std::max(marker.sourceFrame, first);
            const std::int64_t end = std::min(marker.sourceFrame + marker.frames, last);
            if (begin >= end) {
                continue;
            }
            const int x0 = frameToX(clip.startFrame + static_cast<int>(begin - first));
            const int x1 = frameToX(clip.startFrame + static_cast<int>(end - first));
            const QColor colour = markerColour(marker);
            QColor band = colour;
            band.setAlpha(120);
            painter.fillRect(QRect(x0, clipRect.top() + 1, std::max(2, x1 - x0), 4), band);
            painter.fillRect(QRect(x0, clipRect.top() + 1, 2, clipRect.height() / 2), colour);
        }
        painter.restore();
    }

    // The labels of the markers under a widget point (tooltip), empty if none.
    QString markerLabelAt(const QPoint& position) const {
        QStringList labels;
        if (inRuler(position)) {
            // The flag is wider than its frame.
            for (const ClipMarker& marker : model_.markers()) {
                const int x0 = frameToX(static_cast<int>(marker.sourceFrame));
                const int x1 = frameToX(static_cast<int>(marker.sourceFrame + marker.frames));
                if (position.x() >= x0 - 5 && position.x() <= std::max(x0 + 5, x1)) {
                    labels.append(QString::fromStdString(marker.label));
                }
            }
        }
        if (const TimelineClip* clip = clipAt(position)) {
            const std::int64_t sourceFrame = clip->sourceStartFrame + (frameAtX(position.x()) - clip->startFrame);
            for (const ClipMarker& marker : clip->markers) {
                if (sourceFrame >= marker.sourceFrame &&
                    sourceFrame < marker.sourceFrame + std::max<std::int64_t>(1, marker.frames)) {
                    labels.append(QString::fromStdString(marker.label));
                }
            }
        }
        return labels.join(QLatin1Char('\n'));
    }

    void paintFadeHandles(QPainter& painter, const TimelineClip& clip,
                          const QRect& clipRect) const {
        QPoint in;
        QPoint out;
        if (!fadeHandles(clip, clipRect, &in, &out)) {
            return;
        }
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        for (const bool fadeIn : {true, false}) {
            if (!fadeHandleAllowed(clip, fadeIn)) {
                continue;
            }
            const bool active = ((dragMode_ == DragMode::FadeIn && fadeIn) ||
                                 (dragMode_ == DragMode::FadeOut && !fadeIn)) &&
                                draggedClipId_ == clip.id;
            const int radius = active ? FadeHandleRadius + 1 : FadeHandleRadius;
            painter.setPen(QPen(QColor(20, 22, 26), 1.5));
            painter.setBrush(Qt::white);
            painter.drawEllipse(fadeIn ? in : out, radius, radius);
        }
        painter.restore();
    }

    static bool isComposition(const QMimeData* mimeData) {
        return mimeData->hasFormat(QLatin1String(TimelineCompositionMimeType)) ||
               mimeData->hasFormat(QLatin1String(TimelineTemplateMimeType));
    }

    static bool hasLocalFile(const QMimeData* mimeData) {
        if (!mimeData->hasUrls()) {
            return false;
        }
        for (const QUrl& url : mimeData->urls()) {
            if (url.isLocalFile()) {
                return true;
            }
        }
        return false;
    }

    // Fade ramps at the clip ends: dark triangle plus the length in frames.
    void paintFades(QPainter& painter, const TimelineClip& clip, const QRect& clipRect) const {
        const auto ramp = [&](int frames, bool atStart) {
            frames = std::min(frames, clip.durationFrames);
            if (frames <= 0) {
                return;
            }
            const int w = std::max(4, atStart ? frameToX(clip.startFrame + frames) - clipRect.left()
                                              : clipRect.right() + 1 - frameToX(clip.endFrame() - frames));
            const QRect area(atStart ? clipRect.left() : clipRect.right() + 1 - w,
                             clipRect.top(), w, clipRect.height());
            QPolygon shape;
            if (atStart) {
                shape << area.topLeft() << area.bottomLeft() << area.topRight();
            } else {
                shape << area.topRight() << area.bottomRight() << area.topLeft();
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0, 0, 0, 120));
            painter.drawPolygon(shape);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(240, 200, 90), 1));
            painter.drawLine(atStart ? area.bottomLeft() : area.topLeft(),
                             atStart ? area.topRight() : area.bottomRight());
            if (!selectedEffectIsTransition_ && selectedEffectClipId_ == clip.id &&
                (selectedEffectEdge_ == ClipEdge::Start) == atStart) {
                painter.setPen(QPen(QColor(255, 244, 200), 2));
                painter.drawRect(area.adjusted(0, 0, -1, -1));
            }
            transitionLabel(painter, area, tr("%1f").arg(frames));
        };
        ramp(clip.fadeInFrames, true);
        ramp(clip.fadeOutFrames, false);
    }

    // The end whose ramp (the dark triangle above it) is at that point.
    std::optional<ClipEdge> fadeAt(int clipId, const QPoint& point) const {
        const TimelineClip* clip = model_.clipById(clipId);
        const int row = rowAt(point.y());
        if (!clip || row < 0) {
            return std::nullopt;
        }
        const QRect area = clipRectOf(*clip, row);
        const double down = static_cast<double>(point.y() - area.top()) / std::max(1, area.height());
        const auto inside = [&](int frames, double fromEnd) { return frames > 0 && down >= 0.0 && fromEnd / frames + down < 1.0; };
        const double frame = scale_.frameAt(point.x() - TimelineOriginX);
        if (inside(clip->fadeInFrames, frame - clip->startFrame)) {
            return ClipEdge::Start;
        }
        return inside(clip->fadeOutFrames, clip->endFrame() - frame) ? std::optional(ClipEdge::End) : std::nullopt;
    }

    void transitionLabel(QPainter& painter, const QRect& area, const QString& text) const {
        const QFontMetrics metrics = painter.fontMetrics();
        const QRect box(area.center().x() - (metrics.horizontalAdvance(text) + 8) / 2,
                        area.bottom() - metrics.height() - 1,
                        metrics.horizontalAdvance(text) + 8, metrics.height());
        painter.fillRect(box, QColor(30, 30, 30, 200));
        painter.setPen(QColor(250, 215, 110));
        painter.drawText(box, Qt::AlignCenter, text);
    }

    static QString timeLabel(std::int64_t seconds) {
        const QString hours = seconds < 3600 ? QString() : QStringLiteral("%1:").arg(seconds / 3600);
        return hours + QStringLiteral("%1:%2")
            .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
            .arg(seconds % 60, 2, 10, QLatin1Char('0'));
    }

    int frameAtX(int x) const {
        return std::max(0, static_cast<int>(std::lround(scale_.frameAt(x - TimelineOriginX))));
    }
    static int pixels(double value) { return static_cast<int>(std::lround(std::clamp(value, -1048576.0, 1048576.0))); }

    // The channels of the widest sound on a track; none while no sound on it is
    // analysed.
    ChannelLayoutDescriptor widestOn(const TimelineLanes::Lane& lane, int trackId) const {
        const auto strip = strips_.find(trackId);
        const MultichannelKind kind = strip == strips_.end() ? MultichannelKind::Automatic : strip->second.multichannel;
        const std::string* last = nullptr;
        ChannelLayoutDescriptor widest;
        for (int slot = lane.begin(); slot < lane.end(); ++slot) {
            const TimelineClip& clip = clipOfSlot(slot);
            if (last && *last == clip.sourcePath) {
                continue; // a cut recording: the same file again
            }
            last = &clip.sourcePath;
            const auto peaks = peaks_.constFind(AudioSourceRef(QString::fromStdString(clip.sourcePath), clip.audioStream));
            if (peaks != peaks_.cend() && *peaks && (*peaks)->ok() && (*peaks)->width > widest.count) {
                widest = ChannelLayoutDescriptor::of((*peaks)->source, kind);
            }
        }
        return widest;
    }

    // The rows for the tracks as they are now. Only open tracks are looked at
    // closer: the widest sound on one says how many channels it has.
    void rebuildRows() {
        rowsBelow_.assign(model_.tracks().size(), {});
        const TimelineLanes& lanes = model_.lanes();
        for (const int trackId : expanded_) {
            const TimelineLanes::Lane* lane = lanes.laneOf(trackId);
            if (!lane || lane->video) {
                continue;
            }
            if (const ChannelLayoutDescriptor widest = widestOn(*lane, trackId); widest.count > 0) {
                channels_[trackId] = widest;
            } else {
                channels_.erase(trackId);
            }
            rowsBelow_[static_cast<std::size_t>(lane - lanes.lanes().data())] = {static_cast<std::uint8_t>(channelsOf(trackId).count),
                                                                                static_cast<std::uint8_t>(outputCount(trackId))};
        }
        rowMap_.rebuild(model_.tracks(), trackFilter_, rowsBelow_, trackHeight_);
    }

    // Rows for the speakers a track plays on: with a panner in stereo they
    // would only repeat its channels.
    int outputCount(int trackId) const {
        const auto strip = strips_.find(trackId);
        return strip != strips_.end() && strip->second.routed ? speakerLayoutInfo(bus_).channels : 0;
    }

    // Row of `trackId`, -1 if hidden or unknown.
    int trackIndex(int trackId) const {
        const TimelineLanes& lanes = model_.lanes();
        const TimelineLanes::Lane* lane = lanes.laneOf(trackId);
        const int index = lane ? static_cast<int>(lane - lanes.lanes().data()) : -1;
        return index >= 0 && index < rowMap_.trackCount() ? rowMap_.rowOfTrack(index) : -1;
    }

    int trackIdAtY(int y) const {
        const int row = rowAt(y);
        return row < 0 ? -1 : trackOfRow(row).id;
    }

    void updateCutPreview(const QPoint& position) {
        const int trackId = trackIdAtY(position.y());
        if (inHeader(position) || trackId < 0) {
            clearCutPreview();
            return;
        }
        const int frame = frameAtX(position.x());
        if (cutPreviewFrame_ != frame) {
            cutPreviewFrame_ = frame;
            update();
        }
        setToolTip(tr("Cut at %1").arg(model_.timecode().at(frame)));
    }

    void clearCutPreview() {
        if (cutPreviewFrame_ >= 0) {
            cutPreviewFrame_ = -1;
            update();
        }
        setToolTip(QString());
    }

    void updateCursor(const QPoint& position) {
        if (cutToolActive_) {
            return;
        }
        if (captionArea().contains(position)) {
            const CaptionLane::Hit hit = captionAt(position);
            setCursor(hit.part == CaptionLane::Part::Body ? Qt::OpenHandCursor : hit.index >= 0 ? Qt::SizeHorCursor : Qt::ArrowCursor);
            setToolTip(hit.index >= 0 ? model_.captions()->captions[static_cast<std::size_t>(hit.index)].text : QString());
            return;
        }
        const int trackId = trackIdAtY(position.y());
        if (inHeader(position) || trackId < 0) {
            setCursor(Qt::ArrowCursor);
            setToolTip(!inHeader(position) ? markerLabelAt(position)
                       : trackId < 0       ? tr("Add a video or audio track")
                       : rowMap_.outputOf(rowAt(position.y())) >= 0
                           ? tr("What the track plays on speaker %1, before the master: level, peak hold and clip light "
                                "(click: reset)")
                                 .arg(outputState(trackId, rowMap_.outputOf(rowAt(position.y()))).label)
                       : rowMap_.channelOf(rowAt(position.y())) >= 0
                           ? tr("Channel %1: mute, solo and level")
                                 .arg(QString::fromLatin1(channelsOf(trackId).label(rowMap_.channelOf(rowAt(position.y())))))
                                           : headerTip(position, model_.isVideoTrack(trackId)));
            return;
        }
        if (trimActive_) {
            setCursor(clipAt(position) ? Qt::SplitHCursor : Qt::ArrowCursor);
            setToolTip(QString());
            return;
        }
        if (const KeyHit key = keyAt(position); key.row) {
            setCursor(Qt::SizeHorCursor);
            setToolTip(tr("%1: drag to move it, click to go there")
                           .arg(key.row->kind == AudioTrackMix::Keys::Room   ? tr("Key in the room")
                                : key.row->kind == AudioTrackMix::Keys::Gain ? tr("Volume key")
                                                                             : tr("LFE key")));
            return;
        }
        if (const FadeHit fade = fadeHandleAt(position); fade.clipId >= 0) {
            setCursor(Qt::SizeHorCursor);
            setToolTip(fade.fadeIn ? tr("Drag to set the fade in") : tr("Drag to set the fade out"));
            return;
        }
        if (const TransitionHit hit = transitionAt(position); hit.clipId >= 0) {
            setCursor(hit.onBorder ? Qt::SizeHorCursor : Qt::PointingHandCursor);
            setToolTip(hit.onBorder ? tr("Drag to lengthen or shorten the transition")
                                    : tr("Click to edit the transition in the Inspector"));
            return;
        }
        setToolTip(markerLabelAt(position));
        const TimelineClip* clip = clipAt(position);
        const bool onHandle = clip && (std::abs(position.x() - frameToX(clip->startFrame)) <= ClipHandleHitWidth ||
                                       std::abs(position.x() - frameToX(clip->endFrame())) <= ClipHandleHitWidth);
        setCursor(onHandle ? Qt::SizeHorCursor : Qt::OpenHandCursor);
    }

    TrackHeaders::Part headerPartAt(const QPoint& position) const {
        const int row = rowAt(position.y());
        return TrackHeaders::partAt(position - QPoint(0, rowTop(row)), rowHeight(row) - RowGap, laneOfRow(row).video);
    }

    QString headerTip(const QPoint& position, bool video) const {
        switch (headerPartAt(position)) {
        case TrackHeaders::Part::Patch:
            return video ? tr("Patch: the picture of the source monitor goes to the track with this badge.\n"
                              "Drag the badge, or click beside a track.")
                         : tr("Patch: the sound of the source monitor goes to the track with this badge.\n"
                              "It follows the picture (V3 with A3) until it is put on another track.");
        case TrackHeaders::Part::Mute: return video ? tr("Hide the track, also in exports") : tr("Mute");
        case TrackHeaders::Part::Solo: return video ? tr("Show only the solo tracks") : tr("Solo");
        case TrackHeaders::Part::Lock: return tr("Lock or unlock the track: nothing on it is changed or moved");
        case TrackHeaders::Part::Expand: return tr("Show the channels of the track one by one");
        case TrackHeaders::Part::Arm:
            return tr("Arm the track for a recording (Shift+R starts and stops it).\n"
                      "Right click: input, monitoring and pre-roll");
        case TrackHeaders::Part::Name: break;
        }
        return tr("Click: target of the source monitor's edits. Double click: rename. Right click: add, move or remove tracks");
    }

public:
    struct CaptionCallbacks {
        std::function<void(int index)> pressed; // -1: beside all of them
        std::function<void(const CaptionLane::Hit&, int distance)> dragged;
        std::function<void()> opened; // double click
    };
    void setCaptionCallbacks(CaptionCallbacks callbacks) {
        captionPressed_ = std::move(callbacks.pressed);
        captionDragged_ = std::move(callbacks.dragged);
        captionOpened_ = std::move(callbacks.opened);
    }
    void setSelectedCaption(int index) {
        selectedCaption_ = index;
        update(captionArea());
    }

private:
    std::function<void(int)> captionPressed_;
    std::function<void(const CaptionLane::Hit&, int)> captionDragged_;
    std::function<void()> captionOpened_;
    CaptionLane::Hit draggedCaption_;
    int selectedCaption_ = -1;
    const TimelineModel& model_;
    std::function<void(int, int, bool)> seek_;
    std::function<void(DragMode, int)> dragBegin_;
    std::function<void()> dragEnd_;
    std::function<void()> dragCancel_;
    std::function<void(int, AudioTrackMix::Keys, int, int)> keyDrag_;
    std::vector<KeyRow> keyRows_;
    bool keysVisible_ = true;
    struct {
        int trackId = -1;
        AudioTrackMix::Keys kind = AudioTrackMix::Keys::Room;
        int frame = 0;
    } pressedKey_;
    bool scrubSnaps_ = false;
    bool bypassSnapping_ = false;
    int snapGuide_ = -1;
    std::function<void(int)> select_;
    std::function<void(int, int)> cut_;
    std::function<void(int, int)> trimLeft_;
    std::function<void(int, int)> trimRight_;
    std::function<void(int, int, int, bool)> move_;
    std::function<void(const QString&, int, int)> drop_;
    std::function<void(int, int, const QString&)> compositionDrop_;
    std::function<void(int, TrackHeaders::Part)> headerPressed_;
    std::function<void(int, const QPoint&)> headerMenu_;
    std::function<void(std::vector<int>, bool finished)> setSelection_;
    std::function<void(int)> toggle_;
    std::function<void(QMenu&, bool onClip, int frame)> clipMenu_;
    bool pressToggles_ = false; // Ctrl was held, nothing was dragged yet
    QPointF bandAnchor_;        // frame, y of the rows
    std::vector<int> bandBase_; // selected before, kept
    QRect band_;
    std::function<bool(int, bool)> trimBegin_;
    std::function<void(int)> trimMove_;
    std::function<void()> trimEnd_;
    bool trimActive_ = false;
    std::pair<int, int> patch_{-1, -1}; // track ids: video, audio
    struct PatchDrag {
        int trackId = -1; // where it would go
        bool video = true;
    };
    std::optional<PatchDrag> patchDrag_;
    struct StripState {
        bool muted = false;
        bool solo = false;
        bool routed = false; // onto the speakers of the bus, not left and right
        std::uint16_t channelMutes = 0;
        std::uint16_t channelSolos = 0;
        MultichannelKind multichannel = MultichannelKind::Automatic;
    };
    std::map<int, StripState> strips_; // of the audio mix, by track
    bool anySolo_ = false;
    std::function<void(int, int, int, bool)> fade_;
    EffectEvaluator evaluateEffect_;
    std::function<void(const TimelineEffect&, int, ClipEdge)> applyEffect_;
    std::function<void(int, ClipEdge)> removeEdgeEffect_;
    std::optional<EffectPreview> effectPreview_;
    std::function<void(int, ClipEdge, bool)> edgeEffectClicked_;
    std::function<int(int, int, bool)> transitionLength_;
    int selectedEffectClipId_ = -1;
    ClipEdge selectedEffectEdge_ = ClipEdge::Start;
    bool selectedEffectIsTransition_ = false;
    int fadeStartIn_ = 0;
    int fadeStartOut_ = 0;
    DragMode dragMode_ = DragMode::None;
    QPoint pressPosition_;
    int draggedClipId_ = -1;
    int dragFrameOffset_ = 0;
    TimelineScale scale_;
    int scrollY_ = 0;
    int trackHeight_ = VisualRowMap::DefaultTrackHeight;
    VisualRowMap rowMap_;
    std::vector<VisualRowMap::Below> rowsBelow_; // by index of the track
    std::vector<int> expanded_;             // ids of the open tracks, sorted
    std::map<int, ChannelLayoutDescriptor> channels_; // of open tracks, once known
    std::map<int, std::array<float, MaxSourceChannels>> channelLevels_;
    std::function<void()> viewChanged_;
    std::function<void(int)> trackHeightChanged_;
    std::function<void(int, int, TrackHeaders::Part)> channelPressed_;
    std::function<void(int)> headerRename_;
    int dropTrackId_ = -1;
    int dropFrame_ = 0;
    int cutPreviewFrame_ = -1;
    bool cutToolActive_ = false;
    QPointer<AudioPeakCache> peakCache_;
    std::function<void()> channelsHandler_;
    int peakHandler_ = 0;
    QHash<AudioSourceRef, std::shared_ptr<const AudioPeaks>> peaks_;
    QSet<AudioSourceRef> requestedPeaks_;
    AudioDetailCache details_;
    QVector<QLine> waveLines_; // of one clip, its memory kept
    QVector<QLine> overLines_; // the same, over full scale
    SpeakerLayout bus_ = SpeakerLayout::Stereo;
    LiveLanes outputs_;
    std::function<void(int, const QPoint&)> armMenu_;
    int armedTrack_ = -1;
    bool recording_ = false;
    std::array<float, 2> input_{};
    std::optional<LiveTake> take_;
    std::optional<TimelineTrackType> trackFilter_;
};

TimelineWidget::TimelineWidget(QWidget* parent)
    : QWidget(parent),
      canvas_(new TimelineCanvas(model_, this)),
      playbackTimer_(new QTimer(this)),
      view_(new TimelineView(canvas_, this)),
      playButton_(new QPushButton(tr("Play"), this)),
      stopButton_(new QPushButton(tr("Stop"), this)),
      selectButton_(new QPushButton(tr("Select"), this)),
      cutButton_(new QPushButton(this)),
      trimButton_(new QPushButton(tr("Trim"), this)),
      magnetButton_(new QPushButton(this)),
      keysButton_(new QPushButton(QStringLiteral("◆"), this)),
      linkButton_(new QPushButton(this)),
      removeButton_(new QPushButton(tr("Remove (Backspace)"), this)),
      inButton_(new QPushButton(this)),
      outButton_(new QPushButton(this)),
      frameLabel_(new QLabel(tr("00:00:00:00"), this)),
      zoomLabel_(new QLabel(this)),
      zoomSlider_(new QSlider(Qt::Horizontal, this)),
      heightSlider_(new QSlider(Qt::Horizontal, this)) {
    setObjectName(QStringLiteral("timelineWidget"));
    playButton_->setObjectName(QStringLiteral("timelinePlay"));
    stopButton_->setObjectName(QStringLiteral("timelineStop"));
    selectButton_->setObjectName(QStringLiteral("timelineSelect"));
    cutButton_->setObjectName(QStringLiteral("timelineCut"));
    magnetButton_->setObjectName(QStringLiteral("timelineMagnet"));
    linkButton_->setObjectName(QStringLiteral("timelineLink"));
    removeButton_->setObjectName(QStringLiteral("timelineRemove"));
    inButton_->setObjectName(QStringLiteral("timelineSetIn"));
    outButton_->setObjectName(QStringLiteral("timelineSetOut"));
    frameLabel_->setObjectName(QStringLiteral("timelineFrameLabel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto* tools = new QWidget(this);
    auto* controls = new QHBoxLayout(tools);
    controls->setContentsMargins(0, 0, 0, 0);
    controls->addWidget(playButton_);
    controls->addWidget(stopButton_);
    selectButton_->setCheckable(true);
    selectButton_->setChecked(true);
    selectButton_->setToolTip(tr("Select and move clips"));
    controls->addWidget(selectButton_);
    cutButton_->setIcon(QIcon(QStringLiteral(":/timeline/tools/scissors.svg")));
    cutButton_->setIconSize(QSize(20, 20));
    cutButton_->setCheckable(true);
    cutButton_->setToolTip(tr("Cut tool: click a clip to split it"));
    controls->addWidget(cutButton_);
    trimButton_->setObjectName(QStringLiteral("timelineTrim"));
    trimButton_->setCheckable(true);
    trimButton_->setToolTip(tr("Trim tools (T): Ripple, Roll, Slip, Slide. Drag a cut or a clip."));
    controls->addWidget(trimButton_);
    linkButton_->setIcon(QIcon(QStringLiteral(":/timeline/tools/link.svg")));
    linkButton_->setIconSize(QSize(20, 20));
    linkButton_->setCheckable(true);
    linkButton_->setChecked(true);
    linkButton_->setToolTip(
        tr("Linked editing: move and cut matching audio/video segments together"));
    controls->addWidget(linkButton_);
    magnetButton_->setIcon(QIcon(QStringLiteral(":/timeline/tools/magnet.svg")));
    magnetButton_->setIconSize(QSize(20, 20));
    magnetButton_->setCheckable(true);
    magnetButton_->setChecked(true);
    magnetButton_->setToolTip(tr("Snapping (N): clips, trims, the playhead and audio keys snap to cuts, the playhead,\n"
                                 "In/Out and markers. Hold Alt or Ctrl while dragging to move freely."));
    controls->addWidget(magnetButton_);
    keysButton_->setObjectName(QStringLiteral("timelineAudioKeys"));
    keysButton_->setCheckable(true);
    keysButton_->setChecked(true);
    keysButton_->setToolTip(tr("Show the keys of the audio tracks: place in the room, volume, LFE"));
    controls->addWidget(keysButton_);
    controls->addWidget(removeButton_);
    controls->addSpacing(8);
    controls->addWidget(inButton_);
    controls->addWidget(outButton_);
    controls->addSpacing(8);
    controls->addWidget(frameLabel_);
    controls->addStretch();
    formatLabel_ = new QLabel(this);
    formatLabel_->setObjectName(QStringLiteral("timelineFormatLabel"));
    formatLabel_->setToolTip(tr("Timeline resolution, bit depth and color management "
                                "(Edit → Settings → Timeline)"));
    controls->addWidget(formatLabel_);
    controls->addSpacing(8);

    auto* zoomOutButton = new QPushButton(QStringLiteral("−"), this);
    zoomOutButton->setObjectName(QStringLiteral("timelineZoomOut"));
    auto* zoomInButton = new QPushButton(QStringLiteral("+"), this);
    zoomInButton->setObjectName(QStringLiteral("timelineZoomIn"));
    zoomSlider_->setObjectName(QStringLiteral("timelineZoomSlider"));
    zoomSlider_->setRange(0, ZoomSliderSteps);
    zoomSlider_->setFixedWidth(UiMetrics::scaled(font(), 9.0));
    zoomSlider_->setToolTip(tr("Timeline zoom (Ctrl + wheel at the pointer, + and − at the playhead)"));
    auto* fitButton = new QPushButton(tr("Fit"), this);
    fitButton->setObjectName(QStringLiteral("timelineZoomFit"));
    fitButton->setToolTip(tr("Show the whole timeline (Shift+Z)"));
    heightSlider_->setObjectName(QStringLiteral("timelineTrackHeight"));
    heightSlider_->setRange(VisualRowMap::MinimumTrackHeight, VisualRowMap::MaximumTrackHeight);
    heightSlider_->setValue(VisualRowMap::DefaultTrackHeight);
    heightSlider_->setFixedWidth(UiMetrics::scaled(font(), 6.0));
    heightSlider_->setToolTip(tr("Height of the tracks (Ctrl + Shift + wheel)"));
    auto* heightLabel = new QLabel(QStringLiteral("↕"), this);
    heightLabel->setToolTip(heightSlider_->toolTip());
    controls->addWidget(heightLabel);
    controls->addWidget(heightSlider_);
    controls->addSpacing(8);
    controls->addWidget(zoomOutButton);
    controls->addWidget(zoomSlider_);
    controls->addWidget(zoomInButton);
    controls->addWidget(zoomLabel_);
    controls->addWidget(fitButton);
    UiMetrics::applyMinWidth(*zoomLabel_, tr("%1 px/f").arg(QStringLiteral("0.0000")));
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, tools, this));

    view_->setObjectName(QStringLiteral("timelineScrollArea"));
    layout->addWidget(view_, 1);
    view_->setMinimumHeight(UiMetrics::scaled(font(), UiMetrics::PanelHeight - 0.5)); // the tabs above need room too
    view_->setScrolledHandler([this](const QPoint& position) { canvas_->scrollTo(position); });
    canvas_->setViewCallback([this] { showView(); });
    canvas_->setTrackHeightCallback([this](int height) {
        const QSignalBlocker blocker(heightSlider_);
        heightSlider_->setValue(height);
    });
    connect(heightSlider_, &QSlider::valueChanged, this,
            [this](int height) { canvas_->setTrackHeight(height, canvas_->height() / 2); });
    connect(fitButton, &QPushButton::clicked, this, [this] { zoomToFit(); });

    canvas_->setCallbacks(
        [this](int frame, int trackId, bool dragged) {
            stopPlayback();
            if (dragged) {
                frame += snapOffset({frame});
            }
            const bool moved = frame != model_.playheadFrame();
            setPlayheadFrame(frame, trackId);
            if (moved) {
                scrubAudio();
            }
        },
        [this](int id) {
            stopPlayback();
            if (model_.isSelected(id)) { // one of several is dragged with them
                model_.setSelection(model_.selection(), id);
            } else {
                model_.selectClip(id);
            }
            selectionEdited();
            if (clipActivatedHandler_) {
                clipActivatedHandler_(id);
            }
            if (const TimelineClip* clip = model_.clipById(id); clip && trackActivatedHandler_) {
                trackActivatedHandler_(clip->trackId);
            }
        },
        [this](int frame, int trackId) { cutAtFrame(frame, trackId); },
        [this](int id, int frame) { trimClipLeft(id, frame); },
        [this](int id, int frame) { trimClipRight(id, frame); },
        [this](int id, int trackId, int frame, bool finished) {
            moveClip(id, trackId, frame, finished);
        },
        [this](const QString& path, int trackId, int frame) {
            addMediaClip(path, trackId, frame);
        });
    canvas_->setTrimCallbacks([this](int clipId, bool atStart) { return beginTrim(clipId, atStart); },
                              [this](int distance) { moveTrim(distance); }, [this] { endTrim(); });
    canvas_->setDragCallbacks(
        [this](DragMode mode, int clipId) {
            TimelineSnapEngine::Moving moving;
            moving.playhead = mode == DragMode::Scrub;
            if (mode == DragMode::Move) {
                grabbed_ = grabClips(clipId);
                moving.starts = moving.ends = grabbed_.ids;
            } else if (mode == DragMode::TrimLeft || mode == DragMode::TrimRight) {
                (mode == DragMode::TrimLeft ? moving.starts : moving.ends) = linkedClips({clipId});
            }
            // Keys are aligned with the picture's cuts, shown here or not.
            beginDrag(moving, mode == DragMode::AudioKey ? std::nullopt : trackFilter_,
                      mode == DragMode::Move && grabbed_.several                 ? tr("Move Clips")
                      : mode == DragMode::Move                                   ? tr("Move Clip")
                      : mode == DragMode::TrimLeft || mode == DragMode::TrimRight ? tr("Trim Clip")
                      : mode == DragMode::TransitionLength                       ? tr("Transition")
                      : mode == DragMode::AudioKey                               ? tr("Move Audio Key")
                      : mode == DragMode::Caption                                ? tr("Move Caption")
                                                                                 : tr("Fade"));
            draggedCaptions_ = model_.captions();
        },
        [this] { endDrag(); }, [this] { cancelDrag(); });
    canvas_->setCaptionCallbacks({[this](int index) { selectCaption(index); },
                                  [this](const CaptionLane::Hit& hit, int distance) { dragCaption(hit, distance); },
                                  [this] {
                                      if (captionHandlers_.opened) {
                                          captionHandlers_.opened();
                                      }
                                  }});
    canvas_->setKeyCallback([this](int trackId, AudioTrackMix::Keys keys, int from, int to) {
        dragAudioKey(trackId, keys, from, to);
    });
    connect(keysButton_, &QPushButton::toggled, this, [this](bool shown) { canvas_->setKeysVisible(shown); });
    connect(trimButton_, &QPushButton::clicked, this, [this] { cycleTrimTool(); });
    canvas_->setHeaderCallback([this](int trackId, TrackHeaders::Part part) {
        const auto toggle = [this, trackId](TrackSwitch which) {
            setTrackSwitch(trackId, which, !isTrackSwitched(trackId, which));
        };
        switch (part) {
        case TrackHeaders::Part::Lock: toggle(TrackSwitch::Locked); break;
        case TrackHeaders::Part::Mute: toggle(TrackSwitch::Muted); break;
        case TrackHeaders::Part::Solo: toggle(TrackSwitch::Solo); break;
        case TrackHeaders::Part::Expand: setTrackExpanded(trackId, !canvas_->isExpanded(trackId)); break;
        case TrackHeaders::Part::Arm:
            if (armHandler_) {
                armHandler_(trackId);
            }
            break;
        case TrackHeaders::Part::Name:
        case TrackHeaders::Part::Patch:
            setTargetTrack(trackId);
            if (trackActivatedHandler_) {
                trackActivatedHandler_(trackId);
            }
            break;
        }
    });
    canvas_->setChannelCallback([this](int trackId, int channel, TrackHeaders::Part part) {
        toggleChannel(trackId, channel, part == TrackHeaders::Part::Solo);
    });
    canvas_->setRenameCallback([this](int trackId) { askTrackName(trackId); });
    canvas_->setHeaderMenu([this](int trackId, const QPoint& at) { openTrackMenu(trackId, at); });
    canvas_->setSelectionCallbacks(
        [this](std::vector<int> ids, bool finished) {
            model_.setSelection(std::move(ids));
            if (finished) {
                selectionEdited();
            }
        },
        [this](int id) {
            stopPlayback();
            model_.toggleSelected(id);
            selectionEdited();
        },
        [this](QMenu& menu, bool onClip, int frame) { fillClipMenu(menu, onClip, frame); });
    canvas_->setCompositionDrop([this](int trackId, int frame, const QString& preset) { dropTemplate(trackId, frame, preset); });
    canvas_->setEffectCallbacks(
        [this](const TimelineEffect& effect, int clipId, ClipEdge edge) {
            return evaluateTimelineEffect(effect, clipId, edge);
        },
        [this](const TimelineEffect& effect, int clipId, ClipEdge edge) {
            applyTimelineEffect(effect, clipId, edge);
        },
        [this](int clipId, ClipEdge edge) { removeEdgeEffect(clipId, edge); });
    canvas_->setEdgeEffectCallbacks(
        [this](int clipId, ClipEdge edge, bool transition) {
            if (transition && !model_.selection().empty()) { // it lies between two clips and is none of them
                model_.clearSelection();
                selectionEdited();
            }
            selectEdgeEffect({clipId, edge, transition});
        },
        [this](int clipId, int frames, bool finished) {
            const TimelineClip* clip = model_.clipById(clipId);
            return clip ? setEdgeEffect({clipId, ClipEdge::Start, true}, clip->transition, frames,
                                        finished)
                        : 0;
        });
    canvas_->setFadeCallback([this](int clipId, int fadeIn, int fadeOut, bool finished) {
        dragClipFades(clipId, fadeIn, fadeOut, finished);
    });
    canvas_->setCutToolActive(cutTool_.isActive(), cutTool_.cursor());
    toolButtonGroup_ = new QButtonGroup(this);
    toolButtonGroup_->setExclusive(false);
    toolButtonGroup_->addButton(selectButton_);
    toolButtonGroup_->addButton(cutButton_);

    // The timer only samples the playback clock; it no longer defines the
    // frame rate. 10 ms keeps the phase error well under one frame (41.7 ms).
    heldTimer_ = new QTimer(this);
    heldTimer_->setSingleShot(true);
    heldTimer_->setInterval(static_cast<int>(TimelineHistory::MergeWindowMs));
    connect(heldTimer_, &QTimer::timeout, this, [this] {
        if (QApplication::mouseButtons() != Qt::NoButton) {
            heldTimer_->start(); // the slider is still held
        } else {
            finishEdit();
        }
    });
    playbackTimer_->setTimerType(Qt::PreciseTimer);
    playbackTimer_->setInterval(PlaybackSampleIntervalMs);
    connect(playbackTimer_, &QTimer::timeout, this, [this] { advancePlayback(); });
    connect(playButton_, &QPushButton::clicked, this, [this] { togglePlayback(); });
    connect(stopButton_, &QPushButton::clicked, this, [this] { stopAndReset(); });
    connect(cutButton_, &QPushButton::toggled, this,
            [this](bool active) {
                if (active) {
                    setTrimTool(std::nullopt);
                }
                setCutToolActive(active);
                selectButton_->setChecked(!active);
            });
    connect(selectButton_, &QPushButton::toggled, this, [this](bool active) {
        if (active) {
            cutButton_->setChecked(false);
            setTrimTool(std::nullopt);
        } else if (!cutButton_->isChecked() && !trimTool_) {
            selectButton_->setChecked(true);
        }
    });
    connect(magnetButton_, &QPushButton::toggled, this,
            [this](bool enabled) { snapEngine_.setEnabled(enabled); });
    connect(removeButton_, &QPushButton::clicked, this, [this] { removeSelection(); });
    connect(inButton_, &QPushButton::clicked, this, [this] { setInPoint(); });
    connect(outButton_, &QPushButton::clicked, this, [this] { setOutPoint(); });
    connect(zoomOutButton, &QPushButton::clicked, this, [this] {
        setZoom(canvas_->scale().pixelsPerFrame / TimelineScale::Step);
    });
    connect(zoomInButton, &QPushButton::clicked, this, [this] {
        setZoom(canvas_->scale().pixelsPerFrame * TimelineScale::Step);
    });
    connect(zoomSlider_, &QSlider::valueChanged, this, [this](int value) {
        setZoom(TimelineScale::zoomAt(static_cast<double>(value) / ZoomSliderSteps, canvas_->minimumZoom()));
    });
    showView();

    updateInOutDisplay();
    updateFrameDisplay();
    updateTransportControls();
    showTracks();
}

void TimelineWidget::registerImageMedia(const QString& path, const QImage& image, bool seeThrough, const PictureShape& shape) {
    MediaAsset asset{image, TimelineTrackType::Video};
    asset.seeThrough = seeThrough;
    asset.shape = shape.isKnown() ? shape : PictureShape{image.size()};
    mediaAssets_.insert(path, asset);
    model_.setSourcePicture(path.toStdString(), asset.shape, seeThrough);
}

void TimelineWidget::setPeakCache(AudioPeakCache* cache) {
    canvas_->setChannelsHandler([this] {
        if (clipSelectionHandler_ && model_.selectedClip()) {
            clipSelectionHandler_();
        }
    });
    canvas_->setPeakCache(cache);
}

void TimelineWidget::setAudioPeaksForTesting(const QString& path,
                                             std::shared_ptr<const AudioPeaks> peaks) {
    canvas_->setPeaks(path, std::move(peaks));
}

void TimelineWidget::registerAudioMedia(const QString& path, qint64 durationMs, int audioStreams) {
    canvas_->forgetPeaks(path);
    // Audio length is kept in millisecond ticks; mediaDurationFrames()
    // maps it onto the timeline grid for the current rate.
    mediaAssets_.insert(path, MediaAsset{
        QImage(), TimelineTrackType::Audio, FrameRate(1000, 1),
        std::max<qint64>(0, durationMs), std::max(1, audioStreams)});
}

int TimelineWidget::mediaDurationFrames(const MediaAsset& media) const {
    if (!media.sourceRate.isValid() || media.sourceFrameCount <= 0) {
        return media.type == TimelineTrackType::Audio ? 0 : model_.defaultClipDuration();
    }
    return model_.framesForDuration(media.sourceRate.timeOfFrame(media.sourceFrameCount));
}

void TimelineWidget::setFrameRate(const FrameRate& rate) {
    if (!rate.isValid() || rate == model_.frameRate()) {
        return;
    }
    stopPlayback();
    // Keyframes and media node offsets are frames of the timeline rate:
    // moved with the clips onto the new grid (EffectStack::rescaled).
    const FrameRate previous = model_.frameRate();
    std::vector<std::pair<int, std::shared_ptr<const EffectStack>>> rescaled;
    std::vector<std::pair<int, std::shared_ptr<const ColorGrade>>> rescaledGrades;
    for (const TimelineClip& clip : model_.clips()) {
        if (clip.grade && clip.grade->isAnimated()) {
            rescaledGrades.emplace_back(clip.id, std::make_shared<const ColorGrade>(clip.grade->rescaled(previous, rate)));
        }
        if (clip.effects) {
            rescaled.emplace_back(
                clip.id, std::make_shared<const EffectStack>(clip.effects->rescaled(previous, rate)));
        }
    }
    model_.setFrameRate(rate);
    for (auto& [id, effects] : rescaled) {
        model_.setClipEffects(id, std::move(effects));
    }
    for (auto& [id, grade] : rescaledGrades) {
        model_.setClipGrade(id, std::move(grade));
    }
    clock_->setFrameRate(rate);
    clearHistory(); // its frames are those of the old rate
    refreshTimeline();
    notifyFrameChanged();
}

void TimelineWidget::setTimecode(bool dropFrame, const QString& start) {
    model_.setTimecode(dropFrame, start);
    updateFrameDisplay();
    canvas_->update();
}

const FrameRate& TimelineWidget::frameRate() const noexcept {
    return model_.frameRate();
}

void TimelineWidget::setFrameRateConversion(FrameRateConversion conversion) {
    if (conversion == frameRateConversion_) {
        return;
    }
    frameRateConversion_ = conversion;
    notifyFrameChanged();
}

FrameRateConversion TimelineWidget::frameRateConversion() const noexcept {
    return frameRateConversion_;
}

TimelineWidget::SourceFrameRequest TimelineWidget::sourceFrameRequest(
    const TimelineClip& clip, int timelineFrame) const {
    SourceFrameRequest request;
    request.sourceRate = clip.sourceRate.isValid() ? clip.sourceRate : model_.frameRate();
    request.mapping = mapToSourceFrame(clip.sourceTimeAt(timelineFrame, model_.frameRate()),
                                       request.sourceRate, clip.retime.sampling.value_or(frameRateConversion_),
                                       clip.sourceFrameCount);
    return request;
}

bool TimelineWidget::fitClip(int clipId) {
    const TimelineClip clip = *model_.clipById(clipId);
    if (clip.sourceFrameCount <= 0) {
        return false;
    }
    const int available = model_.availableFrames(clip);
    const int start = std::clamp(clip.sourceStartFrame, 0, available - 1);
    if (start != clip.sourceStartFrame) {
        model_.setClipSourceStartFrame(clipId, start);
    }
    const bool shorter = clip.durationFrames > available - start;
    if (shorter) {
        model_.trimRight(clipId, clip.startFrame + available - start);
    }
    return shorter || start != clip.sourceStartFrame;
}

void TimelineWidget::registerVideoMedia(const QString& path, const FrameRate& sourceRate,
                                        std::int64_t sourceFrameCount, int audioStreams, bool seeThrough,
                                        const PictureShape& shape) {
    MediaAsset asset{QImage(), TimelineTrackType::Video,
                           sourceRate.isValid() ? sourceRate : FrameRate(0, 1),
                           sourceRate.isValid() ? std::max<std::int64_t>(0, sourceFrameCount) : 0,
                           audioStreams};
    asset.seeThrough = seeThrough;
    asset.shape = shape;
    model_.setSourcePicture(path.toStdString(), shape, seeThrough);
    canvas_->forgetPeaks(path);
    mediaAssets_.insert(path, asset);
    const bool lengthKnown = asset.sourceFrameCount > 0;

    bool clipsChanged = false;
    const TimelineClip* selectedClip = model_.selectedClip();
    const int selectedClipId = selectedClip ? selectedClip->id : -1;
    std::vector<TimelineClip> sourceClips;
    for (const TimelineClip& clip : model_.clips()) {
        if (QString::fromUtf8(clip.sourcePath.c_str()) == path) {
            sourceClips.push_back(clip);
        }
    }

    for (TimelineClip clip : sourceClips) {
        if (asset.sourceRate.isValid() &&
            (clip.sourceRate != asset.sourceRate ||
            clip.sourceFrameCount != asset.sourceFrameCount)) {
            model_.setClipSource(clip.id, asset.sourceRate, asset.sourceFrameCount);
            clip.sourceRate = asset.sourceRate;
            clip.sourceFrameCount = asset.sourceFrameCount;
            clipsChanged = true;
        }
        if (lengthKnown && fitClip(clip.id)) {
            clip = *model_.clipById(clip.id);
            clipsChanged = true;
        }

        if (!completesSound_ || audioStreams == 0 || !model_.isVideoTrack(clip.trackId) || !clip.retime.isNeutral()) {
            continue;
        }
        bool sounds = false;
        for (const TimelineClip& other : std::vector<TimelineClip>(model_.clips())) {
            if (model_.isVideoTrack(other.trackId) || other.sourcePath != clip.sourcePath ||
                other.startFrame != clip.startFrame || other.sourceStartFrame != clip.sourceStartFrame ||
                other.durationFrames != clip.durationFrames) {
                continue;
            }
            sounds = true;
            if (other.linkGroupId == 0 || model_.clipById(clip.id)->linkGroupId == 0) {
                clipsChanged = model_.linkClips(clip.id, other.id) || clipsChanged;
            }
        }
        if (!sounds) {
            const int position =
                TrackPairingResolver(model_.lanes())
                    .resolve(TimelineTrackType::Audio, model_.trackPosition(clip.trackId), 1, clip.startFrame, clip.endFrame())
                    .front();
            model_.ensureTracks(TimelineTrackType::Audio, position + 1);
            const int audioClipId = model_.addClip(clip.sourcePath, model_.trackAt(TimelineTrackType::Audio, position)->id,
                                                   clip.startFrame, clip.durationFrames);
            model_.setClipSourceStartFrame(audioClipId, clip.sourceStartFrame);
            model_.setClipSource(audioClipId, clip.sourceRate, clip.sourceFrameCount);
            model_.linkClips(clip.id, audioClipId);
            clipsChanged = true;
        }
    }

    if (clipsChanged) {
        if (selectedClipId >= 0) {
            model_.selectClip(selectedClipId);
        }
        clearHistory(); // no edit of the user, and the clips before it are no more
        refreshTimeline();
        notifyFrameChanged();
        notifyProjectChanged();
    }
}

void TimelineWidget::clearMediaRegistry() {
    mediaAssets_.clear();
    registerCompositionOfClips(); // no footage: nobody would bring it back
    notifyFrameChanged();
}

void TimelineWidget::removeMedia(const QString& path) {
    stopPlayback();
    mediaAssets_.remove(path);
    const std::string source = path.toUtf8().toStdString();
    model_.removeClipsFromSourcePath(source);
    if (history_.mentions(source)) {
        clearHistory(); // undo could only bring back clips without a file
    }
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged();
}

void TimelineWidget::replaceMedia(const QHash<QString, QString>& names) {
    stopPlayback();
    for (auto name = names.cbegin(); name != names.cend(); ++name) {
        mediaAssets_.remove(name.key());
    }
    if (!model_.replaceSources(names)) {
        return;
    }
    clearHistory(); // it knows the old name only
    refreshTimeline();
    notifyProjectChanged();
}

const std::vector<TimelineClip>& TimelineWidget::clips() const noexcept {
    return model_.clips();
}

int TimelineWidget::playheadFrame() const noexcept {
    return model_.playheadFrame();
}

int TimelineWidget::totalFrames() const noexcept {
    return model_.totalFrames();
}

QHash<QString, QImage> TimelineWidget::stillMedia() const {
    QHash<QString, QImage> images;
    for (auto media = mediaAssets_.constBegin(); media != mediaAssets_.constEnd(); ++media) {
        if (media->type == TimelineTrackType::Video && !media->image.isNull()) {
            images.insert(media.key(), media->image);
        }
    }
    return images;
}

QHash<QString, MediaTimebase> TimelineWidget::mediaTimebases() const {
    QHash<QString, MediaTimebase> timebases;
    for (auto media = mediaAssets_.constBegin(); media != mediaAssets_.constEnd(); ++media) {
        if (media->type == TimelineTrackType::Video && media->sourceRate.isValid()) {
            timebases.insert(media.key(), {media->sourceRate, media->sourceFrameCount});
        }
    }
    return timebases;
}

bool TimelineWidget::setClipEffects(int clipId, std::shared_ptr<const EffectStack> effects) {
    const TimelineClip* clip = model_.clipById(clipId);
    if (!clip) {
        return false;
    }
    static const EffectStack none;
    const EffectStack& before = clip->effects ? *clip->effects : none;
    const EffectStack& after = effects ? *effects : none;
    const QString name = graphEditName(before, after);
    const bool merges = before.size() == after.size();
    model_.setClipEffects(clipId, std::move(effects));
    holdEdit({clipId}, ClipPart::Graph, name, merges);
    return true;
}

ChannelLayoutDescriptor TimelineWidget::trackChannels(int trackId) const { return canvas_->analysedChannelsOf(trackId); }

bool TimelineWidget::setClipLooks(const PerClip<std::shared_ptr<const EffectInstance>>& looks) {
    std::vector<int> changed;
    for (const auto& [id, look] : looks) {
        if (model_.setClipLook(id, look)) {
            changed.push_back(id);
        }
    }
    if (changed.empty()) {
        return false;
    }
    holdEdit(changed, ClipPart::Look, changed.size() > 1 ? tr("Edit Clips") : tr("Edit Clip"));
    return true;
}

bool TimelineWidget::setClipRetimes(const PerClip<ClipRetime>& retimes) {
    bool changed = false;
    bool unlinked = false;
    for (const auto& [id, retime] : retimes) {
        const TimelineClip* clip = model_.clipById(id);
        const bool linked = clip && clip->linkGroupId > 0;
        if (model_.setClipRetime(id, retime)) {
            changed = true;
            unlinked = unlinked || (linked && model_.clipById(id)->linkGroupId == 0);
        }
    }
    if (!changed) {
        return false;
    }
    stopPlayback();
    if (unlinked) {
        notifyStatus(tr("The sound keeps its pace: it is no longer linked to the clip."));
    }
    refreshTimeline();
    notifyProjectChanged(retimes.size() > 1 ? tr("Retime Clips") : tr("Retime Clip"), true);
    notifyFrameChanged();
    return true;
}

bool TimelineWidget::setClipFadeFrames(const PerClip<FadeFrames>& fades) {
    std::vector<int> changed;
    for (const auto& [id, wanted] : fades) {
        const TimelineClip* clip = model_.clipById(id);
        if (!clip) {
            continue;
        }
        const int in = std::clamp(wanted.in, 0, clip->durationFrames);
        const int out = std::clamp(wanted.out, 0, clip->durationFrames - in);
        if ((in != clip->fadeInFrames || out != clip->fadeOutFrames) && model_.setClipFades(id, in, out)) {
            changed.push_back(id);
        }
    }
    if (changed.empty()) {
        return false;
    }
    canvas_->update();
    holdEdit(changed, ClipPart::Fades, tr("Fade"));
    return true;
}

bool TimelineWidget::setClipGrade(int clipId, std::shared_ptr<const ColorGrade> grade) {
    if (!model_.setClipGrade(clipId, std::move(grade))) {
        return false;
    }
    holdEdit({clipId}, ClipPart::Grade, tr("Color Grade"));
    return true;
}

bool TimelineWidget::setClipMarkers(int clipId, std::vector<ClipMarker> markers) {
    if (!model_.setClipMarkers(clipId, std::move(markers))) {
        return false;
    }
    notifyProjectChanged(tr("Edit Markers"));
    canvas_->update();
    return true;
}

int TimelineWidget::defaultEffectFrames() const noexcept {
    return std::max(1, model_.frameRate().nominalFramesPerSecond());
}

TimelineEffectDrop TimelineWidget::evaluateTimelineEffect(const TimelineEffect& effect,
                                                          int clipId, ClipEdge edge) const {
    return TimelineEffectRules::evaluate(model_, effect, clipId, edge, defaultEffectFrames());
}

TimelineEffectDrop TimelineWidget::applyTimelineEffect(const TimelineEffect& effect, int clipId,
                                                       ClipEdge edge) {
    const TimelineEffectDrop drop = evaluateTimelineEffect(effect, clipId, edge);
    if (!drop.allowed()) {
        notifyStatus(drop.message);
        return drop;
    }
    stopPlayback();
    const TimelineClip* clip = model_.clipById(drop.clipId);
    int previewFrame = drop.edgeFrame;
    switch (effect.kind) {
    case TimelineEffect::Kind::FadeIn:
        model_.setClipFades(clip->id, drop.frames, clip->fadeOutFrames);
        previewFrame = drop.edgeFrame + drop.frames / 2;
        break;
    case TimelineEffect::Kind::FadeOut:
        model_.setClipFades(clip->id, clip->fadeInFrames, drop.frames);
        previewFrame = drop.edgeFrame - (drop.frames + 1) / 2;
        break;
    case TimelineEffect::Kind::Transition:
        model_.setClipTransition(clip->id, effect.transition, drop.frames);
        break; // the cut itself: half way through the transition
    }
    model_.selectClip(drop.clipId);
    notifyProjectChanged(effect.kind == TimelineEffect::Kind::Transition ? tr("Add Transition") : tr("Add Fade"));
    // Edge preview: the viewer shows the effect at once, the Inspector its
    // values, and Backspace would take it away again.
    setPlayheadFrame(std::max(0, previewFrame), model_.clipById(drop.clipId)->trackId);
    selectEdgeEffect({drop.clipId, effect.kind == TimelineEffect::Kind::FadeOut ? ClipEdge::End : ClipEdge::Start,
                      effect.kind == TimelineEffect::Kind::Transition});
    refreshTimeline();
    notifyFrameChanged();
    notifyStatus(drop.message);
    return drop;
}

void TimelineWidget::setEdgeEffectSelectionHandler(EdgeEffectSelectionHandler handler) {
    edgeEffectSelectionHandler_ = std::move(handler);
}

void TimelineWidget::selectEdgeEffect(const EdgeEffectSelection& selection) {
    const EdgeEffectSelection next =
        selection.valid() && edgeEffectState(selection) ? selection : EdgeEffectSelection();
    if (next == selectedEdgeEffect_) {
        return;
    }
    selectedEdgeEffect_ = next;
    canvas_->setSelectedEdgeEffect(next.clipId, next.edge, next.transition);
    if (edgeEffectSelectionHandler_) {
        edgeEffectSelectionHandler_();
    }
}

std::optional<TimelineWidget::EdgeEffectState> TimelineWidget::edgeEffectState(
    const EdgeEffectSelection& selection) const {
    const TimelineClip* clip = model_.clipById(selection.clipId);
    if (!clip) {
        return std::nullopt;
    }
    EdgeEffectState state;
    if (selection.transition) {
        const TransitionWindow window = model_.transitionWindow(*clip);
        if (window.frames <= 0) {
            return std::nullopt;
        }
        state.effect = {TimelineEffect::Kind::Transition, clip->transition.kind};
        state.style = clip->transition;
        state.frames = window.frames;
    } else {
        const bool in = selection.edge == ClipEdge::Start;
        state.effect = {in ? TimelineEffect::Kind::FadeIn : TimelineEffect::Kind::FadeOut};
        state.style = in ? clip->fadeIn : clip->fadeOut;
        state.frames = std::min(in ? clip->fadeInFrames : clip->fadeOutFrames, clip->durationFrames);
        if (state.frames <= 0) {
            return std::nullopt;
        }
    }
    // The room the rules leave at this edge (the effect itself excluded).
    if (selection.transition) {
        const TimelineEffectDrop room = TimelineEffectRules::evaluate(
            model_, state.effect, clip->id, ClipEdge::Start, std::numeric_limits<int>::max() / 4);
        state.maximumFrames = std::max(state.frames, room.allowed() ? room.frames : 0);
    } else {
        state.maximumFrames = std::max(
            state.frames, TimelineEffectRules::fadeRoom(model_, *clip, selection.edge));
    }
    return state;
}

int TimelineWidget::setEdgeEffect(const EdgeEffectSelection& selection, const TransitionStyle& style,
                                  int frames, bool finished) {
    const std::optional<EdgeEffectState> state = edgeEffectState(selection);
    if (!state || model_.isTrackLocked(model_.clipById(selection.clipId)->trackId)) {
        return 0;
    }
    frames = std::clamp(frames, 1, state->maximumFrames);
    const TimelineClip* clip = model_.clipById(selection.clipId);
    const bool in = selection.edge == ClipEdge::Start;
    const bool changed = style != state->style ||
        frames != (selection.transition ? clip->transitionFrames : in ? clip->fadeInFrames : clip->fadeOutFrames);
    if (changed) {
        stopPlayback();
        if (selection.transition) {
            model_.setClipTransition(clip->id, style, frames);
        } else {
            model_.setClipFadeStyles(clip->id, in ? style : clip->fadeIn, in ? clip->fadeOut : style);
            model_.setClipFades(clip->id, in ? frames : clip->fadeInFrames, in ? clip->fadeOutFrames : frames);
        }
        canvas_->update();
        if (edgeEffectSelectionHandler_) {
            edgeEffectSelectionHandler_();
        }
    }
    if (finished && (changed || !selection.transition)) {
        holdEdit({clip->id}, ClipPart::Fades, selection.transition ? tr("Transition") : tr("Fade"));
        notifyFrameChanged();
    } else if (finished) {
        notifyFrameChanged();
    }
    return frames;
}

bool TimelineWidget::removeEdgeEffect(int clipId, ClipEdge edge) {
    const TimelineClip* clip = model_.clipById(clipId);
    if (!clip || model_.isTrackLocked(clip->trackId)) {
        return false;
    }
    bool changed = false;
    if (TimelineEffectRules::transitionFramesInside(model_, *clip, edge) > 0) {
        const TimelineClip* incoming = edge == ClipEdge::Start ? clip : model_.nextAdjacentClip(*clip);
        changed = model_.setClipTransition(incoming->id, incoming->transition, 0);
    } else if (edge == ClipEdge::Start && clip->fadeInFrames > 0) {
        changed = model_.setClipFades(clipId, 0, clip->fadeOutFrames);
    } else if (edge == ClipEdge::End && clip->fadeOutFrames > 0) {
        changed = model_.setClipFades(clipId, clip->fadeInFrames, 0);
    }
    if (changed) {
        stopPlayback();
        selectEdgeEffect({});
        refreshTimeline();
        notifyProjectChanged(tr("Remove Fade or Transition"));
        notifyFrameChanged();
    }
    return changed;
}

int TimelineWidget::selectedClipId() const noexcept {
    const TimelineClip* clip = model_.selectedClip();
    return clip ? clip->id : -1;
}

void TimelineWidget::setTrackFilter(std::optional<TimelineTrackType> type) {
    trackFilter_ = type;
    canvas_->setTrackFilter(type);
}

void TimelineWidget::showView() {
    view_->showPart(canvas_->contentSize(), canvas_->scrollPosition());
    const double zoom = canvas_->scale().pixelsPerFrame;
    const QSignalBlocker blocker(zoomSlider_);
    zoomSlider_->setValue(static_cast<int>(std::lround(TimelineScale::position(zoom, canvas_->minimumZoom()) * ZoomSliderSteps)));
    zoomLabel_->setText(tr("%1 px/f").arg(zoom, 0, 'f', zoom >= 10.0 ? 0 : zoom >= 1.0 ? 1 : zoom >= 0.1 ? 2 : 4));
}

double TimelineWidget::zoom() const noexcept { return canvas_->scale().pixelsPerFrame; }

void TimelineWidget::zoomToFit() { canvas_->zoomToFit(); }

int TimelineWidget::trackHeight() const noexcept { return canvas_->trackHeight(); }

void TimelineWidget::setTrackHeight(int pixels) { heightSlider_->setValue(pixels); }

const VisualRowMap& TimelineWidget::rowMap() const noexcept { return canvas_->rowMap(); }

void TimelineWidget::setTrackExpanded(int trackId, bool expanded) {
    const TimelineTrack* track = model_.trackById(trackId);
    if (track && track->type == TimelineTrackType::Audio) {
        canvas_->setExpanded(trackId, expanded);
    }
}

bool TimelineWidget::isTrackExpanded(int trackId) const { return canvas_->isExpanded(trackId); }

void TimelineWidget::showChannelLevels(const std::map<int, std::array<float, MaxSourceChannels>>& levels) {
    canvas_->showChannelLevels(levels);
}

std::vector<int> TimelineWidget::outputTracks() const { return canvas_->outputTracks(); }

void TimelineWidget::showOutputs(const std::vector<LaneBin>& bins, int sampleRate) { canvas_->showOutputs(bins, sampleRate); }

void TimelineWidget::setArmHandlers(std::function<void(int)> toggle, std::function<void(int, const QPoint&)> menu) {
    armHandler_ = std::move(toggle);
    canvas_->setArmCallbacks(std::move(menu));
}

void TimelineWidget::showArmed(int trackId, const std::array<float, 2>& input, bool recording) {
    canvas_->showArmed(trackId, input, recording);
}

void TimelineWidget::showTake(const LiveTake* take) { canvas_->showTake(take); }

void TimelineWidget::startRecording(int trackId, int fromFrame, int punchFrame) {
    stopPlayback();
    setPlayheadFrame(fromFrame);
    recordingTrack_ = trackId;
    punchFrame_ = punchFrame;
    model_.setOpenEnd(model_.playheadFrame() + 1);
    startPlayback(1.0);
}

void TimelineWidget::stopRecording() {
    stopPlayback();
    recordingTrack_ = -1;
    model_.setOpenEnd(0);
    canvas_->refresh();
    updateFrameDisplay();
}

bool TimelineWidget::addRecording(const QString& path, int trackId, int startFrame, int duration) {
    const auto media = mediaAssets_.constFind(path);
    const TimelineTrack* track = model_.trackById(trackId);
    if (media == mediaAssets_.cend() || !track || track->type != TimelineTrackType::Audio || track->locked) {
        return false;
    }
    SourceRange source;
    source.path = path.toStdString();
    source.rate = media->sourceRate;
    source.frameCount = media->sourceFrameCount;
    source.duration = std::clamp(duration, 1, std::max(1, mediaDurationFrames(*media)));
    source.video = false;
    source.audio = true;
    const int position = model_.trackPosition(trackId);
    const EditResult result = model_.placeSource(SourceEdit::Overwrite, source, {position, position}, startFrame);
    if (result.problem != EditProblem::None) {
        return false;
    }
    refreshTimeline();
    setPlayheadFrame(result.endFrame);
    model_.selectClip(result.clipId);
    notifyProjectChanged(tr("Record"));
    return true;
}

void TimelineWidget::toggleChannel(int trackId, int channel, bool solo) {
    if (canvas_->isDragging() || channel < 0 || channel >= MaxSourceChannels) {
        return;
    }
    AudioMix mix = *mix_;
    AudioTrackMix strip = mix.track(trackId);
    std::uint16_t& mask = solo ? strip.channelSolos : strip.channelMutes;
    mask = static_cast<std::uint16_t>(mask ^ 1U << channel);
    mix.setTrack(trackId, strip);
    replaceMix(std::make_shared<const AudioMix>(std::move(mix)));
    canvas_->update();
    notifyProjectChanged((solo ? tr("Solo Channel %1") : tr("Mute Channel %1"))
                             .arg(QString::fromLatin1(canvas_->channelsOf(trackId).label(channel))));
}

bool TimelineWidget::renameTrack(int trackId, const QString& name) {
    if (!model_.renameTrack(trackId, name.trimmed().toStdString())) {
        return false;
    }
    showTracks();
    canvas_->update();
    notifyProjectChanged(tr("Rename Track"));
    return true;
}

void TimelineWidget::askTrackName(int trackId) {
    const TimelineTrack* track = model_.trackById(trackId);
    if (!track) {
        return;
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(this, tr("Rename Track"), tr("Name (empty: the number of the track)"),
                                               QLineEdit::Normal, QString::fromStdString(track->customName), &accepted);
    if (accepted) {
        renameTrack(trackId, name);
    }
}

void TimelineWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Z && event->modifiers() == Qt::ShiftModifier) {
        zoomToFit();
        return;
    }
    if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Minus) { // not of the number pad: that is a timecode
        setZoom(zoom() * (event->key() == Qt::Key_Plus ? TimelineScale::Step : 1.0 / TimelineScale::Step));
        return;
    }
    QWidget::keyPressEvent(event);
}

void TimelineWidget::followPlayhead() {
    // Page flip: when the playhead leaves the visible part (or comes close
    // to its right edge) the view jumps so the playhead is near the left.
    const int x = canvas_->frameToX(model_.playheadFrame());
    const int margin = std::min(80, std::max(0, (canvas_->width() - TimelineOriginX) / 8));
    if (x > canvas_->width() - margin || x < TimelineOriginX) {
        const double start = model_.playheadFrame() * canvas_->scale().pixelsPerFrame;
        view_->horizontalScrollBar()->setValue(static_cast<int>(start) - margin);
    }
}

void TimelineWidget::setHeader(QWidget* header) {
    static_cast<QVBoxLayout*>(layout())->insertWidget(0, header);
}

bool TimelineWidget::informClips() {
    for (auto media = mediaAssets_.cbegin(); media != mediaAssets_.cend(); ++media) {
        model_.setSourcePicture(media.key().toStdString(), media->shape, media->seeThrough);
    }
    // They may have been away while a file was probed again or replaced.
    std::unordered_map<std::string, const MediaAsset*> known;
    std::vector<std::pair<int, const MediaAsset*>> news;
    for (const TimelineClip& clip : model_.clips()) {
        const auto [place, first] = known.try_emplace(clip.sourcePath, nullptr);
        if (first) {
            const auto found = mediaAssets_.constFind(QString::fromStdString(clip.sourcePath));
            place->second = found != mediaAssets_.cend() && found->sourceRate.isValid() ? &*found : nullptr;
        }
        const MediaAsset* asset = place->second;
        if (asset && (clip.sourceRate != asset->sourceRate || clip.sourceFrameCount != asset->sourceFrameCount)) {
            news.emplace_back(clip.id, asset);
        }
    }
    for (const auto& [id, asset] : news) {
        model_.setClipSource(id, asset->sourceRate, asset->sourceFrameCount);
        fitClip(id);
    }
    return !news.empty();
}

TimelineWidget::State TimelineWidget::exchange(State next) {
    stopPlayback();
    endTrim();
    finishEdit(); // a step of the timeline that goes
    State previous{std::move(model_), std::move(mix_),        {videoPatch_, audioPatch_},
                   std::move(history_), canvas_->scale().pixelsPerFrame, canvas_->scrollPosition()};
    model_ = std::move(next.model);
    mix_ = std::move(next.mix);
    videoPatch_ = next.targets.video;
    audioPatch_ = next.targets.audio;
    appendFrame_ = -1;
    selectedCaption_ = -1;
    model_.setCanvas(compositionSize_);
    clock_->setFrameRate(model_.frameRate());
    const bool changed = informClips();
    registerCompositionOfClips();
    if (next.history && !changed) {
        history_ = std::move(*next.history);
    } else {
        history_ = {};
        clearHistory();
    }
    selectEdgeEffect({});
    canvas_->showMix(*mix_);
    refreshTimeline();
    if (next.zoom > 0.0) {
        canvas_->setZoom(next.zoom);
        canvas_->scrollTo(next.scroll);
        showView();
    } else {
        zoomToFit();
    }
    notifyFrameChanged();
    return previous;
}

bool TimelineWidget::loadClips(const QJsonArray& clips, QString* errorMessage,
                               const FrameRate& frameRate, const QJsonObject& editing) {
    TimelineModel loaded = model_;
    TimelineJson::Targets targets;
    if (!TimelineJson::read(clips, editing, frameRate.isValid() ? frameRate : model_.frameRate(), &loaded, &targets, errorMessage)) {
        return false;
    }

    stopPlayback();
    endTrim(); // its clips are about to go
    model_ = std::move(loaded);
    model_.setCanvas(compositionSize_);
    informClips();
    videoPatch_ = targets.video; // -1: showTracks() takes the first
    audioPatch_ = targets.audio;
    clock_->setFrameRate(model_.frameRate());
    registerCompositionOfClips();
    clearHistory();
    refreshTimeline();
    notifyFrameChanged();
    return true;
}


// --- Tracks -----------------------------------------------------------------------

void TimelineWidget::showTracks() {
    if (!model_.trackById(videoPatch_)) {
        videoPatch_ = model_.trackAt(TimelineTrackType::Video, 0)->id;
    }
    if (!model_.trackById(audioPatch_) ||
        model_.trackPosition(audioPatch_) == model_.trackPosition(videoPatch_)) {
        audioPatch_ = -1;
    }
    canvas_->setPatch(videoPatch_, targetTrack(TimelineTrackType::Audio));
    const TimelineTracks& tracks = model_.tracks();
    if (!std::equal(tracks.begin(), tracks.end(), shownTracks_.begin(), shownTracks_.end(),
                    [](const TimelineTrack& a, const TimelineTrack& b) { return a.id == b.id && a.type == b.type; })) {
        shownTracks_ = tracks;
        if (tracksChangedHandler_) {
            tracksChangedHandler_();
        }
    }
}

int TimelineWidget::targetTrack(TimelineTrackType type) const noexcept {
    if (type == TimelineTrackType::Video) {
        return videoPatch_;
    }
    const TimelineTrack* partner = model_.trackAt(TimelineTrackType::Audio, sourcePatch().audio);
    return partner ? partner->id : -1;
}

SourcePatch TimelineWidget::sourcePatch() const noexcept {
    const int video = model_.trackPosition(videoPatch_);
    return {video, audioPatch_ < 0 ? video : model_.trackPosition(audioPatch_)};
}

void TimelineWidget::setTargetTrack(int trackId) {
    if (!model_.trackById(trackId) || trackId == videoPatch_ || trackId == audioPatch_) {
        return;
    }
    (model_.isVideoTrack(trackId) ? videoPatch_ : audioPatch_) = trackId;
    showTracks();
    notifyProjectChanged();
}

bool TimelineWidget::isTrackSwitched(int trackId, TrackSwitch which) const {
    const TimelineTrack* track = model_.trackById(trackId);
    if (!track || which == TrackSwitch::Locked) {
        return track && track->locked;
    }
    const bool muted = which == TrackSwitch::Muted;
    if (track->type == TimelineTrackType::Audio) {
        const AudioTrackMix strip = mix_->track(trackId);
        return muted ? strip.mute : strip.solo;
    }
    return muted ? track->muted : track->solo;
}

void TimelineWidget::setTrackSwitch(int trackId, TrackSwitch which, bool on) {
    if (canvas_->isDragging() || !model_.trackById(trackId) || isTrackSwitched(trackId, which) == on) {
        return;
    }
    const bool video = model_.isVideoTrack(trackId);
    if (video || which == TrackSwitch::Locked) {
        model_.setTrackSwitch(trackId, which, on);
    } else {
        AudioMix mix = *mix_;
        AudioTrackMix strip = mix.track(trackId);
        (which == TrackSwitch::Muted ? strip.mute : strip.solo) = on;
        mix.setTrack(trackId, strip);
        replaceMix(std::make_shared<const AudioMix>(std::move(mix)));
    }
    canvas_->update();
    if (video && which != TrackSwitch::Locked) {
        notifyFrameChanged();
    }
    const QString name = QString::fromStdString(model_.trackById(trackId)->name);
    notifyProjectChanged((which == TrackSwitch::Locked  ? tr("Lock %1")
                          : which == TrackSwitch::Muted ? tr("Mute %1")
                                                        : tr("Solo %1")).arg(name));
}

int TimelineWidget::addTrack(TimelineTrackType type, int position) {
    stopPlayback();
    const int id = model_.addTrack(type, position);
    tracksEdited(tr("Add Track"));
    return id;
}

bool TimelineWidget::applyEdit(const QString& name, const std::function<bool(TimelineModel&)>& edit) {
    if (isDragging()) {
        return false;
    }
    stopPlayback();
    finishEdit();
    TimelineModel edited = model_;
    if (!edit(edited)) {
        return false;
    }
    model_ = std::move(edited);
    appendFrame_ = -1;
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(name);
    return true;
}

std::optional<SourceRange> TimelineWidget::sourceOf(const QString& path) const {
    const auto media = mediaAssets_.constFind(path);
    if (media == mediaAssets_.cend()) {
        return std::nullopt;
    }
    SourceRange source;
    source.path = path.toStdString();
    source.rate = media->sourceRate;
    source.frameCount = media->sourceFrameCount;
    source.duration = mediaDurationFrames(*media);
    source.video = media->type == TimelineTrackType::Video;
    source.audio = media->audioStreams > 0;
    source.audioStreams = media->audioStreams;
    return source.duration > 0 ? std::optional<SourceRange>(std::move(source)) : std::nullopt;
}

bool TimelineWidget::removeTrack(int trackId) {
    stopPlayback();
    if (!model_.removeTrack(trackId)) {
        notifyStatus(model_.isTrackLocked(trackId) ? tr("The track is locked.")
                                                   : tr("The last track of its kind stays."));
        return false;
    }
    if (mix_->tracks().count(trackId) != 0) { // its solo would silence the others
        AudioMix mix = *mix_;
        mix.setTrack(trackId, {});
        replaceMix(std::make_shared<const AudioMix>(std::move(mix)));
    }
    tracksEdited(tr("Remove Track"));
    return true;
}

bool TimelineWidget::moveTrack(int trackId, int position) {
    stopPlayback();
    if (!model_.moveTrack(trackId, position)) {
        return false;
    }
    tracksEdited(tr("Move Track"));
    return true;
}

void TimelineWidget::tracksEdited(const QString& name) {
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(name);
}

void TimelineWidget::openTrackMenu(int trackId, const QPoint& globalPosition) {
    QMenu menu(this);
    if (const TimelineTrack* track = model_.trackById(trackId)) {
        const TimelineTrackType type = track->type;
        const int position = model_.trackPosition(trackId);
        const int last = model_.trackCount(type) - 1;
        // Audio tracks count from the bottom up.
        const int up = type == TimelineTrackType::Video ? -1 : 1;
        const int above = type == TimelineTrackType::Video ? position : position + 1;
        const int below = type == TimelineTrackType::Video ? position + 1 : position;
        menu.addAction(tr("Rename Track…"), this, [this, trackId] { askTrackName(trackId); });
        if (type == TimelineTrackType::Audio) {
            const bool open = canvas_->isExpanded(trackId);
            menu.addAction(open ? tr("Hide Channels") : tr("Show Channels"), this,
                           [this, trackId, open] { setTrackExpanded(trackId, !open); });
        }
        menu.addSeparator();
        menu.addAction(tr("Insert Track Above"), this, [this, type, above] { addTrack(type, above); });
        menu.addAction(tr("Insert Track Below"), this, [this, type, below] { addTrack(type, below); });
        menu.addSeparator();
        menu.addAction(tr("Move Up"), this, [this, trackId, position, up] { moveTrack(trackId, position + up); })
            ->setEnabled(position + up >= 0 && position + up <= last);
        menu.addAction(tr("Move Down"), this, [this, trackId, position, up] { moveTrack(trackId, position - up); })
            ->setEnabled(position - up >= 0 && position - up <= last);
        menu.addSeparator();
        menu.addAction(tr("Delete Track and Its Clips"), this, [this, trackId] { removeTrack(trackId); })
            ->setEnabled(last > 0 && !track->locked);
        menu.addSeparator();
    }
    menu.addAction(tr("Add Video Track"), this, [this] { addTrack(TimelineTrackType::Video); });
    menu.addAction(tr("Add Audio Track"), this, [this] { addTrack(TimelineTrackType::Audio); });
    menu.exec(globalPosition);
}


const std::vector<ClipMarker>& TimelineWidget::markersOf(int clipId) const {
    const TimelineClip* clip = model_.clipById(clipId);
    return clip ? clip->markers : model_.markers();
}

void TimelineWidget::setMarkersOf(int clipId, std::vector<ClipMarker> markers) {
    if (clipId >= 0) {
        setClipMarkers(clipId, std::move(markers));
        return;
    }
    model_.setMarkers(std::move(markers));
    canvas_->update();
    notifyProjectChanged(tr("Edit Markers"));
}

std::optional<std::pair<int, std::size_t>> TimelineWidget::markerAtPlayhead() const {
    const TimelineClip* clip = model_.selectedClip();
    for (const int owner : {clip ? clip->id : -1, -1}) {
        const std::int64_t frame =
            owner < 0 ? model_.playheadFrame()
                      : clip->sourceStartFrame + static_cast<std::int64_t>(model_.playheadFrame()) - clip->startFrame;
        const std::vector<ClipMarker>& markers = markersOf(owner);
        // The latest that covers the frame: a point inside a long span.
        for (std::size_t index = markers.size(); index-- > 0;) {
            if (frame >= markers[index].sourceFrame && frame < markers[index].sourceFrame + markers[index].frames) {
                return std::pair{owner, index};
            }
        }
    }
    return std::nullopt;
}

void TimelineWidget::setCaptions(CaptionTrack captions, const QString& edit, bool merges) {
    if (captions == *model_.captions()) {
        return;
    }
    model_.setCaptions(std::move(captions));
    refreshTimeline(); // the lane comes and goes with them
    notifyFrameChanged();
    notifyProjectChanged(edit, merges);
    selectCaption(selectedCaption_);
}

void TimelineWidget::selectCaption(int index) {
    selectedCaption_ = index < static_cast<int>(model_.captions()->captions.size()) ? index : -1;
    canvas_->setSelectedCaption(selectedCaption_);
    if (captionHandlers_.changed) {
        captionHandlers_.changed();
    }
}

void TimelineWidget::dragCaption(const CaptionLane::Hit& hit, int distance) {
    const Caption& caption = draggedCaptions_->captions[static_cast<std::size_t>(hit.index)];
    const int start = static_cast<int>(caption.start);
    const int end = static_cast<int>(caption.end);
    distance += hit.part == CaptionLane::Part::Start ? snapOffset({start + distance})
                : hit.part == CaptionLane::Part::End ? snapOffset({end + distance})
                                                     : snapOffset({start + distance, end + distance});
    CaptionTrack moved = CaptionLane::dragged(*draggedCaptions_, hit, distance);
    const Caption& now = moved.captions[static_cast<std::size_t>(hit.index)];
    confirmSnap({static_cast<int>(now.start), static_cast<int>(now.end)});
    model_.setCaptions(std::move(moved));
    canvas_->update();
}

void TimelineWidget::addMarker(bool onClip) {
    const TimelineClip* clip = onClip ? model_.selectedClip() : nullptr;
    const int playhead = model_.playheadFrame();
    if (onClip && (!clip || playhead < clip->startFrame || playhead >= clip->endFrame())) {
        notifyStatus(tr("Select a clip under the playhead to mark it."));
        return;
    }
    ClipMarker marker;
    marker.sourceFrame = clip ? clip->sourceStartFrame + static_cast<std::int64_t>(playhead) - clip->startFrame : playhead;
    marker.colour = clip ? 1 : 2;
    const int owner = clip ? clip->id : -1;
    std::vector<ClipMarker> markers = markersOf(owner);
    if (std::any_of(markers.cbegin(), markers.cend(),
                    [&](const ClipMarker& other) { return other.sourceFrame == marker.sourceFrame; })) {
        notifyStatus(tr("There is a marker at this frame already (Shift+M edits it)."));
        return;
    }
    markers.push_back(marker);
    setMarkersOf(owner, std::move(markers));
}

void TimelineWidget::editMarker() {
    stopPlayback();
    const auto found = markerAtPlayhead();
    if (!found) {
        notifyStatus(tr("There is no marker at the playhead."));
        return;
    }
    std::vector<ClipMarker> markers = markersOf(found->first);
    const auto marker = markers.begin() + static_cast<std::ptrdiff_t>(found->second);
    switch (editMarkerDialog(this, *marker, model_.frameRate())) {
    case MarkerEdit::Cancelled: return;
    case MarkerEdit::Removed: markers.erase(marker); break;
    case MarkerEdit::Changed: break;
    }
    setMarkersOf(found->first, std::move(markers));
}

void TimelineWidget::jumpToMarker(int direction) {
    const int playhead = model_.playheadFrame();
    int target = -1;
    const auto consider = [&](int frame) {
        if (direction > 0 ? frame > playhead && (target < 0 || frame < target) : frame < playhead && frame > target) {
            target = frame;
        }
    };
    for (const ClipMarker& marker : model_.markers()) {
        consider(static_cast<int>(marker.sourceFrame));
    }
    for (const TimelineClip& clip : model_.clips()) {
        for (const auto& [frame, frames] : TimelineModel::visibleMarkerRanges(clip)) {
            consider(frame);
        }
    }
    if (target < 0 || target >= model_.totalFrames()) {
        notifyStatus(direction > 0 ? tr("No marker after the playhead.") : tr("No marker before the playhead."));
        return;
    }
    stopPlayback();
    setPlayheadFrame(target);
    followPlayhead();
}

void TimelineWidget::showTimecodeEntry(const QString& text) {
    if (text.isNull()) {
        updateFrameDisplay();
    } else {
        frameLabel_->setText(tr("Go to: %1").arg(text));
    }
}

void TimelineWidget::enterTimecode(const QString& text, bool moveClip) {
    const std::optional<TimecodeInput> input = model_.timecode().parse(text);
    if (!input) {
        notifyStatus(tr("\"%1\" is no timecode.").arg(text));
        return;
    }
    const auto from = [&input](int origin) {
        return static_cast<int>(std::clamp<std::int64_t>((input->relative ? origin : 0) + input->frames, 0,
                                                         std::numeric_limits<int>::max() / 2));
    };
    if (!moveClip) {
        stopPlayback();
        setPlayheadFrame(from(model_.playheadFrame()));
        followPlayhead();
        return;
    }
    const TimelineClip* clip = model_.selectedClip();
    if (!clip) {
        notifyStatus(tr("Select a timeline clip first."));
        return;
    }
    stopPlayback();
    const int start = from(clip->startFrame);
    const bool moved = linkButton_->isChecked() && clip->linkGroupId > 0
        ? model_.moveLinkedClip(clip->id, clip->trackId, start)
        : model_.moveClip(clip->id, clip->trackId, start);
    if (!moved) {
        notifyStatus(tr("Move canceled: that channel range is occupied."));
        return;
    }
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(tr("Move Clip"));
}

void TimelineWidget::setFrameChangedHandler(FrameChangedHandler handler) {
    frameChangedHandler_ = std::move(handler);
    notifyFrameChanged();
}

void TimelineWidget::setStatusHandler(StatusHandler handler) {
    statusHandler_ = std::move(handler);
}

void TimelineWidget::setAudioPlaybackHandler(AudioPlaybackHandler handler) {
    audioPlaybackHandler_ = std::move(handler);
}

void TimelineWidget::setVideoPlaybackHandler(VideoPlaybackHandler handler) {
    videoPlaybackHandler_ = std::move(handler);
    notifyFrameChanged();
}

void TimelineWidget::setProjectChangedHandler(ProjectChangedHandler handler) {
    projectChangedHandler_ = std::move(handler);
}

void TimelineWidget::setClipActivatedHandler(ClipActivatedHandler handler) {
    clipActivatedHandler_ = std::move(handler);
}

void TimelineWidget::dragClipFades(int clipId, int fadeInFrames, int fadeOutFrames,
                                   bool finished) {
    const TimelineClip* clip = model_.clipById(clipId);
    if (!clip) {
        return;
    }
    // Fades never meet a transition at an edge, and fades plus transition
    // parts never cover more than the clip.
    const int transitionIn = TimelineEffectRules::transitionFramesInside(model_, *clip, ClipEdge::Start);
    const int transitionOut = TimelineEffectRules::transitionFramesInside(model_, *clip, ClipEdge::End);
    const int room = std::max(0, clip->durationFrames - transitionIn - transitionOut);
    fadeInFrames = transitionIn > 0 ? 0 : std::clamp(fadeInFrames, 0, room);
    fadeOutFrames = transitionOut > 0 ? 0 : std::clamp(fadeOutFrames, 0, room - fadeInFrames);
    const bool changed =
        fadeInFrames != clip->fadeInFrames || fadeOutFrames != clip->fadeOutFrames;
    if (changed) {
        stopPlayback();
        model_.setClipFades(clipId, fadeInFrames, fadeOutFrames);
        canvas_->updateClipArea(*model_.clipById(clipId));
    }
    if (finished) {
        notifyFrameChanged();
        notifyProjectChanged(tr("Fade"));
    }
}

int TimelineWidget::freeStartFrame(int trackId, int startFrame, int duration) const {
    const TimelineLanes& lanes = model_.lanes();
    const TimelineLanes::Lane* lane = lanes.laneOf(trackId);
    startFrame = std::max(0, startFrame);
    if (!lane || lanes.isFree(*lane, startFrame, startFrame + duration)) {
        return lane ? startFrame : -1;
    }
    // Dropped onto a clip: line up after it, and past the clips that follow
    // it without a gap wide enough, at the first place that fits. Else it is
    // free at the drop point but too short before the next clip.
    int slot = lanes.slotAt(*lane, startFrame);
    while (slot >= 0 && slot + 1 < lane->end() && lanes.start(slot + 1) < lanes.end(slot) + duration) {
        ++slot;
    }
    return slot < 0 ? -1 : lanes.end(slot);
}

void TimelineWidget::notifyProjectChanged(const QString& edit, bool merges, int playheadBefore) {
    if (!edit.isEmpty()) {
        recordEdit(edit, merges, playheadBefore);
    }
    if (projectChangedHandler_) {
        projectChangedHandler_();
    }
}

// --- Undo and redo ----------------------------------------------------------------

void TimelineWidget::holdEdit(const std::vector<int>& clipIds, ClipPart part, const QString& label, bool goesOn) {
    const bool sameClips = held_ && std::equal(clipIds.begin(), clipIds.end(), held_->clips.begin(), held_->clips.end(),
                                               [](int id, const TimelineClip& clip) { return clip.id == id; });
    if (held_ && (!goesOn || !sameClips || held_->label != label)) {
        finishEdit();
    }
    if (!held_) {
        held_ = HeldEdit{{}, label, goesOn};
    }
    held_->clips.clear();
    bool sound = false;
    for (const int id : clipIds) {
        held_->clips.push_back(*model_.clipById(id));
        sound = sound || !model_.isVideoClip(held_->clips.back());
    }
    if (goesOn) {
        heldTimer_->start();
    } else {
        finishEdit();
    }
    if (clockRunning_ && sound) {
        prepareClock(); // heard at once; the streams go on
    }
    if (clipEditedHandler_) {
        clipEditedHandler_(clipIds, part);
    }
    // It may have made the clip invisible, or visible again.
    const TimelineClip* shown = videoClipAtFrame(model_.playheadFrame());
    if ((shown ? shown->id : -1) != shownClipId_) {
        notifyFrameChanged();
    }
}

void TimelineWidget::finishEdit() {
    if (!held_) {
        return;
    }
    heldTimer_->stop();
    const HeldEdit edit = std::move(*held_);
    held_.reset();
    history_.recordClips(edit.clips, {edit.label, edit.goesOn, QDateTime::currentMSecsSinceEpoch(), -1});
}

void TimelineWidget::endEdit() {
    if (held_) {
        held_->goesOn = false;
        finishEdit();
    }
}

bool TimelineWidget::recordEdit(const QString& edit, bool merges, int playheadBefore) {
    finishEdit(); // a step of its own
    return history_.record(model_, mix_, {edit, merges, QDateTime::currentMSecsSinceEpoch(), playheadBefore});
}

void TimelineWidget::clearHistory() {
    held_.reset();
    history_.reset(model_, mix_);
}

void TimelineWidget::stepHistory(bool forward) {
    if (canvas_->isDragging()) {
        return; // the edit in hand comes first
    }
    stopPlayback();
    recordEdit(tr("Edit")); // the commands fit only the state they were recorded in
    const TimelineHistory::Command* command = forward ? history_.redo() : history_.undo();
    if (!command) {
        notifyStatus(forward ? tr("Nothing to redo.") : tr("Nothing to undo."));
        return;
    }
    model_.apply(command->timeline, forward);
    appendFrame_ = -1;
    if (const int playhead = forward ? command->playheadAfter : command->playheadBefore; playhead >= 0) {
        model_.setPlayheadFrame(playhead);
    }
    const QString name = command->label;
    if (command->mixAfter) {
        replaceMix(forward ? command->mixAfter : command->mixBefore);
    }
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged();
    if (edgeEffectSelectionHandler_) {
        edgeEffectSelectionHandler_(); // its length may be another one
    }
    notifyStatus((forward ? tr("Redo: %1") : tr("Undo: %1")).arg(name));
}

// --- Audio mix --------------------------------------------------------------------

void TimelineWidget::setAudioMix(const AudioMix& mix, bool edited) {
    if (mix == *mix_) {
        return;
    }
    const TimelineHistory::Mix before = std::exchange(mix_, std::make_shared<const AudioMix>(mix));
    canvas_->showMix(*mix_);
    if (edited) {
        history_.recordMix(mix_, {TimelineHistory::describe(*before, mix, model_), true,
                                  QDateTime::currentMSecsSinceEpoch()});
    }
}

void TimelineWidget::replaceMix(TimelineHistory::Mix mix) {
    mix_ = std::move(mix);
    canvas_->showMix(*mix_);
    if (mixChangedHandler_) {
        mixChangedHandler_(*mix_);
    }
}

AudioMix TimelineWidget::shiftedMix(const std::vector<TrackShift>& shifts) const {
    AudioMix mix = *mix_;
    for (const TrackShift& each : shifts) {
        if (mix.tracks().count(each.trackId) != 0) {
            AudioTrackMix strip = mix.track(each.trackId);
            strip.shiftKeys(each.shift.from, each.shift.distance);
            mix.setTrack(each.trackId, strip);
        }
    }
    return mix;
}

void TimelineWidget::dragAudioKey(int trackId, AudioTrackMix::Keys keys, int from, int to) {
    AudioMix mix = *mix_;
    AudioTrackMix strip = mix.track(trackId);
    to = std::max(0, to + snapOffset({to}));
    strip.moveKey(keys, from, to);
    mix.setTrack(trackId, strip);
    canvas_->showMix(mix);
    draggedMix_ = std::make_shared<const AudioMix>(std::move(mix));
}

// --- Drags ------------------------------------------------------------------------

bool TimelineWidget::isLinkedEditing() const {
    return linkButton_->isChecked();
}

bool TimelineWidget::isDragging() const {
    return canvas_->isDragging();
}

void TimelineWidget::beginDrag(const TimelineSnapEngine::Moving& moving, std::optional<TimelineTrackType> only,
                               const QString& name) {
    snapEngine_.collect(model_, only, moving);
    dragName_ = name;
}

int TimelineWidget::snapOffset(std::initializer_list<int> edges) {
    const TimelineSnapEngine::Snap snap =
        canvas_->isSnappingBypassed() ? TimelineSnapEngine::Snap() : snapEngine_.snap(edges, canvas_->snapView());
    canvas_->setSnapGuide(snap.frame);
    return snap.offset;
}

void TimelineWidget::confirmSnap(std::initializer_list<int> edges) {
    if (std::find(edges.begin(), edges.end(), canvas_->snapGuide()) == edges.end()) {
        canvas_->setSnapGuide(-1);
    }
}

void TimelineWidget::endDrag() {
    canvas_->setSnapGuide(-1);
    if (draggedMix_) {
        replaceMix(std::exchange(draggedMix_, nullptr));
    }
    if (recordEdit(dragName_)) {
        refreshTimeline();
        notifyFrameChanged();
        notifyProjectChanged();
    }
}

void TimelineWidget::cancelDrag() {
    if (trim_) {
        model_.applyTrim(*trim_, 0);
        canvas_->showMix(*mix_);
        endTrim();
        return;
    }
    canvas_->setSnapGuide(-1);
    draggedMix_.reset();
    canvas_->showMix(*mix_);
    finishEdit(); // of before the drag: it stays
    model_.apply(history_.pending(model_), false);
    refreshTimeline();
    notifyFrameChanged();
}

void TimelineWidget::stepFrames(int amount) {
    stopPlayback();
    setPlayheadFrame(model_.playheadFrame() + amount);
    scrubAudio();
}


void TimelineWidget::stopAndReset() {
    stopPlayback();
    setPlayheadFrame(0);
}

void TimelineWidget::setMediaImportHandler(MediaImportHandler handler) {
    mediaImportHandler_ = std::move(handler);
}

void TimelineWidget::addMediaClip(const QString& path, int trackId, int startFrame) {
    stopPlayback();
    auto media = mediaAssets_.constFind(path);
    if (media == mediaAssets_.cend() && mediaImportHandler_) {
        media = mediaAssets_.constFind(mediaImportHandler_(path)); // imported just now (file manager drop)
    }
    if (media == mediaAssets_.cend()) {
        notifyStatus(tr("This media is not available in the project bin."));
        return;
    }
    const int mediaFrames = mediaDurationFrames(*media);
    if (media->type == TimelineTrackType::Audio && mediaFrames <= 0) {
        notifyStatus(tr("Audio is still loading; try dropping it again shortly."));
        return;
    }
    const TimelineTrack* track = model_.trackById(trackId);
    const bool picture = media->type == TimelineTrackType::Video;
    const bool ontoAudio = track && track->type == TimelineTrackType::Audio;
    if (!track || (ontoAudio ? media->audioStreams == 0 : !picture)) {
        notifyStatus(tr("Drop this media onto a matching video or audio channel."));
        return;
    }
    if (track->locked) {
        notifyStatus(tr("The track is locked."));
        return;
    }

    // A drop onto an existing clip places the new one right after it.
    startFrame = freeStartFrame(trackId, startFrame, mediaFrames);
    if (startFrame < 0) {
        notifyStatus(tr("The target channel is occupied at that time."));
        return;
    }

    // Picture and sound go to the tracks of one number: the one it was
    // dropped on, and its partner or the next free one below that.
    const int position = model_.trackPosition(trackId);
    const auto partner = [&](TimelineTrackType type) {
        return TrackPairingResolver(model_.lanes()).resolve(type, position, 1, startFrame, startFrame + mediaFrames).front();
    };
    const std::optional<SourceRange> found = sourceOf(path);
    if (!found) {
        notifyStatus(tr("The length of this media is unknown."));
        return;
    }
    const SourceRange& source = *found;
    const SourcePatch patch{ontoAudio && picture ? partner(TimelineTrackType::Video) : position,
                            ontoAudio || !source.audio ? position : partner(TimelineTrackType::Audio)};
    const std::size_t tracksBefore = model_.tracks().size();
    if (model_.placeSource(SourceEdit::Overwrite, source, patch, startFrame).problem != EditProblem::None) {
        notifyStatus(tr("The target channel is occupied at that time."));
        return;
    }
    const std::size_t made = model_.tracks().size() - tracksBefore;
    refreshTimeline();
    setPlayheadFrame(startFrame, trackId);
    notifyProjectChanged(tr("Add Clip"));
    const QString name = QString::fromStdString(model_.trackById(trackId)->name);
    notifyStatus(made > 0 ? tr("Clip added to %1; %n track(s) made for it.", nullptr, static_cast<int>(made)).arg(name)
                 : picture && source.audio ? tr("Video and audio clips added to separate channels.")
                                           : tr("Clip added to %1.").arg(name));
}

void TimelineWidget::setPlayheadFrame(int frame, int trackId) {
    const int previousFrame = model_.playheadFrame();
    appendFrame_ = -1;
    const TimelineClip* previousSelection = model_.selectedClip();
    const int previousSelectionId = previousSelection ? previousSelection->id : -1;
    model_.setPlayheadFrame(frame);
    if (trackId >= 0) {
        model_.selectClipAtFrame(model_.playheadFrame(), trackId);
    } else if (model_.selection().size() <= 1) { // several were chosen by hand: they stay
        const TimelineClip* clip = model_.clipAtFrame(model_.playheadFrame());
        if (clip) {
            model_.selectClip(clip->id);
        } else {
            model_.clearSelection();
        }
    }
    const TimelineClip* selection = model_.selectedClip();
    const int selectionId = selection ? selection->id : -1;
    canvas_->updatePlayhead(previousFrame, model_.playheadFrame(),
                            previousSelectionId != selectionId);
    if (playbackActive_) {
        followPlayhead();
    }
    updateFrameDisplay();
    updateTransportControls();
    notifyFrameChanged();
}

void TimelineWidget::refreshTimeline() {
    if (shownCaptions_ != model_.captions()) { // also by undo, ripple or another project
        shownCaptions_ = model_.captions();
        selectCaption(selectedCaption_);
    }
    canvas_->forgetOutputs();
    showTracks();
    canvas_->refresh();
    if (selectedEdgeEffect_.valid() && !edgeEffectState(selectedEdgeEffect_)) {
        selectEdgeEffect({}); // the selected fade or transition is gone
    }
    updateFrameDisplay();
    updateInOutDisplay();
    updateTransportControls();
}

void TimelineWidget::updateFrameDisplay() {
    const int frame = model_.playheadFrame();
    frameLabel_->setText(QStringLiteral("%1  |  %2  |  Frame %3 / %4")
        .arg(model_.timecode().at(frame))
        .arg(frameRateLabel(model_.frameRate()))
        .arg(frame)
        .arg(std::max(0, model_.totalFrames() - 1)));
}

void TimelineWidget::updateTransportControls() {
    const bool hasFrames = model_.totalFrames() > 0;
    playButton_->setEnabled(hasFrames);
    stopButton_->setEnabled(hasFrames);
    const TimelineClip* selected = model_.selectedClip();
    removeButton_->setEnabled(selected != nullptr);
    inButton_->setEnabled(hasFrames);
    outButton_->setEnabled(hasFrames);
}

void TimelineWidget::updateInOutDisplay() {
    inButton_->setText(tr("In: %1").arg(model_.inPointFrame()));
    outButton_->setText(tr("Out: %1").arg(model_.outPointFrame()));
}

const TimelineClip* TimelineWidget::videoClipAtFrame(int frame) const {
    return model_.shownVideoClipAt(frame);
}

bool TimelineWidget::isVideoMedia(const QString& path) const {
    const auto media = mediaAssets_.constFind(path);
    return media != mediaAssets_.cend() && media->image.isNull();
}

TimelineWidget::UpcomingVideo TimelineWidget::upcomingVideo(int withinFrames) const {
    UpcomingVideo upcoming;
    const int playhead = model_.playheadFrame();
    // The next cut: the shown clip ends, or one starts on a track above it (in
    // a gap: on any).
    const TimelineLanes& lanes = model_.lanes();
    const TimelineClip* shown = videoClipAtFrame(playhead);
    const int current = shown ? lanes.slotAt(*lanes.laneOf(shown->trackId), playhead) : -1;
    int cut = current < 0 ? -1 : lanes.end(current);
    for (int index = 0; index < lanes.videoLaneCount(); ++index) {
        const TimelineLanes::Lane& lane = lanes.lanes()[static_cast<std::size_t>(index)];
        if (current >= lane.begin() && current < lane.end()) {
            break;
        }
        for (int slot = lanes.firstStartingAt(lane, playhead + 1);
             (lane.flags & TimelineLanes::Hidden) == 0 && slot < lane.end() && (cut < 0 || lanes.start(slot) < cut); ++slot) {
            if ((lanes.flags(slot) & TimelineLanes::Disabled) == 0) {
                cut = lanes.start(slot);
                break;
            }
        }
    }
    const int byKeys = model_.nextShownByKeys(playhead, cut < 0 ? playhead + withinFrames : std::min(cut - 1, playhead + withinFrames));
    if (byKeys > 0) {
        cut = byKeys;
    }
    if (cut < 0 || cut - playhead > withinFrames) {
        return upcoming;
    }
    const TimelineClip* next = videoClipAtFrame(cut);
    if (!next || next == shown) {
        return upcoming;
    }
    const QString path = QString::fromUtf8(next->sourcePath.c_str());
    if (!isVideoMedia(path)) {
        return upcoming;
    }
    if (current >= 0 && lanes.end(current) == cut) {
        // Only divided: the source runs on, and so does its decoder.
        if (shown->sourcePath == next->sourcePath && shown->sourceStartFrame + shown->durationFrames == next->sourceStartFrame &&
            shown->retime == next->retime) {
            return upcoming;
        }
    }
    upcoming.path = path;
    upcoming.request = sourceFrameRequest(*next, cut);
    upcoming.cutFrame = cut;
    return upcoming;
}

// What captions lie on where the timeline has no picture.
const QImage& TimelineWidget::captionGround() {
    if (captionGround_.size() != compositionSize_) {
        captionGround_ = QImage(compositionSize_, QImage::Format_RGBA8888_Premultiplied);
        captionGround_.fill(Qt::transparent);
    }
    return captionGround_;
}

void TimelineWidget::notifyFrameChanged() {
    const TimelineClip* videoClip = videoClipAtFrame(model_.playheadFrame());
    shownClipId_ = videoClip ? videoClip->id : -1;
    const QString path = videoClip
        ? QString::fromUtf8(videoClip->sourcePath.c_str()) : QString();
    const auto media = mediaAssets_.constFind(path);
    const bool isVideo = videoClip && isVideoMedia(path);
    const QImage image = videoClip && media != mediaAssets_.cend()
        ? media->image : videoClip || model_.layersAt(model_.playheadFrame()).caption < 0 ? QImage() : captionGround();
    if (frameChangedHandler_) {
        frameChangedHandler_(image, model_.playheadFrame(), isVideo);
    }

    if (videoPlaybackHandler_) {
        const double speed = playbackActive_ && !playbackHeld_ ? playbackSpeed_ : 0.0;
        if (isVideo) {
            videoPlaybackHandler_(path, sourceFrameRequest(*videoClip, model_.playheadFrame()), speed * videoClip->retime.factor());
        } else {
            videoPlaybackHandler_(QString(), SourceFrameRequest{}, speed); // videos may play below
        }
    }
}

void TimelineWidget::notifyAudioPlayback(bool playing) {
    if (!audioPlaybackHandler_) {
        return;
    }

    std::vector<TimelineClip> activeAudio;
    if (playing) {
        activeAudio = audioClips(true);
    }
    audioPlaybackHandler_(activeAudio, model_.playheadFrame(), playing);
}

void TimelineWidget::notifyStatus(const QString& message) {
    if (statusHandler_) {
        statusHandler_(message);
    }
}

void TimelineWidget::togglePlayback() {
    if (playbackActive_) {
        stopPlayback();
        return;
    }
    if (model_.totalFrames() > 0 && model_.playheadFrame() >= model_.totalFrames() - 1) {
        setPlayheadFrame(model_.inPointFrame());
    }
    startPlayback(1.0);
}

void TimelineWidget::shuttle(int direction) {
    const double sign = direction < 0 ? -1.0 : 1.0;
    const bool faster = playbackActive_ && playbackSpeed_ * sign > 0.0;
    startPlayback(faster ? sign * std::min(MaximumShuttleSpeed, std::abs(playbackSpeed_) * 2.0) : sign);
}

void TimelineWidget::updatePlayButton() {
    playButton_->setText(!playbackActive_ ? tr("Play")
                         : playbackSpeed_ == 1.0 ? tr("Pause")
                                                 : tr("Pause (%1×)").arg(playbackSpeed_));
}

void TimelineWidget::startPlayback(double speed) {
    const bool open = recordingTrack_ >= 0 && speed > 0.0;
    const bool atEnd = speed > 0.0 ? model_.playheadFrame() >= model_.totalFrames() - 1
                                   : model_.playheadFrame() <= 0;
    if ((!open && (model_.totalFrames() == 0 || atEnd)) || (playbackActive_ && speed == playbackSpeed_)) {
        return;
    }
    playbackSpeed_ = speed;
    if (playbackActive_) {
        // Only another speed: picture and sound go on from here.
        updatePlayButton();
        if (clockRunning_) {
            startPlaybackClock();
            notifyFrameChanged();
        }
        return;
    }
    playbackActive_ = true;
    updatePlayButton();
    playbackHeld_ = false;
    playbackWaitingForVideo_ = false;
    if (const TimelineClip* clip = videoClipAtFrame(model_.playheadFrame())) {
        playbackWaitingForVideo_ = isVideoMedia(QString::fromUtf8(clip->sourcePath.c_str())) &&
                                   static_cast<bool>(videoPlaybackHandler_);
    }
    notifyFrameChanged();
    if (playbackWaitingForVideo_) {
        notifyStatus(tr("Buffering video..."));
    }
    if (!playbackWaitingForVideo_ && !playbackTimer_->isActive()) {
        startPlaybackClock();
        playbackTimer_->start();
        notifyAudioPlayback(true);
    }
}

void TimelineWidget::setVideoPlaybackReady(bool ready) {
    if (!playbackActive_ || !playbackWaitingForVideo_) {
        return;
    }
    if (!ready) {
        stopPlayback();
        return;
    }

    playbackWaitingForVideo_ = false;
    if (playbackHeld_) {
        return; // setPlaybackHeld(false) starts the clock
    }
    startPlaybackClock();
    playbackTimer_->start();
    notifyAudioPlayback(true);
}

void TimelineWidget::setPlaybackHeld(bool held) {
    if (!playbackActive_ || held == playbackHeld_) {
        return;
    }
    playbackHeld_ = held;
    if (held) {
        playbackTimer_->stop();
        if (clockRunning_) {
            clock_->stop();
            clockRunning_ = false;
        }
        notifyAudioPlayback(false);
        notifyFrameChanged(); // the exact frame, standing still
    } else if (!playbackWaitingForVideo_) {
        startPlaybackClock();
        playbackTimer_->start();
        notifyAudioPlayback(true);
    }
}

std::vector<TimelineClip> TimelineWidget::audioClips(bool atPlayhead) const {
    const TimelineLanes& lanes = model_.lanes();
    std::vector<TimelineClip> clips;
    for (std::size_t index = static_cast<std::size_t>(lanes.videoLaneCount()); index < lanes.lanes().size(); ++index) {
        const TimelineLanes::Lane& lane = lanes.lanes()[index];
        const int at = atPlayhead ? lanes.slotAt(lane, model_.playheadFrame()) : lane.begin();
        for (int slot = at; slot >= 0 && slot < (atPlayhead ? at + 1 : lane.end()); ++slot) {
            if ((lanes.flags(slot) & TimelineLanes::Disabled) == 0) {
                clips.push_back(model_.clips()[static_cast<std::size_t>(lanes.clipIndex(slot))]);
            }
        }
    }
    return clips;
}

void TimelineWidget::prepareClock() {
    std::vector<TimelineClip> clips = audioClips(false);
    if (recordingTrack_ >= 0) { // the take replaces what lies there
        for (TimelineClip& clip : clips) {
            if (clip.trackId == recordingTrack_ && clip.endFrame() > punchFrame_) {
                clip.durationFrames = punchFrame_ - clip.startFrame;
                clip.fadeOutFrames = 0;
                clip.fadeInFrames = std::min(clip.fadeInFrames, std::max(0, clip.durationFrames));
            }
        }
        clips.erase(std::remove_if(clips.begin(), clips.end(), [](const TimelineClip& clip) { return clip.durationFrames <= 0; }),
                    clips.end());
    }
    clock_->prepare(clips);
    clock_->setFrameRate(model_.frameRate());
}

void TimelineWidget::scrubAudio() {
    if (audioScrubbing_ && !playbackActive_) {
        prepareClock();
        clock_->scrub(PlaybackClock::frameToUs(model_.playheadFrame(), model_.frameRate()));
    }
}

void TimelineWidget::startPlaybackClock() {
    if (clockRunning_) {
        // Where the sound is, not where the picture was sampled last.
        const qint64 frame = PlaybackClock::usToFrame(clock_->positionUs(), model_.frameRate());
        if (model_.playheadFrame() == lastClockFrame_ && frame < model_.totalFrames()) {
            model_.setPlayheadFrame(static_cast<int>(frame));
        }
        clock_->stop();
    }
    prepareClock();
    clock_->start(PlaybackClock::frameToUs(model_.playheadFrame(), model_.frameRate()), playbackSpeed_);
    clockRunning_ = true;
    lastClockFrame_ = model_.playheadFrame();
}

void TimelineWidget::setPlaybackClock(PlaybackClock* clock) {
    PlaybackClock* next = clock ? clock : &wallClock_;
    if (next == clock_) {
        return;
    }
    const bool restart = clockRunning_;
    if (clockRunning_) {
        clock_->stop();
        clockRunning_ = false;
    }
    clock_ = next;
    if (restart) {
        startPlaybackClock();
    }
}

bool TimelineWidget::isAudioClockMaster() const {
    return clockRunning_ && clock_->isAudioMaster();
}

bool TimelineWidget::isPlaying() const noexcept {
    return playbackActive_ && clockRunning_;
}

qint64 TimelineWidget::videoSourceClockUs() {
    if (!isPlaying()) {
        return -1;
    }
    const TimelineClip* videoClip = videoClipAtFrame(model_.playheadFrame());
    if (!videoClip) {
        return -1;
    }
    // Exact: the master position since the clip started, through its retime.
    const RationalTime sourceTime =
        videoClip->sourceTimeAt(RationalTime::fromMicroseconds(clock_->positionUs()) -
                                    model_.frameRate().timeOfFrame(videoClip->startFrame),
                                model_.frameRate());
    return std::max<qint64>(0, sourceTime.toMicroseconds());
}

void TimelineWidget::setFormatSummary(const QString& summary) {
    formatLabel_->setText(summary);
}

void TimelineWidget::stopPlayback() {
    playbackTimer_->stop();
    if (clockRunning_) {
        clock_->stop();
        clockRunning_ = false;
    }
    playbackWaitingForVideo_ = false;
    playbackHeld_ = false;
    if (playbackActive_) {
        playbackActive_ = false;
        updatePlayButton();
        notifyAudioPlayback(false);
        notifyFrameChanged();
    }
}

void TimelineWidget::advancePlayback() {
    const bool backward = playbackSpeed_ < 0.0;
    if (backward && model_.playheadFrame() <= 0) {
        stopPlayback(); // start of the timeline
        return;
    }
    const bool open = recordingTrack_ >= 0 && !backward;
    // The last frame is heard in full, unless somebody else went there.
    const bool playsLast = clockRunning_ && model_.playheadFrame() == lastClockFrame_ &&
                           PlaybackClock::usToFrame(clock_->positionUs(), model_.frameRate()) < model_.totalFrames();
    if (!open && !backward && model_.playheadFrame() >= model_.totalFrames() - 1 && !playsLast) {
        // End of the timeline: stop, playhead and view back to the start.
        stopPlayback();
        setPlayheadFrame(0);
        view_->horizontalScrollBar()->setValue(0);
        updateTransportControls();
        return;
    }
    // Re-anchor the clock if the playhead was moved externally while playing
    // (click into the ruler, frame step), so playback continues from there.
    if (!clockRunning_ || model_.playheadFrame() != lastClockFrame_) {
        startPlaybackClock();
    }
    // Clock based: frame = master position * fps. With the audio mixer the
    // position is the played sample count, so picture follows sound. If the
    // GUI thread was blocked, the playhead skips the missed frames instead of
    // falling behind.
    const qint64 reached = PlaybackClock::usToFrame(clock_->positionUs(), model_.frameRate());
    const qint64 targetFrame = open ? reached : std::min<qint64>(reached, model_.totalFrames() - 1);
    if (open) {
        model_.setOpenEnd(static_cast<int>(reached) + 1);
    }
    if (backward ? targetFrame >= model_.playheadFrame() : targetFrame <= model_.playheadFrame()) {
        return;
    }
    setPlayheadFrame(static_cast<int>(targetFrame));
    lastClockFrame_ = model_.playheadFrame();
    notifyAudioPlayback(true);
}

void TimelineWidget::toggleSnapping() {
    magnetButton_->toggle();
    notifyStatus(magnetButton_->isChecked() ? tr("Snapping on") : tr("Snapping off"));
}

void TimelineWidget::toggleCutTool() {
    if (cutTool_.isActive()) {
        selectButton_->setChecked(true);
    } else {
        cutButton_->setChecked(true);
    }
}

void TimelineWidget::cycleTrimTool() {
    constexpr int Tools = 4;
    setTrimTool(static_cast<TrimTool>(trimTool_ ? (static_cast<int>(*trimTool_) + 1) % Tools : 0));
}

void TimelineWidget::setTrimTool(std::optional<TrimTool> tool) {
    if (tool) {
        cutButton_->setChecked(false);
    }
    trimTool_ = tool;
    if (tool || !cutButton_->isChecked()) {
        const QSignalBlocker blocker(selectButton_);
        selectButton_->setChecked(!tool);
    }
    const QString names[] = {tr("Ripple"), tr("Roll"), tr("Slip"), tr("Slide")};
    trimButton_->setChecked(tool.has_value());
    trimButton_->setText(tool ? tr("Trim: %1").arg(names[static_cast<int>(*tool)]) : tr("Trim"));
    canvas_->setTrimActive(tool.has_value());
}

bool TimelineWidget::beginTrim(int clipId, bool atStart) {
    stopPlayback();
    trim_ = model_.beginTrim(*trimTool_, clipId, atStart, linkButton_->isChecked());
    if (!trim_) {
        const TimelineClip* clip = model_.clipById(clipId);
        notifyStatus(clip && model_.isTrackLocked(clip->trackId) ? tr("The track is locked.")
                                                                 : tr("Roll needs two clips side by side."));
        return false;
    }
    // What moves with the edit is no target; nor are the markers behind it.
    TimelineSnapEngine::Moving moving;
    for (const TrimSession::Change& change : trim_->changes) {
        if (change.startFactor != 0) {
            moving.starts.push_back(change.clipId);
        }
        if (change.startFactor + change.durationFactor != 0) {
            moving.ends.push_back(change.clipId);
        }
    }
    const TimelineClip* clip = model_.clipById(clipId);
    if (!trim_->followers.empty() && !trim_->head) {
        moving.markersFrom = trim_->followers.front().from;
    }
    const QString names[] = {tr("Ripple Trim"), tr("Roll Trim"), tr("Slip"), tr("Slide")};
    beginDrag(moving, trackFilter_, names[static_cast<int>(trim_->tool)]);
    // Slide: the clip; else the edit point.
    trimEdges_ = trim_->tool == TrimTool::Slide ? std::pair(clip->startFrame, clip->endFrame())
                 : atStart                      ? std::pair(clip->startFrame, clip->startFrame)
                                                : std::pair(clip->endFrame(), clip->endFrame());
    model_.selectClip(clipId);
    canvas_->update();
    previewTrim();
    return true;
}

void TimelineWidget::moveTrim(int distance) {
    if (!trim_) {
        return;
    }
    // A Slip moves no edge: nothing to snap.
    const auto [first, second] = trimEdges_;
    if (trim_->tool != TrimTool::Slip) {
        distance += snapOffset({first + distance, second + distance});
        distance = std::clamp(distance, trim_->minimum, trim_->maximum);
        confirmSnap({first + distance, second + distance});
    }
    if (std::clamp(distance, trim_->minimum, trim_->maximum) == trim_->distance) {
        return;
    }
    model_.applyTrim(*trim_, distance);
    if (trim_->tool == TrimTool::Ripple) {
        canvas_->showMix(shiftedMix(trim_->shifts()));
    }
    canvas_->refresh();
    previewTrim();
}

void TimelineWidget::previewTrim() {
    if (!trimPreviewHandler_) {
        return;
    }
    TrimPreview preview;
    preview.tool = trim_->tool;
    preview.distance = trim_->distance;
    preview.outgoing.clip = model_.clipById(trim_->outgoing);
    preview.incoming.clip = model_.clipById(trim_->incoming);
    const bool slip = trim_->tool == TrimTool::Slip;
    if (const TimelineClip* clip = preview.outgoing.clip) {
        preview.outgoing.frame = slip ? clip->startFrame : clip->endFrame() - 1;
    }
    if (const TimelineClip* clip = preview.incoming.clip) {
        preview.incoming.frame = slip ? clip->endFrame() - 1 : clip->startFrame;
    }
    trimPreviewHandler_(&preview);
}

void TimelineWidget::endTrim() {
    if (!trim_) {
        return;
    }
    const bool changed = trim_->distance != 0;
    canvas_->setSnapGuide(-1);
    if (const std::vector<TrackShift> shifts = trim_->shifts(); !shifts.empty()) {
        replaceMix(std::make_shared<const AudioMix>(shiftedMix(shifts)));
    }
    trim_.reset();
    if (trimPreviewHandler_) {
        trimPreviewHandler_(nullptr);
    }
    model_.setPlayheadFrame(model_.playheadFrame()); // the timeline may be shorter
    refreshTimeline();
    notifyFrameChanged();
    if (changed) {
        notifyProjectChanged(dragName_);
    }
}

std::optional<TimelineWidget::MediaInfo> TimelineWidget::mediaInfo(const QString& path) const {
    const auto media = mediaAssets_.constFind(path);
    if (media == mediaAssets_.cend()) {
        return std::nullopt;
    }
    const bool video = media->type == TimelineTrackType::Video;
    return MediaInfo{media->sourceRate, media->sourceFrameCount, video, media->audioStreams > 0, media->image};
}

bool TimelineWidget::placeSource(SourceEdit edit, const SourceSelection& selection) {
    const auto media = mediaAssets_.constFind(QString::fromStdString(selection.path));
    if (media == mediaAssets_.cend()) {
        return false;
    }
    const FrameRate& rate = model_.frameRate();
    SourceRange source;
    source.path = selection.path;
    source.rate = media->sourceRate;
    source.frameCount = media->sourceFrameCount;
    source.video = selection.video && media->type == TimelineTrackType::Video;
    source.audio = selection.audio && media->audioStreams > 0;
    source.audioStreams = media->audioStreams;
    const int available = media->sourceRate.isValid() && media->sourceFrameCount > 0
        ? mediaDurationFrames(*media) : std::numeric_limits<int>::max() / 4;
    source.start = std::clamp(static_cast<int>(rate.nearestFrame(selection.in)), 0, available - 1);
    source.duration = std::clamp(static_cast<int>(rate.nearestFrame(selection.out)) - source.start, 1, available - source.start);
    source.playhead = std::clamp(static_cast<int>(rate.nearestFrame(selection.playhead)), 0, available - 1);
    if (!source.rate.isValid()) {
        source.start = 0; // a still has no time axis
    }

    stopPlayback();
    const int playheadBefore = model_.playheadFrame();
    const bool append = edit != SourceEdit::Replace && appendFrame_ == model_.totalFrames() &&
                        model_.playheadFrame() == appendFrame_ - 1;
    const EditResult result = model_.placeSource(edit, source, sourcePatch(),
                                                 append ? appendFrame_ : model_.playheadFrame());
    switch (result.problem) {
    case EditProblem::None: break;
    case EditProblem::TrackLocked: notifyStatus(tr("The target track is locked.")); return false;
    case EditProblem::NothingToPlace: notifyStatus(tr("Choose video or audio of the source.")); return false;
    case EditProblem::NoClip: notifyStatus(tr("There is no clip under the playhead on the target track.")); return false;
    case EditProblem::SourceTooShort: notifyStatus(tr("The source is too short to replace this clip.")); return false;
    }
    shiftMix(result.shift);
    if (edit != SourceEdit::Replace) {
        setPlayheadFrame(result.endFrame);
        appendFrame_ = result.endFrame == model_.totalFrames() ? result.endFrame : -1;
    }
    model_.selectClip(result.clipId);
    refreshTimeline();
    notifyFrameChanged();
    const QString names[] = {tr("Insert"), tr("Overwrite"), tr("Replace")};
    notifyProjectChanged(names[static_cast<int>(edit)], false, playheadBefore);
    return true;
}

void TimelineWidget::setCutToolActive(bool active) {
    cutTool_.setActive(active);
    canvas_->setCutToolActive(active, cutTool_.cursor());
    cutButton_->setToolTip(active
        ? tr("Cut tool active: click a clip to split it; select another tool to exit")
        : tr("Cut tool: click to activate"));
}

void TimelineWidget::cutAtFrame(int frame, int trackId) {
    const TimelineClip* clip = model_.clipAtFrame(frame, trackId);
    if (!cutTool_.isActive() || !clip ||
        frame <= clip->startFrame || frame >= clip->endFrame()) {
        notifyStatus(tr("Place the cut tool inside a clip to split it."));
        return;
    }

    // Its picture and sounds are cut at the same frame of the source.
    std::vector<std::pair<int, int>> linked; // clip, timeline frame
    if (linkButton_->isChecked() && clip->linkGroupId > 0) {
        const int at = clip->materialFrame() + frame - clip->startFrame;
        for (const int id : model_.linkedClipsAt(clip->id, at)) {
            const TimelineClip* other = model_.clipById(id);
            linked.emplace_back(id, other->startFrame + at - other->materialFrame());
        }
    }

    stopPlayback();
    if (cutTool_.cut(model_, frame, trackId) < 0) {
        notifyStatus(model_.isTrackLocked(trackId) ? tr("The track is locked.")
                                                   : tr("Place the cut tool inside a clip to split it."));
        return;
    }
    for (const auto& [id, at] : linked) {
        const TimelineClip* other = model_.clipById(id);
        if (at > other->startFrame && at < other->endFrame()) {
            model_.selectClip(id);
            if (model_.splitSelectedAt(at) < 0) {
                notifyStatus(tr("Could not split the linked audio/video clip."));
            }
        }
    }
    setPlayheadFrame(frame, trackId);
    notifyProjectChanged(tr("Cut Clip"));
}

void TimelineWidget::trimClipLeft(int clipId, int frame) {
    stopPlayback();
    const TimelineClip* clip = model_.clipById(clipId);
    if (!clip) {
        return;
    }
    int snappedFrame = frame + snapOffset({frame});
    const auto media = mediaAssets_.constFind(
        QString::fromUtf8(clip->sourcePath.c_str()));
    if (media != mediaAssets_.cend() && media->sourceFrameCount > 0) {
        snappedFrame = std::max(
            snappedFrame, clip->startFrame - clip->sourceStartFrame);
    }
    const bool trimmed = linkButton_->isChecked() && clip->linkGroupId > 0
        ? model_.trimLinkedLeft(clipId, snappedFrame)
        : model_.trimLeft(clipId, snappedFrame);
    if (trimmed) {
        canvas_->refresh(); // the tail after the last clip follows the new length
        updateFrameDisplay();
        updateTransportControls();
    }
    confirmSnap({model_.clipById(clipId)->startFrame});
}

void TimelineWidget::trimClipRight(int clipId, int frame) {
    stopPlayback();
    const TimelineClip* clip = model_.clipById(clipId);
    if (!clip) {
        return;
    }
    int snappedFrame = frame + snapOffset({frame});
    const auto media = mediaAssets_.constFind(
        QString::fromUtf8(clip->sourcePath.c_str()));
    if (media != mediaAssets_.cend() && media->sourceFrameCount > 0) {
        snappedFrame = std::min(snappedFrame - clip->startFrame, model_.availableFrames(*clip) - clip->sourceStartFrame) +
            clip->startFrame;
    }
    const bool trimmed = linkButton_->isChecked() && clip->linkGroupId > 0
        ? model_.trimLinkedRight(clipId, snappedFrame)
        : model_.trimRight(clipId, snappedFrame);
    if (trimmed) {
        canvas_->refresh(); // the tail after the last clip follows the new length
        updateFrameDisplay();
        updateTransportControls();
    }
    confirmSnap({model_.clipById(clipId)->endFrame()});
}

void TimelineWidget::moveClip(int clipId, int trackId, int startFrame, bool finished) {
    stopPlayback();
    const TimelineClip* clip = model_.clipById(clipId);
    const TimelineTrack* targetTrack = model_.trackById(trackId);
    if (!clip || !targetTrack) {
        return;
    }
    if (grabbed_.several) {
        moveGrabbed(*clip, *targetTrack, startFrame, finished);
        return;
    }

    const QString path = QString::fromUtf8(clip->sourcePath.c_str());
    const auto media = mediaAssets_.constFind(path);
    const bool trackCompatible = media != mediaAssets_.cend() &&
        (media->type == targetTrack->type ||
         (media->type == TimelineTrackType::Video && media->audioStreams > 0 &&
          targetTrack->type == TimelineTrackType::Audio));
    if (!trackCompatible) {
        if (finished) {
            notifyStatus(tr("Move canceled: media must stay on a matching channel."));
        }
        return;
    }

    const int snappedStartFrame =
        std::max(0, startFrame + snapOffset({startFrame, startFrame + clip->durationFrames}));
    confirmSnap({snappedStartFrame, snappedStartFrame + clip->durationFrames});
    const bool linked = linkButton_->isChecked() && clip->linkGroupId > 0;
    const int previousTotalFrames = model_.totalFrames();
    const bool moved = linked
        ? model_.moveLinkedClip(clipId, trackId, snappedStartFrame)
        : model_.moveClip(clipId, trackId, snappedStartFrame);
    if (!moved) {
        canvas_->setSnapGuide(-1);
        if (finished) {
            notifyStatus(linked
                ? tr("Move canceled: the linked segment is missing or its channel range is occupied.")
                : tr("Move canceled: that channel range is occupied."));
        }
        return;
    }
    if (model_.totalFrames() != previousTotalFrames) {
        refreshTimeline();
    } else {
        canvas_->update();
        updateFrameDisplay();
        updateTransportControls();
    }
}

void TimelineWidget::setZoom(double pixelsPerFrame) { canvas_->setZoom(pixelsPerFrame); }

void TimelineWidget::setInPoint() {
    model_.setInPointFrame(model_.playheadFrame());
    refreshTimeline();
    notifyProjectChanged(tr("Mark In"));
}

void TimelineWidget::setOutPoint() {
    model_.setOutPointFrame(model_.playheadFrame() + 1);
    refreshTimeline();
    notifyProjectChanged(tr("Mark Out"));
}

bool TimelineWidget::isComposition(const std::string& sourcePath) {
    return isCompositionSource(sourcePath);
}

QString TimelineWidget::sourceName(const std::string& sourcePath) {
    return isComposition(sourcePath) ? tr("Composition")
                                     : MediaAddress::displayName(QString::fromUtf8(sourcePath.c_str()));
}

QString TimelineWidget::clipName(const TimelineClip& clip) {
    if (clip.effects && isComposition(clip.sourcePath)) {
        for (const EffectInstance& node : clip.effects->instances()) {
            const QString words = TextValues::isTitle(node.effectId) ? node.text.simplified() : QString();
            if (!words.isEmpty()) {
                return words;
            }
        }
    }
    return sourceName(clip.sourcePath);
}

void TimelineWidget::registerCompositionOfClips() {
    // They are no Media Bin items: their picture comes from here.
    if (std::any_of(model_.clips().cbegin(), model_.clips().cend(),
                    [](const TimelineClip& clip) { return isComposition(clip.sourcePath); })) {
        registerComposition();
    }
}

void TimelineWidget::registerComposition() {
    // One transparent picture for every composition clip (implicitly
    // shared); its size is the canvas the clip's graph works in.
    QImage picture(compositionSize_, QImage::Format_RGBA8888_Premultiplied);
    picture.fill(Qt::transparent);
    registerImageMedia(QLatin1String(CompositionSource), picture);
}

void TimelineWidget::setCompositionSize(const QSize& size) {
    if (size.isEmpty() || size == compositionSize_) {
        return;
    }
    compositionSize_ = size;
    model_.setCanvas(size);
    if (mediaAssets_.contains(QLatin1String(CompositionSource))) {
        registerComposition();
        notifyFrameChanged();
    }
}

void TimelineWidget::dropTemplate(int trackId, int frame, const QString& preset) {
    const std::vector<StackTemplates::Entry>& all = StackTemplates::all();
    const auto entry = std::find_if(all.begin(), all.end(), [&preset](const StackTemplates::Entry& each) { return each.id == preset; });
    const TimelineTrack* track = model_.trackById(trackId);
    const TimelineClip* clip = track && track->type == TimelineTrackType::Video ? model_.clipAtFrame(frame, trackId) : nullptr;
    if (entry == all.end() || !clip) {
        if (entry != all.end() && entry->look) {
            notifyStatus(tr("\"%1\" changes a picture: drop it onto a clip.").arg(entry->name));
            return;
        }
        addCompositionClip(trackId, frame, preset);
        return;
    }
    stopPlayback();
    const int id = clip->id;
    const EffectStack before = clip->effects ? *clip->effects : EffectStack();
    const int playhead = std::clamp(model_.playheadFrame(), clip->startFrame, clip->endFrame() - 1);
    model_.setClipEffects(id, std::make_shared<const EffectStack>(StackTemplates::applied(before, preset, compositionSize_, frameRate(), clip->sourceStartFrame)));
    model_.selectClip(id);
    notifyProjectChanged(tr("Add Template"));
    setPlayheadFrame(playhead, trackId);
    refreshTimeline();
    notifyFrameChanged();
    notifyStatus(tr("\"%1\" added to the clip: its nodes are on the Effects page.").arg(entry->name));
}

int TimelineWidget::addCompositionClip(int trackId, int startFrame, const QString& title) {
    stopPlayback();
    const TimelineTrack* track = model_.trackById(trackId);
    if (!track || track->type != TimelineTrackType::Video) {
        notifyStatus(tr("Drop the composition onto a video channel."));
        return -1;
    }
    const int frames = model_.defaultClipDuration();
    startFrame = freeStartFrame(trackId, startFrame, frames);
    if (startFrame < 0) {
        notifyStatus(tr("The target channel is occupied at that time."));
        return -1;
    }
    registerComposition();
    const int clipId = model_.addClip(CompositionSource, trackId, startFrame, frames);
    if (clipId < 0) {
        notifyStatus(tr("The target channel is occupied at that time."));
        return -1;
    }
    if (!title.isEmpty()) {
        model_.setClipEffects(clipId, std::make_shared<const EffectStack>(StackTemplates::stack(title, compositionSize_, frameRate())));
    }
    model_.selectClip(clipId);
    setPlayheadFrame(startFrame, trackId);
    notifyProjectChanged(title.isEmpty() ? tr("Add Composition") : tr("Add Title"));
    notifyStatus(!title.isEmpty() ? tr("Title added to %1: edit it in the inspector.").arg(QString::fromStdString(track->name))
                                  : tr("Composition added to %1: open it to build its node graph.")
                     .arg(QString::fromStdString(track->name)));
    return clipId;
}
