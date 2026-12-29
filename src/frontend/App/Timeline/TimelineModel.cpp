#include "TimelineModel.h"
#include "TimelineModelEdit.h"

#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Profiling/PerfProbe.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

LevelAutomation TimelineClip::volume() const {
    return look ? ClipLook::volumeOf(*look, static_cast<std::int64_t>(startFrame) - sourceStartFrame)
                : LevelAutomation(0.0F, 24.0F);
}

TimelineModel::TimelineModel() {
    setTracks(startingTracks());
}

TimelineModel TimelineModel::of(std::vector<TimelineClip> clips, TimelineTracks tracks, const FrameRate& rate) {
    TimelineModel model;
    model.frameRate_ = rate;
    model.setTracks(std::move(tracks));
    model.lanesOutdated_ = true;
    model.clips_ = std::move(clips);
    for (const TimelineClip& clip : model.clips_) {
        model.nextClipId_ = std::max(model.nextClipId_, clip.id + 1);
        model.nextLinkGroupId_ = std::max(model.nextLinkGroupId_, clip.linkGroupId + 1);
    }
    for (TimelineClip& clip : model.clips_) {
        clip.id = clip.id < 0 ? model.nextClipId_++ : clip.id;
    }
    return model;
}

const TimelineLanes& TimelineModel::lanes() const {
    if (lanesOutdated_) {
        const ScopedProbe probe(Probe::LaneIndex);
        lanes_.rebuild(tracks_, clips_);
        lanesOutdated_ = openEdits_ > 0;
    }
    return lanes_;
}

// --- Tracks ---------------------------------------------------------------------

TimelineTracks TimelineModel::startingTracks() {
    constexpr int PerType = 4;
    TimelineTracks tracks;
    for (int id = 1; id <= 2 * PerType; ++id) {
        TimelineTrack track;
        track.id = id;
        track.type = id <= PerType ? TimelineTrackType::Video : TimelineTrackType::Audio;
        tracks.push_back(track);
    }
    return tracks;
}

void TimelineModel::setTracks(TimelineTracks tracks) {
    const Edit edit(*this);
    tracks_ = std::move(tracks);
    for (const TimelineTrack& track : tracks_) {
        nextTrackId_ = std::max(nextTrackId_, track.id + 1);
    }
    settleTracks();
    ensureTracks(TimelineTrackType::Video, 1);
    ensureTracks(TimelineTrackType::Audio, 1);
}

void TimelineModel::settleTracks() {
    std::stable_partition(tracks_.begin(), tracks_.end(),
                          [](const TimelineTrack& track) { return track.type == TimelineTrackType::Video; });
    int position = 0;
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        position = index > 0 && tracks_[index].type == tracks_[index - 1].type ? position + 1 : 1;
        TimelineTrack& track = tracks_[index];
        track.name = !track.customName.empty() ? track.customName
                                               : (track.type == TimelineTrackType::Video ? "V" : "A") + std::to_string(position);
    }
    int counted[2] = {0, 0};
    for (const TimelineTrack& track : tracks_) {
        const bool audio = track.type == TimelineTrackType::Audio;
        const int number = ++counted[audio ? 1 : 0];
        const bool unique = std::count_if(tracks_.cbegin(), tracks_.cend(), [&track](const TimelineTrack& other) {
                                return other.id == track.id;
                            }) == 1;
        const bool named = track.customName.empty() ? track.name == (audio ? "A" : "V") + std::to_string(number)
                                                    : track.name == track.customName;
        if (track.id < 1 || track.id >= nextTrackId_ || !unique || !named || (!audio && counted[1] > 0)) {
            throw std::logic_error("The timeline tracks are out of order.");
        }
    }
}

bool TimelineModel::renameTrack(int id, const std::string& name) {
    const auto track = std::find_if(tracks_.begin(), tracks_.end(), [id](const TimelineTrack& each) { return each.id == id; });
    if (track == tracks_.end() || track->customName == name) {
        return false;
    }
    const Edit edit(*this);
    track->customName = name;
    settleTracks();
    return true;
}

const TimelineTrack* TimelineModel::trackById(int id) const noexcept {
    const auto track = std::find_if(tracks_.cbegin(), tracks_.cend(),
        [id](const TimelineTrack& candidate) { return candidate.id == id; });
    return track == tracks_.cend() ? nullptr : &*track;
}

int TimelineModel::trackCount(TimelineTrackType type) const noexcept {
    return static_cast<int>(std::count_if(tracks_.cbegin(), tracks_.cend(),
                                          [type](const TimelineTrack& track) { return track.type == type; }));
}

const TimelineTrack* TimelineModel::trackAt(TimelineTrackType type, int position) const noexcept {
    const int first = type == TimelineTrackType::Video ? 0 : trackCount(TimelineTrackType::Video);
    return position >= 0 && position < trackCount(type) ? &tracks_[static_cast<std::size_t>(first + position)]
                                                        : nullptr;
}

int TimelineModel::trackPosition(int id) const noexcept {
    const TimelineTrack* track = trackById(id);
    if (!track) {
        return -1;
    }
    const int index = static_cast<int>(track - tracks_.data());
    return track->type == TimelineTrackType::Video ? index : index - trackCount(TimelineTrackType::Video);
}

bool TimelineModel::isVideoTrack(int id) const noexcept {
    const TimelineTrack* track = trackById(id);
    return track && track->type == TimelineTrackType::Video;
}

int TimelineModel::addTrack(TimelineTrackType type, int position) {
    const Edit edit(*this);
    TimelineTrack track;
    track.id = nextTrackId_++;
    track.type = type;
    const int count = trackCount(type);
    const int first = type == TimelineTrackType::Video ? 0 : trackCount(TimelineTrackType::Video);
    tracks_.insert(tracks_.begin() + first + (position < 0 ? count : std::min(position, count)), track);
    settleTracks();
    return track.id;
}

int TimelineModel::ensureTracks(TimelineTrackType type, int count) {
    int made = 0;
    for (int missing = count - trackCount(type); missing > 0; --missing) {
        addTrack(type);
        ++made;
    }
    return made;
}

