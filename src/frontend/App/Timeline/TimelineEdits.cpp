#include "TimelineEdits.h"

#include "TimelineModel.h"
#include "TimelineModelEdit.h"
#include "TrackPairing.h"

#include <algorithm>
#include <limits>

namespace {

constexpr int Unlimited = std::numeric_limits<int>::max() / 4;

// Narrows the session's limits so that base + factor * distance stays in
// [lowest, highest]. The present state is always allowed.
void limit(TrimSession& session, int base, int factor, int lowest, int highest) {
    if (factor == 0) {
        return;
    }
    int from = lowest - base;
    int to = highest - base;
    if (factor < 0) {
        std::swap(from, to);
        from = -from;
        to = -to;
    }
    session.minimum = std::max(session.minimum, std::min(0, from));
    session.maximum = std::min(session.maximum, std::max(0, to));
}

// Collects the changes of one trim.
class TrimBuilder {
public:
    TrimBuilder(const TimelineModel& model, TrimTool tool) : model_(model) {
        session_.tool = tool;
        session_.minimum = -Unlimited;
        session_.maximum = Unlimited;
    }

    void change(const TimelineClip& clip, int startFactor, int durationFactor, int sourceFactor) {
        TrimSession::Change change;
        change.index = static_cast<std::size_t>(&clip - model_.clips().data());
        change.clipId = clip.id;
        change.start = clip.startFrame;
        change.duration = clip.durationFrames;
        change.sourceStart = clip.sourceStartFrame;
        change.startFactor = static_cast<std::int8_t>(startFactor);
        change.durationFactor = static_cast<std::int8_t>(durationFactor);
        change.sourceFactor = static_cast<std::int8_t>(sourceFactor);
        limit(session_, clip.startFrame, startFactor, 0, Unlimited);
        limit(session_, clip.durationFrames, durationFactor, 1, Unlimited);
        limit(session_, clip.sourceStartFrame, sourceFactor, 0, Unlimited);
        limit(session_, clip.sourceStartFrame + clip.durationFrames, sourceFactor + durationFactor, 0,
              model_.availableFrames(clip));
        session_.changes.push_back(change);
    }

    bool changes(const TimelineClip& clip) const {
        return std::any_of(session_.changes.cbegin(), session_.changes.cend(),
                           [&](const TrimSession::Change& change) { return change.clipId == clip.id; });
    }

    // Everything from `frame` on moves with the edit, on every unlocked
    // track; it never runs into a clip that stays.
    void moveFollowers(int frame, int factor) {
        const std::size_t trimmed = session_.changes.size();
        const TimelineLanes& lanes = model_.lanes();
        for (const TimelineLanes::Lane& lane : lanes.lanes()) {
            const int first = lanes.firstStartingAt(lane, frame);
            if ((lane.flags & TimelineLanes::Locked) != 0 || first == lane.end()) {
                continue;
            }
            for (int slot = first; slot < lane.end(); ++slot) {
                change(model_.clips()[static_cast<std::size_t>(lanes.clipIndex(slot))], factor, 0, 0);
            }
            // Behind a trimmed clip the distance stays the same.
            const bool endMoves = std::any_of(
                session_.changes.cbegin(), session_.changes.cbegin() + static_cast<std::ptrdiff_t>(trimmed),
                [&](const TrimSession::Change& change) { return model_.clips()[change.index].trackId == lane.trackId; });
            if (!endMoves) {
                limit(session_, lanes.start(first), factor, first > lane.begin() ? lanes.end(first - 1) : 0, Unlimited);
                session_.followers.push_back({lane.trackId, lanes.start(first), false});
            }
        }
    }

