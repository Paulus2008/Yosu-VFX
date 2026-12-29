// TimelineModel: the selection and what is done to all of its clips.

#include "TimelineModelEdit.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace {

bool contains(const std::vector<int>& sorted, int id) noexcept {
    return std::binary_search(sorted.begin(), sorted.end(), id);
}

} // namespace

void TimelineModel::selectOnly(int id) noexcept {
    selectedClipId_ = id;
    selection_.clear();
    if (id >= 0) {
        selection_.push_back(id);
    }
}

void TimelineModel::settleSelection() noexcept {
    if (selection_.empty()) {
        return;
    }
    selection_.erase(std::remove_if(selection_.begin(), selection_.end(), [this](int id) { return !clipById(id); }),
                     selection_.end());
    if (!contains(selection_, selectedClipId_)) {
        selectedClipId_ = selection_.empty() ? -1 : selection_.front();
    }
}

bool TimelineModel::selectClip(int id) noexcept {
    if (!clipById(id)) {
        return false;
    }
    selectOnly(id);
    return true;
}

void TimelineModel::clearSelection() noexcept {
    selectOnly(-1);
}

bool TimelineModel::isSelected(int id) const noexcept {
    return contains(selection_, id);
}

void TimelineModel::setSelection(std::vector<int> ids, int primary) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    selection_ = std::move(ids);
    selectedClipId_ = contains(selection_, primary) ? primary : selectedClipId_;
    settleSelection();
}

void TimelineModel::toggleSelected(int id) {
    std::vector<int> ids = selection_;
    if (const auto place = std::lower_bound(ids.begin(), ids.end(), id); place != ids.end() && *place == id) {
        ids.erase(place);
        setSelection(std::move(ids));
    } else {
        ids.insert(place, id);
        setSelection(std::move(ids), id);
    }
}