bool TimelineModel::removeTrack(int id) {
    const TimelineTrack* track = trackById(id);
    if (!track || track->locked || trackCount(track->type) == 1) {
        return false;
    }
    const Edit edit(*this);
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(),
                                [id](const TimelineClip& clip) { return clip.trackId == id; }),
                 clips_.end());
    tracks_.erase(tracks_.begin() + (track - tracks_.data()));
    settleTracks();
    settleSelection();
    setPlayheadFrame(playheadFrame_);
    return true;
}

bool TimelineModel::moveTrack(int id, int position) {
    const int from = trackPosition(id);
    if (from < 0) {
        return false;
    }
    const TimelineTrackType type = trackById(id)->type;
    const int to = std::clamp(position, 0, trackCount(type) - 1);
    if (to == from) {
        return false;
    }
    const Edit edit(*this);
    const auto first = tracks_.begin() + (type == TimelineTrackType::Video ? 0 : trackCount(TimelineTrackType::Video));
    if (from < to) {
        std::rotate(first + from, first + from + 1, first + to + 1);
    } else {
        std::rotate(first + to, first + from, first + from + 1);
    }
    settleTracks();
    return true;
}

bool TimelineModel::setTrackSwitch(int id, TrackSwitch which, bool on) noexcept {
    for (TimelineTrack& track : tracks_) {
        if (track.id == id) {
            const Edit edit(*this);
            (which == TrackSwitch::Locked ? track.locked : which == TrackSwitch::Muted ? track.muted : track.solo) = on;
            return true;
        }
    }
    return false;
}

bool TimelineModel::isTrackLocked(int trackId) const noexcept {
    const TimelineTrack* track = trackById(trackId);
    return track && track->locked;
}

// --- Clips ----------------------------------------------------------------------

int TimelineModel::addClip(std::string sourcePath, int trackId, int startFrame,
                           int durationFrames) {
    if (durationFrames == -1) {
        durationFrames = defaultClipDuration();
    }
    if (sourcePath.empty()) {
        throw std::invalid_argument("A timeline clip must have a source path.");
    }
    if (startFrame < 0 || durationFrames < 1) {
        throw std::invalid_argument("A timeline clip must be at least one frame long.");
    }
    if (!trackById(trackId) ||
        !canPlaceClip(-1, trackId, startFrame, startFrame + durationFrames)) {
        return -1;
    }

    const Edit edit(*this);
    const int id = nextClipId_++;
    clips_.push_back({id, std::move(sourcePath), trackId, startFrame, durationFrames});
    selectOnly(id);
    return id;
}

const TimelineClip* TimelineModel::clipAtFrame(int frame, int trackId) const noexcept {
    const TimelineLanes::Lane* lane = lanes().laneOf(trackId);
    return lane ? clipOfSlot(lanes_.slotAt(*lane, frame)) : nullptr;
}

const TimelineClip* TimelineModel::clipAtFrame(int frame) const noexcept {
    for (const TimelineLanes::Lane& lane : lanes().lanes()) {
        if (const int slot = lanes_.slotAt(lane, frame); slot >= 0) {
            return clipOfSlot(slot);
        }
    }
    return nullptr;
}

int TimelineModel::selectClipAtFrame(int frame, int trackId) noexcept {
    const TimelineClip* clip = clipAtFrame(frame, trackId);
    if (!clip) {
        clearSelection();
        return -1;
    }
    selectOnly(clip->id);
    return clip->id;
}

const TimelineClip* TimelineModel::clipById(int id) const noexcept {
    if (!lanesOutdated_) {
        const int index = lanes_.clipIndexOfId(id);
        return index < 0 ? nullptr : &clips_[static_cast<std::size_t>(index)];
    }
    // In the middle of an edit; mostly it is about the clip added last.
    const auto clip = std::find_if(clips_.crbegin(), clips_.crend(),
        [id](const TimelineClip& candidate) { return candidate.id == id; });
    return clip == clips_.crend() ? nullptr : &*clip;
}

const TimelineClip* TimelineModel::selectedClip() const noexcept {
    return clipById(selectedClipId_);
}

const std::vector<TimelineClip>& TimelineModel::clips() const noexcept {
    return clips_;
}

bool TimelineModel::trimLeft(int id, int newStartFrame) noexcept {
    TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return false;
    }

    const int oldEndFrame = clip->endFrame();
    int previousClipEnd = 0;
    for (const TimelineClip& other : clips_) {
        if (other.id != id && other.trackId == clip->trackId &&
            other.endFrame() <= clip->startFrame) {
            previousClipEnd = std::max(previousClipEnd, other.endFrame());
        }
    }
    const int clampedStartFrame = std::clamp(
        newStartFrame, previousClipEnd, oldEndFrame - 1);
    if (clampedStartFrame == clip->startFrame) {
        return false;
    }
    const Edit edit(*this);
    clip->sourceStartFrame += clampedStartFrame - clip->startFrame;
    clip->startFrame = clampedStartFrame;
    clip->durationFrames = oldEndFrame - clampedStartFrame;
    return true;
}

bool TimelineModel::trimRight(int id, int newEndFrame) noexcept {
    TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return false;
    }

    int maximumEndFrame = newEndFrame;
    for (const TimelineClip& other : clips_) {
        if (other.id != id && other.trackId == clip->trackId &&
            other.startFrame >= clip->endFrame()) {
            maximumEndFrame = std::min(maximumEndFrame, other.startFrame);
        }
    }
    const int clampedEndFrame = std::clamp(
        newEndFrame, clip->startFrame + 1, std::max(clip->startFrame + 1, maximumEndFrame));
    if (clampedEndFrame == clip->endFrame()) {
        return false;
    }
    const Edit edit(*this);
    clip->durationFrames = clampedEndFrame - clip->startFrame;
    return true;
}