    // The clip moves and its neighbours fill in; a gap beside it is used up.
    void slide(const TimelineClip& clip) {
        change(clip, 1, 0, 0);
        const TimelineClip* previous = model_.previousAdjacentClip(clip);
        const TimelineClip* next = model_.nextAdjacentClip(clip);
        const TimelineLanes& lanes = model_.lanes();
        const TimelineLanes::Lane& lane = *lanes.laneOf(clip.trackId);
        const int slot = lanes.firstStartingAt(lane, clip.startFrame);
        if (previous) {
            change(*previous, 0, 1, 0);
        } else {
            limit(session_, clip.startFrame, 1, slot > lane.begin() ? lanes.end(slot - 1) : 0, Unlimited);
        }
        if (next) {
            change(*next, 1, -1, 1);
        } else {
            limit(session_, clip.endFrame(), 1, 0, slot + 1 < lane.end() ? lanes.start(slot + 1) : Unlimited);
        }
    }

    // The clip a Ripple trims: from its edit point on the time moves.
    void ripple(const TimelineClip& clip, bool head) {
        session_.head = head;
        session_.followers.push_back({clip.trackId, head ? clip.startFrame : clip.endFrame(), true});
        change(clip, 0, head ? -1 : 1, head ? 1 : 0);
    }

    TrimSession take(const TimelineClip* outgoing, const TimelineClip* incoming) {
        session_.outgoing = outgoing ? outgoing->id : -1;
        session_.incoming = incoming ? incoming->id : -1;
        if (session_.tool == TrimTool::Ripple) {
            session_.captions = model_.captions();
            session_.markerFrames.reserve(model_.markers().size());
            for (const ClipMarker& marker : model_.markers()) {
                session_.markerFrames.push_back(marker.sourceFrame);
            }
        }
        return std::move(session_);
    }

private:
    const TimelineModel& model_;
    TrimSession session_;
};

} // namespace

// --- Trims ----------------------------------------------------------------------

std::vector<const TimelineClip*> TimelineModel::linkedPeers(const TimelineClip& clip, bool samePlace) const {
    std::vector<const TimelineClip*> peers;
    if (clip.linkGroupId <= 0) {
        return peers;
    }
    const TimelineLanes& hot = lanes();
    for (int slot = 0; slot < hot.slotCount(); ++slot) {
        if (hot.link(slot) != clip.linkGroupId || (hot.flags(slot) & TimelineLanes::Locked) != 0) {
            continue;
        }
        const TimelineClip& other = *clipOfSlot(slot);
        if (other.trackId != clip.trackId && other.sharesMaterial(clip) &&
            (!samePlace || other.startFrame == clip.startFrame) && other.durationFrames == clip.durationFrames &&
            other.materialFrame() == clip.materialFrame()) {
            peers.push_back(&other);
        }
    }
    return peers;
}

std::optional<TrimSession> TimelineModel::beginTrim(TrimTool tool, int clipId, bool atStart, bool linked) const {
    const TimelineClip* clip = clipById(clipId);
    if (!clip || isTrackLocked(clip->trackId)) {
        return std::nullopt;
    }
    const TimelineClip* previous = previousAdjacentClip(*clip);
    const TimelineClip* next = nextAdjacentClip(*clip);
    std::vector<const TimelineClip*> trimmed{clip};
    if (linked) {
        const std::vector<const TimelineClip*> peers = linkedPeers(*clip);
        trimmed.insert(trimmed.end(), peers.cbegin(), peers.cend());
    }

    TrimBuilder builder(*this, tool);
    switch (tool) {
    case TrimTool::Ripple:
        for (const TimelineClip* target : trimmed) {
            // At the start the clip stays where it is and loses its first
            // frames: what follows comes closer.
            builder.ripple(*target, atStart);
        }
        builder.moveFollowers(clip->endFrame(), atStart ? -1 : 1);
        return atStart ? builder.take(previous, clip) : builder.take(clip, next);
    case TrimTool::Roll: {
        if (!(atStart ? previous : next)) {
            return std::nullopt; // no cut between two clips
        }
        for (const TimelineClip* target : trimmed) {
            const TimelineClip* left = atStart ? previousAdjacentClip(*target) : target;
            const TimelineClip* right = atStart ? target : nextAdjacentClip(*target);
            if (left && right) {
                builder.change(*left, 0, 1, 0);
                builder.change(*right, 1, -1, 1);
            }
        }
        return atStart ? builder.take(previous, clip) : builder.take(clip, next);
    }
    case TrimTool::Slip:
        for (const TimelineClip* target : trimmed) {
            builder.change(*target, 0, 0, -1); // the picture follows the pointer
        }
        return builder.take(clip, clip);
    case TrimTool::Slide:
        for (const TimelineClip* target : trimmed) {
            builder.slide(*target);
        }
        return builder.take(previous, next);
    }
    return std::nullopt;
}