std::vector<int> TimelineModel::clipsWithin(int from, int to, const std::vector<int>& trackIds) const {
    std::vector<int> ids;
    const TimelineLanes& hot = lanes();
    for (const int trackId : trackIds) {
        if (const TimelineLanes::Lane* lane = hot.laneOf(trackId)) {
            for (int slot = hot.firstEndingAfter(*lane, from); slot < lane->end() && hot.start(slot) < to; ++slot) {
                ids.push_back(clipOfSlot(slot)->id);
            }
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::vector<int> TimelineModel::withLinked(const std::vector<int>& ids) const {
    // Every linked clip of the timeline, by group: one pass, then a look at
    // the few of each group.
    struct Linked {
        int group;
        int clip; // index in clips_
        bool operator<(const Linked& other) const noexcept { return group < other.group; }
    };
    std::vector<int> result = ids;
    const TimelineLanes& hot = lanes();
    std::vector<int> groups;
    for (const int id : ids) {
        if (const TimelineClip* clip = clipById(id); clip && clip->linkGroupId > 0) {
            groups.push_back(clip->linkGroupId);
        }
    }
    if (groups.empty()) {
        return result;
    }
    std::sort(groups.begin(), groups.end());
    std::vector<Linked> linked;
    for (int slot = 0; slot < hot.slotCount(); ++slot) {
        if (hot.link(slot) > 0 && contains(groups, hot.link(slot))) {
            linked.push_back({hot.link(slot), hot.clipIndex(slot)});
        }
    }
    std::sort(linked.begin(), linked.end());
    for (const int id : ids) {
        const TimelineClip* clip = clipById(id);
        if (!clip || clip->linkGroupId <= 0) {
            continue;
        }
        const auto [first, last] = std::equal_range(linked.begin(), linked.end(), Linked{clip->linkGroupId, 0});
        for (auto each = first; each != last; ++each) {
            const TimelineClip& other = clips_[static_cast<std::size_t>(each->clip)];
            if (other.trackId != clip->trackId && other.sharesMaterial(*clip) &&
                other.materialFrame() < clip->materialFrame() + clip->durationFrames &&
                clip->materialFrame() < other.materialFrame() + other.durationFrames) {
                result.push_back(other.id);
            }
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

bool TimelineModel::canMoveClips(const std::vector<int>& ids, const ClipsMove& move) const {
    const TimelineLanes& hot = lanes();
    // Clips of one track stay together, so two of them never meet: only what
    // stays can be in the way.
    for (const int id : ids) {
        const TimelineClip* clip = clipById(id);
        const TimelineTrack* track = clip ? trackById(clip->trackId) : nullptr;
        if (!track || track->locked) {
            return false;
        }
        if (track->type == move.type && move.trackSteps != 0) {
            track = trackAt(track->type, trackPosition(track->id) + move.trackSteps);
        }
        const long long start = static_cast<long long>(clip->startFrame) + move.distance;
        const long long end = start + clip->durationFrames;
        const TimelineLanes::Lane* lane = track ? hot.laneOf(track->id) : nullptr;
        if (!lane || track->locked || start < 0 || end > std::numeric_limits<int>::max()) {
            return false;
        }
        for (int slot = hot.firstEndingAfter(*lane, static_cast<int>(start)); slot < lane->end() && hot.start(slot) < end; ++slot) {
            if (!contains(ids, clipOfSlot(slot)->id)) {
                return false;
            }
        }
    }
    return !ids.empty();
}

bool TimelineModel::packClips(const std::vector<int>& ids) {
    struct Piece {
        const TimelineClip* clip;
        int start; // new
    };
    std::vector<Piece> pieces;
    pieces.reserve(ids.size());
    for (const int id : ids) {
        const TimelineClip* clip = clipById(id);
        if (!clip || isTrackLocked(clip->trackId)) {
            return false;
        }
        pieces.push_back({clip, clip->startFrame});
    }
    if (pieces.empty()) {
        return false;
    }
    std::sort(pieces.begin(), pieces.end(), [this](const Piece& a, const Piece& b) {
        return std::tuple(a.clip->startFrame, !isVideoClip(*a.clip), a.clip->id) < std::tuple(b.clip->startFrame, !isVideoClip(*b.clip), b.clip->id);
    });
    // Linked clips that overlap are one unit. Its first clip decides the
    // place; what is linked to that lies close behind it in this order.
    std::vector<bool> placed(pieces.size(), false);
    long long at = pieces.front().clip->startFrame;
    for (std::size_t first = 0; first < pieces.size(); ++first) {
        if (placed[first]) {
            continue;
        }
        const TimelineClip& head = *pieces[first].clip;
        const long long distance = at - head.startFrame;
        long long end = head.endFrame();
        for (std::size_t each = first; each < pieces.size() && pieces[each].clip->startFrame < end; ++each) {
            const TimelineClip& clip = *pieces[each].clip;
            if (each == first || (!placed[each] && head.linkGroupId > 0 && clip.linkGroupId == head.linkGroupId && clip.sharesMaterial(head))) {
                placed[each] = true;
                end = std::max<long long>(end, clip.endFrame());
                pieces[each].start = static_cast<int>(clip.startFrame + distance);
            }
        }
        at = end + distance;
        if (at > std::numeric_limits<int>::max()) {
            return false;
        }
    }
    const TimelineLanes& hot = lanes();
    for (const Piece& piece : pieces) {
        const TimelineLanes::Lane& lane = *hot.laneOf(piece.clip->trackId);
        const int end = piece.start + piece.clip->durationFrames;
        for (int slot = hot.firstEndingAfter(lane, piece.start); slot < lane.end() && hot.start(slot) < end; ++slot) {
            if (!contains(ids, clipOfSlot(slot)->id)) {
                return false;
            }
        }
    }
    const Edit edit(*this);
    for (const Piece& piece : pieces) {
        clips_[static_cast<std::size_t>(piece.clip - clips_.data())].startFrame = piece.start;
    }
    return true;
}

bool TimelineModel::moveClips(const std::vector<int>& ids, const ClipsMove& move) {
    if (!canMoveClips(ids, move)) {
        return false;
    }
    if (move.distance == 0 && move.trackSteps == 0) {
        return true;
    }
    // Asked before the edit, while the lanes hold.
    struct Goal {
        std::size_t clip;
        int trackId;
    };
    std::vector<Goal> goals;
    goals.reserve(ids.size());
    for (const int id : ids) {
        const TimelineClip* clip = clipById(id);
        const bool steps = trackById(clip->trackId)->type == move.type;
        goals.push_back({static_cast<std::size_t>(clip - clips_.data()),
                         steps ? trackAt(move.type, trackPosition(clip->trackId) + move.trackSteps)->id : clip->trackId});
    }
    const Edit edit(*this);
    for (const Goal& goal : goals) {
        clips_[goal.clip].trackId = goal.trackId;
        clips_[goal.clip].startFrame += move.distance;
    }
    return true;
}

bool TimelineModel::removeSelection() {
    std::vector<int> gone;
    for (const int id : selection_) {
        if (const TimelineClip* clip = clipById(id); clip && !isTrackLocked(clip->trackId)) {
            gone.push_back(id);
        }
    }
    if (gone.empty()) {
        return false;
    }
    const Edit edit(*this);
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(),
                                [&gone](const TimelineClip& clip) { return contains(gone, clip.id); }),
                 clips_.end());
    settleSelection();
    setPlayheadFrame(playheadFrame_);
    return true;
}