bool TimelineModel::trimLinkedLeft(int id, int newStartFrame) noexcept {
    const TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return false;
    }
    std::vector<const TimelineClip*> trimmed = linkedPeers(*clip, false);
    if (trimmed.empty()) {
        return trimLeft(id, newStartFrame);
    }
    trimmed.push_back(clip);
    long long minimumDelta = std::numeric_limits<int>::min();
    long long maximumDelta = std::numeric_limits<int>::max();
    for (const TimelineClip* target : trimmed) {
        minimumDelta = std::max(minimumDelta, -static_cast<long long>(target->sourceStartFrame));
        int previousClipEnd = 0;
        for (const TimelineClip& other : clips_) {
            if (other.id != target->id && other.trackId == target->trackId &&
                other.endFrame() <= target->startFrame) {
                previousClipEnd = std::max(previousClipEnd, other.endFrame());
            }
        }
        minimumDelta = std::max(minimumDelta, static_cast<long long>(previousClipEnd) - target->startFrame);
        maximumDelta = std::min(maximumDelta, target->durationFrames - 1LL);
    }
    if (minimumDelta > maximumDelta) {
        return false;
    }
    const int delta = static_cast<int>(std::clamp(static_cast<long long>(newStartFrame) - clip->startFrame,
                                                  minimumDelta, maximumDelta));
    if (delta == 0) {
        return false;
    }
    const Edit edit(*this);
    for (const TimelineClip* each : trimmed) {
        TimelineClip& target = clips_[static_cast<std::size_t>(each - clips_.data())];
        target.startFrame += delta;
        target.sourceStartFrame += delta;
        target.durationFrames -= delta;
    }
    return true;
}

bool TimelineModel::trimLinkedRight(int id, int newEndFrame) noexcept {
    const TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return false;
    }
    std::vector<const TimelineClip*> trimmed = linkedPeers(*clip, false);
    if (trimmed.empty()) {
        return trimRight(id, newEndFrame);
    }
    trimmed.push_back(clip);
    long long minimumDelta = std::numeric_limits<int>::min();
    long long maximumDelta = std::numeric_limits<int>::max();
    for (const TimelineClip* target : trimmed) {
        for (const TimelineClip& other : clips_) {
            if (other.id != target->id && other.trackId == target->trackId &&
                other.startFrame >= target->endFrame()) {
                maximumDelta = std::min(maximumDelta, static_cast<long long>(other.startFrame) - target->endFrame());
            }
        }
        minimumDelta = std::max(minimumDelta, 1LL - target->durationFrames);
        maximumDelta = std::min(maximumDelta, std::numeric_limits<int>::max() -
                                                  static_cast<long long>(target->endFrame()));
    }
    if (minimumDelta > maximumDelta) {
        return false;
    }
    const int delta = static_cast<int>(std::clamp(static_cast<long long>(newEndFrame) - clip->endFrame(),
                                                  minimumDelta, maximumDelta));
    if (delta == 0) {
        return false;
    }
    const Edit edit(*this);
    for (const TimelineClip* each : trimmed) {
        clips_[static_cast<std::size_t>(each - clips_.data())].durationFrames += delta;
    }
    return true;
}

bool TimelineModel::moveClip(int id, int trackId, int newStartFrame) noexcept {
    TimelineClip* clip = editableClipById(id);
    if (!clip || newStartFrame < 0 || !trackById(trackId)) {
        return false;
    }
    const int newEndFrame = newStartFrame + clip->durationFrames;
    if (!canPlaceClip(id, trackId, newStartFrame, newEndFrame)) {
        return false;
    }
    const Edit edit(*this);
    clip->trackId = trackId;
    clip->startFrame = newStartFrame;
    selectOnly(id);
    return true;
}