int TimelineModel::applyTrim(TrimSession& session, int distance) noexcept {
    const Edit edit(*this);
    session.distance = std::clamp(distance, session.minimum, session.maximum);
    for (const TrimSession::Change& change : session.changes) {
        if (change.index >= clips_.size() || clips_[change.index].id != change.clipId) {
            continue; // the clip went away meanwhile
        }
        TimelineClip& clip = clips_[change.index];
        clip.startFrame = change.start + change.startFactor * session.distance;
        clip.durationFrames = change.duration + change.durationFactor * session.distance;
        clip.sourceStartFrame = change.sourceStart + change.sourceFactor * session.distance;
    }
    if (!session.followers.empty() && session.markerFrames.size() == markers_.size()) {
        const TimeShift shift = session.shiftOf(session.followers.front());
        for (std::size_t index = 0; index < markers_.size(); ++index) {
            markers_[index].sourceFrame = shift.map(session.markerFrames[index]);
        }
    }
    if (!session.followers.empty() && session.captions) {
        moveCaptions(session.captions, session.shiftOf(session.followers.front()));
    }
    return session.distance;
}

TimeShift TrimSession::shiftOf(const Follower& follower) const noexcept {
    return {follower.from + (head && follower.trimmed ? std::max(0, distance) : 0), head ? -distance : distance};
}

std::vector<TrackShift> TrimSession::shifts() const {
    std::vector<TrackShift> result;
    if (distance != 0) {
        result.reserve(followers.size());
        for (const Follower& follower : followers) {
            result.push_back({follower.trackId, shiftOf(follower)});
        }
    }
    return result;
}

// --- Source edits -----------------------------------------------------------------

int TimelineModel::splitClip(int id, int frame) {
    TimelineClip* clip = editableClipById(id);
    if (!clip || frame <= clip->startFrame || frame >= clip->endFrame()) {
        return -1;
    }
    const Edit edit(*this);
    // Both halves keep effects, grade and markers (each shows those in its
    // range); the new cut is a hard cut, the fade out moves to the right half.
    TimelineClip right = *clip;
    right.id = nextClipId_++;
    right.startFrame = frame;
    right.durationFrames = clip->endFrame() - frame;
    right.sourceStartFrame = clip->sourceStartFrame + frame - clip->startFrame;
    right.transitionFrames = 0;
    right.fadeInFrames = 0;
    clip->fadeOutFrames = 0;
    clip->durationFrames = frame - clip->startFrame;
    const std::ptrdiff_t position = clip - clips_.data();
    const int rightId = right.id;
    clips_.insert(clips_.begin() + position + 1, std::move(right));
    return rightId;
}