bool TimelineModel::moveLinkedClip(int id, int trackId,
                                   int newStartFrame) {
    const TimelineClip* selectedClip = clipById(id);
    const TimelineTrack* targetTrack = trackById(trackId);
    if (!selectedClip || !targetTrack || selectedClip->linkGroupId <= 0 ||
        newStartFrame < 0 || targetTrack->locked || isTrackLocked(selectedClip->trackId)) {
        return false;
    }

    const TimelineClip source = *selectedClip;
    const TimelineTrack* sourceTrack = trackById(source.trackId);
    if (!sourceTrack || sourceTrack->type != targetTrack->type) {
        return false;
    }
    const Edit edit(*this);

    const long long sourceStart = source.materialFrame();
    const long long sourceEnd = sourceStart + source.durationFrames;
    if (sourceEnd > std::numeric_limits<int>::max()) {
        return false;
    }

    struct PeerRange {
        int id = -1;
        std::pair<bool, int> part; // picture, or which audio stream
        long long sourceStart = 0;
        long long sourceEnd = 0;
    };
    std::vector<PeerRange> peerRanges;
    for (const TimelineClip& candidate : clips_) {
        const long long candidateStart = candidate.materialFrame();
        const long long candidateEnd =
            candidateStart + candidate.durationFrames;
        if (candidate.id != source.id &&
            candidate.linkGroupId == source.linkGroupId &&
            candidate.sharesMaterial(source) &&
            candidate.trackId != source.trackId &&
            candidateStart < sourceEnd && candidateEnd > sourceStart) {
            peerRanges.push_back({candidate.id, {isVideoClip(candidate), candidate.audioStream}, candidateStart,
                                  candidateEnd});
        }
    }
    std::sort(peerRanges.begin(), peerRanges.end(),
              [](const PeerRange& left, const PeerRange& right) {
                  return std::pair(left.part, left.sourceStart) < std::pair(right.part, right.sourceStart);
              });
    if (peerRanges.empty()) {
        return false;
    }
    // Each linked part has to be there over the whole range, in one piece or
    // several.
    long long coveredUntil = sourceStart;
    for (std::size_t index = 0; index < peerRanges.size(); ++index) {
        const PeerRange& range = peerRanges[index];
        if (std::max(sourceStart, range.sourceStart) != coveredUntil) {
            return false;
        }
        coveredUntil = std::min(sourceEnd, range.sourceEnd);
        if (index + 1 == peerRanges.size() || peerRanges[index + 1].part != range.part) {
            if (coveredUntil != sourceEnd) {
                return false;
            }
            coveredUntil = sourceStart;
        }
    }

    const bool requiresAlignment = std::any_of(
        peerRanges.cbegin(), peerRanges.cend(),
        [sourceStart, sourceEnd](const PeerRange& range) {
            return range.sourceStart < sourceStart || range.sourceEnd > sourceEnd;
        });
    std::vector<TimelineClip> originalClips;
    const int originalNextClipId = nextClipId_;
    const int originalSelectedClipId = selectedClipId_;
    if (requiresAlignment) {
        originalClips = clips_;
    }
    const auto rollbackAlignment = [this, requiresAlignment, &originalClips,
                                   originalNextClipId, originalSelectedClipId] {
        if (requiresAlignment) {
            clips_ = std::move(originalClips);
            nextClipId_ = originalNextClipId;
            selectOnly(originalSelectedClipId);
        }
    };

    std::vector<int> peerIds;
    peerIds.reserve(peerRanges.size());
    for (const PeerRange& range : peerRanges) {
        int peerId = range.id;
        const TimelineClip* peer = clipById(peerId);
        if (!peer) {
            rollbackAlignment();
            return false;
        }
        if (peer->materialFrame() < sourceStart) {
            const long long splitFrame =
                static_cast<long long>(peer->startFrame) +
                sourceStart - peer->materialFrame();
            if (splitFrame > std::numeric_limits<int>::max()) {
                rollbackAlignment();
                return false;
            }
            peerId = splitClip(peerId, static_cast<int>(splitFrame));
            if (peerId < 0) {
                rollbackAlignment();
                return false;
            }
            peer = clipById(peerId);
        }
        if (!peer) {
            rollbackAlignment();
            return false;
        }
        const long long peerSourceEnd =
            static_cast<long long>(peer->materialFrame()) + peer->durationFrames;
        if (peerSourceEnd > sourceEnd) {
            const long long splitFrame =
                static_cast<long long>(peer->startFrame) +
                sourceEnd - peer->materialFrame();
            if (splitFrame > std::numeric_limits<int>::max()) {
                rollbackAlignment();
                return false;
            }
            if (splitClip(peerId, static_cast<int>(splitFrame)) < 0) {
                rollbackAlignment();
                return false;
            }
        }
        peerIds.push_back(peerId);
    }

    struct Move {
        int id = -1;
        int trackId = -1;
        int startFrame = 0;
        int endFrame = 0;
    };
    const long long delta =
        static_cast<long long>(newStartFrame) - source.startFrame;
    std::vector<Move> moves;
    moves.reserve(peerIds.size() + 1);
    for (int movingId : peerIds) {
        const TimelineClip* peer = clipById(movingId);
        if (!peer || isTrackLocked(peer->trackId)) {
            rollbackAlignment();
            return false;
        }
    }
    const auto appendMove = [&moves, delta](const TimelineClip& clip,
                                            int targetTrackId) {
        const long long start =
            static_cast<long long>(clip.startFrame) + delta;
        const long long end = start + clip.durationFrames;
        if (start < 0 || start > std::numeric_limits<int>::max() ||
            end > std::numeric_limits<int>::max()) {
            return false;
        }
        moves.push_back({clip.id, targetTrackId, static_cast<int>(start),
                         static_cast<int>(end)});
        return true;
    };
    const TimelineClip* clip = clipById(id);
    if (!clip || !appendMove(*clip, trackId)) {
        rollbackAlignment();
        return false;
    }
    for (int peerId : peerIds) {
        const TimelineClip* peer = clipById(peerId);
        if (!peer || !appendMove(*peer, peer->trackId)) {
            rollbackAlignment();
            return false;
        }
    }

    const auto isMoving = [&moves](int candidateId) {
        return std::any_of(moves.cbegin(), moves.cend(),
                           [candidateId](const Move& move) {
                               return move.id == candidateId;
                           });
    };
    for (const Move& move : moves) {
        for (const TimelineClip& other : clips_) {
            if (isMoving(other.id) || other.trackId != move.trackId) {
                continue;
            }
            if (move.startFrame < other.endFrame() &&
                move.endFrame > other.startFrame) {
                rollbackAlignment();
                return false;
            }
        }
    }
    for (std::size_t first = 0; first < moves.size(); ++first) {
        for (std::size_t second = first + 1; second < moves.size(); ++second) {
            if (moves[first].trackId == moves[second].trackId &&
                moves[first].startFrame < moves[second].endFrame &&
                moves[first].endFrame > moves[second].startFrame) {
                rollbackAlignment();
                return false;
            }
        }
    }

    for (const Move& move : moves) {
        TimelineClip* current = mutableClipById(move.id);
        if (!current) {
            rollbackAlignment();
            return false;
        }
        current->trackId = move.trackId;
        current->startFrame = move.startFrame;
    }
    selectOnly(id);
    return true;
}

bool TimelineModel::setClipSourceStartFrame(int id, int sourceStartFrame) noexcept {
    const Edit edit(*this);
    TimelineClip* clip = mutableClipById(id);
    // A still has no first frame: it reaches as far to the left as one pulls it.
    if (!clip || (sourceStartFrame < 0 && clip->sourceFrameCount > 0)) {
        return false;
    }
    clip->sourceStartFrame = sourceStartFrame;
    return true;
}

bool TimelineModel::linkClips(int firstId, int secondId) noexcept {
    TimelineClip* first = mutableClipById(firstId);
    TimelineClip* second = mutableClipById(secondId);
    if (!first || !second || first == second ||
        !first->sharesMaterial(*second) ||
        first->trackId == second->trackId ||
        first->startFrame != second->startFrame ||
        first->durationFrames != second->durationFrames ||
        first->materialFrame() != second->materialFrame()) {
        return false;
    }
    if (first->linkGroupId > 0 && second->linkGroupId > 0) {
        return first->linkGroupId == second->linkGroupId;
    }
    if (isVideoClip(*first) == isVideoClip(*second) &&
        (isVideoClip(*first) || first->audioStream == second->audioStream)) {
        return false; // twice the same part
    }
    const Edit edit(*this);
    if (first->linkGroupId > 0 || second->linkGroupId > 0) {
        first->linkGroupId = second->linkGroupId = std::max(first->linkGroupId, second->linkGroupId);
        return true;
    }

    const long long sourceTimelineOffset =
        static_cast<long long>(first->startFrame) - first->materialFrame();
    int groupId = 0;
    for (const TimelineClip& candidate : clips_) {
        if (candidate.id == first->id || candidate.id == second->id ||
            candidate.linkGroupId <= 0 ||
            !candidate.sharesMaterial(*first) ||
            (candidate.trackId != first->trackId &&
             candidate.trackId != second->trackId) ||
            static_cast<long long>(candidate.startFrame) -
                    candidate.materialFrame() != sourceTimelineOffset) {
            continue;
        }
        groupId = candidate.linkGroupId;
        break;
    }
    if (groupId == 0) {
        groupId = nextLinkGroupId_++;
    }
    first->linkGroupId = groupId;
    second->linkGroupId = groupId;
    return true;
}

bool TimelineModel::setClipLinkGroupId(int id, int linkGroupId) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip || linkGroupId < 0) {
        return false;
    }
    const Edit edit(*this);
    clip->linkGroupId = linkGroupId;
    nextLinkGroupId_ = std::max(nextLinkGroupId_, linkGroupId + 1);
    return true;
}

std::vector<int> TimelineModel::linkedClipsAt(int id, int materialFrame) const {
    std::vector<int> linked;
    const TimelineClip* clip = clipById(id);
    if (!clip || clip->linkGroupId <= 0) {
        return linked;
    }
    for (const TimelineClip& candidate : clips_) {
        if (candidate.linkGroupId == clip->linkGroupId && candidate.trackId != clip->trackId &&
            candidate.sharesMaterial(*clip) && materialFrame >= candidate.materialFrame() &&
            materialFrame < candidate.materialFrame() + candidate.durationFrames) {
            linked.push_back(candidate.id);
        }
    }
    return linked;
}

int TimelineModel::splitSelectedAt(int frame) {
    const int right = splitClip(selectedClipId_, frame);
    if (right >= 0) {
        selectOnly(right);
    }
    return right;
}

bool TimelineModel::removeClipsFromSourcePath(const std::string& sourcePath) noexcept {
    const Edit edit(*this);
    const std::size_t oldSize = clips_.size();
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(),
        [&sourcePath](const TimelineClip& clip) {
            return clip.sourcePath == sourcePath;
        }), clips_.end());
    if (clips_.size() == oldSize) {
        return false;
    }
    selectOnly(-1);
    setPlayheadFrame(playheadFrame_);
    return true;
}

bool TimelineModel::replaceSources(const QHash<QString, QString>& names) {
    const Edit edit(*this);
    std::unordered_map<std::string, std::string> sources;
    sources.reserve(static_cast<std::size_t>(names.size()));
    for (auto name = names.cbegin(); name != names.cend(); ++name) {
        sources.emplace(name.key().toStdString(), name.value().toStdString());
    }
    bool any = false;
    for (TimelineClip& clip : clips_) {
        if (const auto found = sources.find(clip.sourcePath); found != sources.end()) {
            clip.sourcePath = found->second;
            any = true;
        }
        if (!clip.effects) {
            continue;
        }
        const std::vector<EffectInstance>& nodes = clip.effects->instances();
        if (std::any_of(nodes.begin(), nodes.end(), [&names](const EffectInstance& node) { return !node.media.isEmpty() && names.contains(node.media); })) {
            EffectStack effects = *clip.effects;
            effects.replaceMedia(names);
            clip.effects = std::make_shared<const EffectStack>(std::move(effects));
            any = true;
        }
    }
    return any;
}

void TimelineModel::clear() noexcept {
    const Edit edit(*this);
    setTracks(startingTracks());
    clips_.clear();
    markers_.clear();
    captions_ = std::make_shared<const CaptionTrack>();
    selectOnly(-1);
    nextClipId_ = 1;
    nextLinkGroupId_ = 1;
    playheadFrame_ = 0;
    inPointFrame_ = 0;
    outPointFrame_ = 0;
}

int TimelineModel::totalFrames() const noexcept {
    return lanes().endFrame();
}

int TimelineModel::playheadFrame() const noexcept {
    return playheadFrame_;
}

void TimelineModel::setPlayheadFrame(int frame) noexcept {
    const int lastFrame = std::max({0, totalFrames() - 1, openEnd_});
    playheadFrame_ = std::clamp(frame, 0, lastFrame);
}

void TimelineModel::setOpenEnd(int frame) noexcept {
    openEnd_ = frame;
    setPlayheadFrame(playheadFrame_);
}

int TimelineModel::stepFrames(int amount) noexcept {
    const long long nextFrame = static_cast<long long>(playheadFrame_) + amount;
    setPlayheadFrame(static_cast<int>(std::clamp(
        nextFrame, 0LL, static_cast<long long>(std::max(0, totalFrames() - 1)))));
    return playheadFrame_;
}

void TimelineModel::stop() noexcept {
    playheadFrame_ = 0;
}

int TimelineModel::inPointFrame() const noexcept {
    return inPointFrame_;
}

int TimelineModel::outPointFrame() const noexcept {
    return outPointFrame_ > 0 ? outPointFrame_ : totalFrames();
}

void TimelineModel::setInPointFrame(int frame) noexcept {
    const int maximum = std::max(0, outPointFrame() - 1);
    inPointFrame_ = std::clamp(frame, 0, maximum);
}

void TimelineModel::setOutPointFrame(int frame) noexcept {
    const int minimum = inPointFrame_ + 1;
    outPointFrame_ = std::max(minimum, std::min(frame, std::max(minimum, totalFrames())));
}

TimelineClip* TimelineModel::mutableClipById(int id) noexcept {
    return const_cast<TimelineClip*>(std::as_const(*this).clipById(id));
}

TimelineClip* TimelineModel::editableClipById(int id) noexcept {
    TimelineClip* clip = mutableClipById(id);
    return clip && !isTrackLocked(clip->trackId) ? clip : nullptr;
}

bool TimelineModel::canPlaceClip(int id, int trackId, int startFrame,
                                int endFrame) const noexcept {
    return !isTrackLocked(trackId) && std::none_of(clips_.cbegin(), clips_.cend(),
        [id, trackId, startFrame, endFrame](const TimelineClip& clip) {
            return clip.id != id && clip.trackId == trackId &&
                   startFrame < clip.endFrame() && endFrame > clip.startFrame;
        });
}

const FrameRate& TimelineModel::frameRate() const noexcept {
    return frameRate_;
}

namespace {

int rescaled(int frames, const FrameRate& from, const FrameRate& to) {
    return static_cast<int>(std::clamp<std::int64_t>(from.rescaleFrames(frames, to), 0, std::numeric_limits<int>::max()));
}

void rescaleMarkers(std::vector<ClipMarker>& markers, const FrameRate& from, const FrameRate& to) {
    for (ClipMarker& marker : markers) {
        const std::int64_t start = from.rescaleFrames(marker.sourceFrame, to);
        const std::int64_t end = from.rescaleFrames(marker.sourceFrame + marker.frames, to);
        marker.sourceFrame = start;
        marker.frames = std::max<std::int64_t>(1, end - start);
    }
}

} // namespace