void TimelineModel::clearRanges(std::vector<TrackRange> ranges) {
    const auto before = [](const TrackRange& a, const TrackRange& b) {
        return std::pair(a.trackId, a.from) < std::pair(b.trackId, b.from);
    };
    std::sort(ranges.begin(), ranges.end(), before);
    // Ranges side by side are one, else a clip below would leave empty pieces.
    std::size_t used = 0;
    for (std::size_t index = 1; index < ranges.size(); ++index) {
        if (ranges[index].trackId == ranges[used].trackId && ranges[index].from <= ranges[used].to) {
            ranges[used].to = std::max(ranges[used].to, ranges[index].to);
        } else {
            ranges[++used] = ranges[index];
        }
    }
    ranges.resize(ranges.empty() ? 0 : used + 1);

    const Edit edit(*this);
    std::vector<TimelineClip> kept;
    kept.reserve(clips_.size() + ranges.size());
    for (TimelineClip& clip : clips_) {
        // The first range that ends behind the start of the clip.
        auto range = std::upper_bound(ranges.cbegin(), ranges.cend(), TrackRange{clip.trackId, clip.startFrame, 0}, before);
        if (range != ranges.cbegin() && (range - 1)->trackId == clip.trackId && (range - 1)->to > clip.startFrame) {
            --range;
        }
        if (range == ranges.cend() || range->trackId != clip.trackId || range->from >= clip.endFrame()) {
            kept.push_back(std::move(clip));
            continue;
        }
        const int start = clip.startFrame;
        const int end = clip.endFrame();
        const int sourceStart = clip.sourceStartFrame;
        bool first = true;
        const auto keep = [&](int from, int to) {
            if (from >= to) {
                return;
            }
            TimelineClip piece = clip;
            piece.id = first ? clip.id : nextClipId_++;
            first = false;
            piece.startFrame = from;
            piece.durationFrames = to - from;
            piece.sourceStartFrame = sourceStart + from - start;
            if (from > start) {
                piece.transitionFrames = 0;
                piece.fadeInFrames = 0;
            }
            if (to < end) {
                piece.fadeOutFrames = 0;
            }
            kept.push_back(std::move(piece));
        };
        int from = start;
        for (; range != ranges.cend() && range->trackId == clip.trackId && range->from < end; ++range) {
            keep(from, range->from);
            from = range->to;
        }
        keep(from, end);
    }
    clips_ = std::move(kept);
    settleSelection();
}

void TimelineModel::openGap(int frame, int duration) {
    const Edit edit(*this);
    std::vector<int> cut;
    for (const TimelineLanes::Lane& lane : lanes().lanes()) {
        if (const int slot = lanes_.slotAt(lane, frame); slot >= 0 && lanes_.start(slot) < frame) {
            cut.push_back(clipOfSlot(slot)->id);
        }
    }
    for (const int id : cut) {
        splitClip(id, frame); // not on a locked track
    }
    for (TimelineClip& clip : clips_) {
        if (clip.startFrame >= frame && !isTrackLocked(clip.trackId)) {
            // Its old neighbour is gone: no transition from the new clip.
            clip.transitionFrames = clip.startFrame == frame ? 0 : clip.transitionFrames;
            clip.startFrame += duration;
        }
    }
    const TimeShift shift{frame, duration};
    for (ClipMarker& marker : markers_) {
        marker.sourceFrame = shift.map(marker.sourceFrame);
    }
    moveCaptions(captions_, shift);
}

EditResult TimelineModel::replaceClip(const SourceRange& source, int trackId, int frame) {
    const TimelineClip* found = clipAtFrame(frame, trackId);
    if (!found) {
        return {EditProblem::NoClip};
    }
    // Still pictures have no time axis: they fit everywhere.
    const int start = source.rate.isValid() ? source.playhead - (frame - found->startFrame) : 0;
    TimelineClip fresh;
    fresh.sourceRate = source.rate;
    fresh.sourceFrameCount = source.frameCount;
    const int available = availableFrames(fresh);
    if (start < 0 || found->durationFrames > available - start) {
        return {EditProblem::SourceTooShort};
    }
    EditResult result{EditProblem::None, found->id, found->endFrame()};
    std::vector<int> ids{found->id};
    for (const TimelineClip* peer : linkedPeers(*found)) {
        ids.push_back(peer->id);
    }
    const Edit edit(*this);
    std::vector<int> replaced;
    int stream = 0;
    for (const int id : ids) {
        TimelineClip& clip = *mutableClipById(id);
        const bool video = isVideoClip(clip);
        clip.linkGroupId = 0;
        // A part the source does not have stays as it is, on its own.
        if (video ? !source.video : !source.audio || stream >= source.audioStreams) {
            continue;
        }
        clip.sourcePath = source.path;
        clip.multicam = {};
        clip.sourceRate = source.rate;
        clip.sourceFrameCount = source.frameCount;
        clip.sourceStartFrame = start;
        clip.retime = {};
        clip.audioStream = video || source.audioStreams == 1 ? -1 : stream;
        stream += video ? 0 : 1;
        clip.markers.clear(); // they named pictures of the old source
        replaced.push_back(id);
    }
    for (std::size_t index = 1; index < replaced.size(); ++index) {
        linkClips(replaced.front(), replaced[index]);
    }
    selectOnly(result.clipId);
    return result;
}