void rescaleClip(TimelineClip& clip, const FrameRate& from, const FrameRate& to) {
    const int start = rescaled(clip.startFrame, from, to);
    const int end = rescaled(clip.endFrame(), from, to);
    clip.startFrame = start;
    clip.durationFrames = std::max(1, end - start);
    clip.sourceStartFrame = rescaled(clip.sourceStartFrame, from, to);
    clip.multicam.offset = static_cast<int>(from.rescaleFrames(clip.multicam.offset, to));
    clip.transitionFrames = rescaled(clip.transitionFrames, from, to);
    clip.fadeInFrames = rescaled(clip.fadeInFrames, from, to);
    clip.fadeOutFrames = rescaled(clip.fadeOutFrames, from, to);
    rescaleMarkers(clip.markers, from, to);
    clip.retimeOrigin.reset(); // in frames of the old rate
    if (clip.look && !clip.look->animation.isEmpty()) {
        auto look = std::make_shared<EffectInstance>(*clip.look);
        look->animation.rescale(from, to);
        clip.look = std::move(look);
    }
}

void TimelineModel::setFrameRate(const FrameRate& rate) {
    if (!rate.isValid() || rate == frameRate_) {
        return;
    }
    const FrameRate previous = frameRate_;
    const Edit edit(*this);
    for (TimelineClip& clip : clips_) {
        rescaleClip(clip, previous, rate);
    }
    rescaleMarkers(markers_, previous, rate);
    if (!captions_->captions.empty()) {
        CaptionTrack captions = *captions_;
        captions.rescale(previous, rate);
        setCaptions(std::move(captions));
    }
    playheadFrame_ = rescaled(playheadFrame_, previous, rate);
    inPointFrame_ = rescaled(inPointFrame_, previous, rate);
    outPointFrame_ = rescaled(outPointFrame_, previous, rate);
    frameRate_ = rate;
    setPlayheadFrame(playheadFrame_);
}

int TimelineModel::defaultClipDuration() const noexcept {
    return framesForDuration(RationalTime(DefaultClipSeconds, 1));
}

int TimelineModel::framesForDuration(const RationalTime& duration) const noexcept {
    // ceil(duration * rate) without leaving integer arithmetic.
    const std::int64_t floorFrames = frameRate_.frameAt(duration);
    const std::int64_t frames =
        frameRate_.timeOfFrame(floorFrames) < duration ? floorFrames + 1 : floorFrames;
    return static_cast<int>(std::clamp<std::int64_t>(frames, 1, std::numeric_limits<int>::max()));
}

bool TimelineModel::setClipEffects(int id, std::shared_ptr<const EffectStack> effects) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip) {
        return false;
    }
    clip->effects = std::move(effects);
    return true;
}

bool TimelineModel::setClipGrade(int id, std::shared_ptr<const ColorGrade> grade) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip) {
        return false;
    }
    clip->grade = std::move(grade);
    return true;
}

bool TimelineModel::setClipTransition(int id, const TransitionStyle& style, int frames) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip || frames < 0) {
        return false;
    }
    clip->transition = style;
    clip->transitionFrames = frames;
    return true;
}

bool TimelineModel::setClipFades(int id, int fadeInFrames, int fadeOutFrames) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip || fadeInFrames < 0 || fadeOutFrames < 0) {
        return false;
    }
    clip->fadeInFrames = fadeInFrames;
    clip->fadeOutFrames = fadeOutFrames;
    return true;
}


bool TimelineModel::setClipFadeStyles(int id, const TransitionStyle& in, const TransitionStyle& out) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip) {
        return false;
    }
    clip->fadeIn = in;
    clip->fadeOut = out;
    return true;
}

namespace {

void normaliseMarkers(std::vector<ClipMarker>& markers) {
    for (ClipMarker& marker : markers) {
        marker.frames = std::max<std::int64_t>(1, marker.frames);
    }
    std::stable_sort(markers.begin(), markers.end(), [](const ClipMarker& a, const ClipMarker& b) {
        return a.sourceFrame < b.sourceFrame;
    });
}

} // namespace

void TimelineModel::setCaptions(CaptionTrack captions) {
    captions.settle();
    captions_ = std::make_shared<const CaptionTrack>(std::move(captions));
}

void TimelineModel::moveCaptions(const std::shared_ptr<const CaptionTrack>& from, const TimeShift& shift) {
    if (from->captions.empty() || shift.distance == 0) {
        captions_ = from;
        return;
    }
    CaptionTrack moved = *from;
    moved.move([&shift](std::int64_t frame) { return shift.map(frame); });
    captions_ = std::make_shared<const CaptionTrack>(std::move(moved));
}

void TimelineModel::setMarkers(std::vector<ClipMarker> markers) {
    normaliseMarkers(markers);
    markers_ = std::move(markers);
}

bool TimelineModel::setClipMarkers(int id, std::vector<ClipMarker> markers) {
    TimelineClip* clip = mutableClipById(id);
    if (!clip) {
        return false;
    }
    const Edit edit(*this);
    normaliseMarkers(markers);
    clip->markers = std::move(markers);
    return true;
}

bool TimelineModel::setClipDisabled(int id, bool disabled) noexcept {
    TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return false;
    }
    const Edit edit(*this);
    clip->disabled = disabled;
    return true;
}

bool TimelineModel::setClipColour(int id, int colour) noexcept {
    TimelineClip* clip = editableClipById(id);
    if (!clip || clip->colour == colour) {
        return false;
    }
    clip->colour = colour; // nothing the lanes know
    return true;
}

std::vector<std::pair<int, int>> TimelineModel::visibleMarkerRanges(const TimelineClip& clip) {
    std::vector<std::pair<int, int>> ranges;
    const std::int64_t first = clip.sourceStartFrame;
    const std::int64_t last = first + clip.durationFrames; // exclusive
    for (const ClipMarker& marker : clip.markers) {
        const std::int64_t begin = std::max(marker.sourceFrame, first);
        const std::int64_t end = std::min(marker.sourceFrame + marker.frames, last);
        if (begin >= end) {
            continue;
        }
        ranges.emplace_back(static_cast<int>(clip.startFrame + (begin - first)),
                            static_cast<int>(end - begin));
    }
    return ranges;
}