EditResult TimelineModel::placeSource(SourceEdit edit, const SourceRange& source, const SourcePatch& patch, int frame) {
    if (source.path.empty() || source.duration < 1 || source.start < 0 || frame < 0 || !(source.video || source.audio)) {
        return {EditProblem::NothingToPlace};
    }
    const auto locked = [this](TimelineTrackType type, int position) {
        const TimelineTrack* track = trackAt(type, position);
        return track && track->locked;
    };
    if ((source.video && locked(TimelineTrackType::Video, patch.video)) ||
        (source.audio && locked(TimelineTrackType::Audio, patch.audio))) {
        return {EditProblem::TrackLocked};
    }
    if (edit == SourceEdit::Replace) {
        const TimelineTrack* track = source.video ? trackAt(TimelineTrackType::Video, patch.video)
                                                  : trackAt(TimelineTrackType::Audio, patch.audio);
        return track ? replaceClip(source, track->id, frame) : EditResult{EditProblem::NoClip};
    }

    const Edit change(*this);
    const int end = frame + source.duration;
    if (edit == SourceEdit::Insert) {
        openGap(frame, source.duration);
    }

    struct Part {
        TimelineTrackType type;
        int position;
        int stream;
    };
    std::vector<Part> parts;
    if (source.video) {
        parts.push_back({TimelineTrackType::Video, patch.video, -1});
    }
    if (source.audio) {
        const int streams = std::max(1, source.audioStreams);
        parts.push_back({TimelineTrackType::Audio, patch.audio, streams == 1 ? -1 : 0});
        // Only the patched track was named by the user: the other streams
        // take the next ones that are free there.
        const std::vector<int> further = TrackPairingResolver(lanes()).resolve(
            TimelineTrackType::Audio, patch.audio + 1, streams - 1, frame, end);
        for (int stream = 1; stream < streams; ++stream) {
            parts.push_back({TimelineTrackType::Audio, further[static_cast<std::size_t>(stream - 1)], stream});
        }
    }
    EditResult result{EditProblem::None, -1, end, {frame, edit == SourceEdit::Insert ? source.duration : 0}};
    for (const Part& part : parts) {
        ensureTracks(part.type, part.position + 1);
        const int trackId = trackAt(part.type, part.position)->id;
        if (edit == SourceEdit::Overwrite) {
            clearRanges({{trackId, frame, end}});
        }
        const int id = addClip(source.path, trackId, frame, source.duration);
        TimelineClip* clip = mutableClipById(id);
        if (!clip) {
            return {EditProblem::NothingToPlace};
        }
        clip->sourceStartFrame = source.start;
        clip->sourceRate = source.rate;
        clip->sourceFrameCount = source.frameCount;
        clip->audioStream = part.stream;
        // What follows on this track had another neighbour before.
        if (const TimelineClip* next = nextAdjacentClip(*clip)) {
            mutableClipById(next->id)->transitionFrames = 0;
        }
        if (result.clipId < 0) {
            result.clipId = id;
        } else {
            linkClips(result.clipId, id);
        }
    }
    selectOnly(result.clipId);
    return result;
}