const TimelineClip* TimelineModel::previousAdjacentClip(const TimelineClip& incoming) const noexcept {
    const TimelineLanes::Lane* lane = lanes().laneOf(incoming.trackId);
    if (!lane) {
        return nullptr;
    }
    const int slot = lanes_.firstStartingAt(*lane, incoming.startFrame) - 1;
    return slot >= lane->begin() && lanes_.end(slot) == incoming.startFrame ? clipOfSlot(slot) : nullptr;
}

const TimelineClip* TimelineModel::nextAdjacentClip(const TimelineClip& outgoing) const noexcept {
    const TimelineLanes::Lane* lane = lanes().laneOf(outgoing.trackId);
    if (!lane) {
        return nullptr;
    }
    const int slot = lanes_.firstStartingAt(*lane, outgoing.endFrame());
    return slot < lane->end() && lanes_.start(slot) == outgoing.endFrame() ? clipOfSlot(slot) : nullptr;
}

int TimelineModel::longestTransition(int outgoing, int incoming, TransitionAlignment alignment) noexcept {
    if (alignment != TransitionAlignment::Center) {
        return std::max(0, alignment == TransitionAlignment::StartAtCut ? incoming : outgoing);
    }
    const int even = 2 * std::min(outgoing, incoming);
    const int oddHalf = std::min(outgoing, incoming - 1);
    return std::max(even, oddHalf >= 0 ? 2 * oddHalf + 1 : 0);
}

int TimelineModel::maximumTransition(int id) const noexcept {
    const TimelineClip* incoming = clipById(id);
    const TimelineClip* outgoing = incoming ? previousAdjacentClip(*incoming) : nullptr;
    return outgoing ? longestTransition(outgoing->durationFrames, incoming->durationFrames, incoming->transition.alignment) : 0;
}

TransitionWindow TimelineModel::transitionWindow(const TimelineClip& incoming) const noexcept {
    TransitionWindow window;
    if (incoming.transitionFrames <= 0 || incoming.disabled) {
        return window;
    }
    const TimelineClip* outgoing = previousAdjacentClip(incoming);
    if (!outgoing || outgoing->disabled) {
        return window;
    }
    window.frames = std::min(incoming.transitionFrames,
                             longestTransition(outgoing->durationFrames, incoming.durationFrames,
                                               incoming.transition.alignment));
    window.start = incoming.startFrame - incoming.transition.framesBefore(window.frames);
    window.outgoing = outgoing;
    window.incoming = &incoming;
    return window;
}

// A fade of the primary that shows what lies below it.
void TimelineModel::fadeOverBelow(int frame, TimelineFrameLayers* layers) const {
    const TimelineClip& clip = *layers->primary;
    TransitionWindow in{nullptr, &clip, clip.startFrame, std::min(clip.fadeInFrames, clip.durationFrames)};
    const int outFrames = std::min(clip.fadeOutFrames, clip.durationFrames);
    TransitionWindow out{&clip, nullptr, clip.endFrame() - outFrames, outFrames};
    const bool fadesIn = in.contains(frame) && clip.fadeIn.kind != TransitionKind::DipToBlack;
    if (!fadesIn && (!out.contains(frame) || clip.fadeOut.kind == TransitionKind::DipToBlack)) {
        return;
    }
    const TransitionWindow& window = fadesIn ? in : out;
    layers->transition = fadesIn ? clip.fadeIn : clip.fadeOut;
    layers->transitionStep = window.step();
    layers->secondaryWeight = fadesIn ? 1.0F - in.incomingWeight(frame) : out.incomingWeight(frame);
    // A clip that slides out leaves the way it would come in: the picture
    // below does not move.
    layers->secondaryIncoming = !fadesIn && layers->transition.kind != TransitionKind::Slide;
    if (!fadesIn && layers->transition.kind == TransitionKind::Slide) {
        layers->transition.shape.turn += 180.0F;
    }
    const auto lane = static_cast<int>(lanes().laneOf(clip.trackId) - lanes_.lanes().data());
    layers->secondary = shownFrom(frame, lane + 1);
    layers->overNothing = layers->secondary == nullptr;
}

// Whether anything of what lies below can be seen through the clip. From what
// it is made of, not from its pixels: too often yes costs a layer, never a
// picture.
bool TimelineModel::showsBelow(const TimelineClip& clip) const {
    if (isCompositionSource(clip.sourcePath) || (clip.look && ClipLook::showsBelow(*clip.look))) {
        return true;
    }
    if (const SourcePicture* source = sourcePicture(clip.sourcePath)) {
        // Bars belong to the canvas, not to the picture.
        if (source->seeThrough || (source->shape.isKnown() && PictureWindow::onCanvas(source->shape, canvas_, MediaFit::Fit).size() != canvas_)) {
            return true;
        }
    }
    if (!clip.effects || clip.effects->isEmpty()) {
        return false;
    }
    if (!clip.effects->isConnected()) {
        return true;
    }
    const std::vector<int> nodes = clip.effects->renderedNodes();
    return std::any_of(nodes.begin(), nodes.end(), [&clip](int index) {
        const EffectInstance& node = clip.effects->instances()[static_cast<std::size_t>(index)];
        const EffectDefinition* effect = node.enabled ? EffectCatalog::instance().find(node.effectId) : nullptr;
        if (!effect || effect->outputStream() != EffectStream::Image) {
            return false;
        }
        const EffectCategory category = effect->category();
        return !effect->hasPort(EffectPorts::Main) || category == EffectCategory::Composite ||
               category == EffectCategory::Transform || category == EffectCategory::Keying;
    });
}

void TimelineModel::addBelow(int frame, TimelineFrameLayers* layers) const {
    const TimelineClip* lowest = layers->primary;
    bool open = showsBelow(*lowest);
    if (layers->secondary) {
        // In a transition both cover together; a fade ends on the clip below.
        const bool same = layers->secondary->trackId == lowest->trackId;
        open = same ? open || showsBelow(*layers->secondary) : showsBelow(*layers->secondary);
        lowest = layers->secondary;
    }
    const TimelineLanes& hot = lanes();
    while (open) {
        const int lane = static_cast<int>(hot.laneOf(lowest->trackId) - hot.lanes().data());
        lowest = shownFrom(frame, lane + 1);
        if (!lowest) {
            return;
        }
        layers->below.push_back({lowest, std::max<std::int64_t>(0, frameRate_.frameAt(lowest->sourceTimeAt(frame, frameRate_)))});
        open = showsBelow(*lowest);
    }
}

const TimelineModel::SourcePicture* TimelineModel::sourcePicture(const std::string& path) const noexcept {
    const auto place = std::lower_bound(sourcePictures_.begin(), sourcePictures_.end(), path,
                                        [](const SourcePicture& source, const std::string& value) { return source.path < value; });
    return place != sourcePictures_.end() && place->path == path ? &*place : nullptr;
}

void TimelineModel::setSourcePicture(const std::string& sourcePath, const PictureShape& shape, bool seeThrough) {
    const auto place = std::lower_bound(sourcePictures_.begin(), sourcePictures_.end(), sourcePath,
                                        [](const SourcePicture& source, const std::string& value) { return source.path < value; });
    if (place != sourcePictures_.end() && place->path == sourcePath) {
        place->shape = shape;
        place->seeThrough = seeThrough;
    } else {
        sourcePictures_.insert(place, {sourcePath, shape, seeThrough});
    }
}

int TimelineModel::availableFrames(const TimelineClip& clip) const noexcept {
    return clip.sourceRate.isValid() && clip.sourceFrameCount > 0
        ? framesForDuration(clip.retime.retimedLength(clip.sourceLength())) : std::numeric_limits<int>::max();
}


bool TimelineModel::setClipLook(int id, std::shared_ptr<const EffectInstance> look) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip) {
        return false;
    }
    clip->look = look && ClipLook::isBlank(*look) ? nullptr : std::move(look);
    return true;
}

TimelineFrameLayers TimelineModel::layersAt(int frame) const {
    TimelineFrameLayers layers = clipLayersAt(frame);
    if (captions_->shown && !captions_->captions.empty()) {
        layers.captions = captions_.get();
        layers.caption = captions_->at(frame);
    }
    return layers;
}

TimelineFrameLayers TimelineModel::clipLayersAt(int frame) const {
    TimelineFrameLayers layers;
    layers.primary = shownVideoClipAt(frame);
    if (!layers.primary) {
        return layers;
    }
    // Incoming side of a transition (the frame is at or after the cut) ...
    const TransitionWindow into = transitionWindow(*layers.primary);
    if (into.contains(frame)) {
        layers.secondary = into.outgoing;
        layers.secondaryWeight = 1.0F - into.incomingWeight(frame);
        layers.transition = into.incoming->transition;
        layers.transitionStep = into.step();
        addBelow(frame, &layers);
        return layers;
    }
    // ... or the outgoing side (before the cut to the next clip).
    if (const TimelineClip* next = nextAdjacentClip(*layers.primary)) {
        const TransitionWindow out = transitionWindow(*next);
        if (out.contains(frame)) {
            layers.secondary = next;
            layers.secondaryWeight = out.incomingWeight(frame);
            layers.transition = next->transition;
            layers.transitionStep = out.step();
            layers.secondaryIncoming = true;
            addBelow(frame, &layers);
            return layers;
        }
    }
    fadeOverBelow(frame, &layers);
    addBelow(frame, &layers);
    return layers;
}

std::vector<const TimelineClip*> TimelineModel::videoStackAt(int frame) const {
    // The first video track is the top of the stack: it is what layersAt()
    // shows.
    std::vector<const TimelineClip*> stack;
    const TimelineLanes& hot = lanes();
    for (int slot = hot.topPictureAt(frame); slot >= 0;) {
        stack.push_back(clipOfSlot(slot));
        slot = hot.topPictureAt(frame, static_cast<int>(hot.laneOf(stack.back()->trackId) - hot.lanes().data()) + 1);
    }
    return stack;
}

const TimelineClip* TimelineModel::shownVideoClipAt(int frame) const { return shownFrom(frame, 0); }

int TimelineModel::nextShownByKeys(int frame, int last) const {
    const std::vector<const TimelineClip*> stack = videoStackAt(frame);
    if (std::none_of(stack.begin(), stack.end(), [](const TimelineClip* clip) { return clip->look && !clip->look->animation.isEmpty(); })) {
        return -1;
    }
    const TimelineClip* shown = shownVideoClipAt(frame);
    for (int next = frame + 1; next <= last; ++next) {
        if (shownVideoClipAt(next) != shown) {
            return next;
        }
    }
    return -1;
}

const TimelineClip* TimelineModel::shownFrom(int frame, int lane) const {
    const TimelineLanes& hot = lanes();
    for (int slot = hot.topPictureAt(frame, lane); slot >= 0; slot = hot.topPictureAt(frame, lane)) {
        const TimelineClip* clip = clipOfSlot(slot);
        if (!isHidden(*clip, frame)) {
            return clip;
        }
        lane = static_cast<int>(hot.laneOf(clip->trackId) - hot.lanes().data()) + 1;
    }
    return nullptr;
}

bool TimelineModel::isHidden(const TimelineClip& clip, int frame) const {
    if (!clip.look) {
        return false;
    }
    const SourcePicture* source = sourcePicture(clip.sourcePath);
    const std::int64_t at = static_cast<std::int64_t>(clip.sourceStartFrame) + frame - clip.startFrame;
    if (!ClipLook::isHidden(*clip.look, at, source ? source->shape : PictureShape(), canvas_)) {
        return false;
    }
    // In a transition its partner shows, or the style draws something.
    const TimelineClip* next = nextAdjacentClip(clip);
    const bool fading = (frame < clip.startFrame + clip.fadeInFrames && clip.fadeIn.kind != TransitionKind::DipToBlack) ||
                        (frame >= clip.endFrame() - clip.fadeOutFrames && clip.fadeOut.kind != TransitionKind::DipToBlack);
    return !fading && !transitionWindow(clip).contains(frame) && !(next && transitionWindow(*next).contains(frame));
}

const TimelineClip* TimelineModel::topVideoClipAt(int frame) const noexcept {
    const int slot = lanes().topPictureAt(frame);
    return clipOfSlot(slot);
}

bool TimelineModel::setClipSource(int id, const FrameRate& sourceRate,
                                  std::int64_t sourceFrameCount) noexcept {
    TimelineClip* clip = mutableClipById(id);
    if (!clip || sourceFrameCount < 0) {
        return false;
    }
    clip->sourceRate = sourceRate;
    clip->sourceFrameCount = sourceFrameCount;
    return true;
}
