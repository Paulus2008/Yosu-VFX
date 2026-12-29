#include "TimelineHistory.h"

#include "backend/Profiling/PerfProbe.h"

#include <QCoreApplication>

#include <algorithm>
#include <utility>

namespace {

QString text(const char* source) {
    return QCoreApplication::translate("TimelineHistory", source);
}

std::size_t mixBytes(const AudioMix& mix) {
    std::size_t bytes = sizeof(AudioMix);
    for (const auto& [id, strip] : mix.tracks()) {
        bytes += sizeof(strip);
        for (const AudioTrackMix::Keys keys : AudioTrackMix::AllKeys) {
            const std::size_t values = keys == AudioTrackMix::Keys::Room ? SpatialPosition::Values : 1;
            bytes += strip.keyFrames(keys).size() * values * sizeof(Keyframe);
        }
    }
    return bytes;
}

} // namespace

void TimelineHistory::reset(const TimelineModel& model, Mix mix) {
    tracks_ = model.tracks();
    clips_ = model.clips();
    markers_ = model.markers();
    captions_ = model.captions();
    marks_ = model.marks();
    mix_ = std::move(mix);
    done_.clear();
    undone_.clear();
    bytes_ = 0;
}

TimelineChange TimelineHistory::pending(const TimelineModel& model) const {
    TimelineChange change = TimelineChange::between(clips_, model.clips());
    if (!(tracks_ == model.tracks())) {
        change.tracks = {tracks_, model.tracks()};
    }
    if (!(markers_ == model.markers())) {
        change.markers = {markers_, model.markers()};
    }
    if (captions_ != model.captions() && !(*captions_ == *model.captions())) {
        change.captions = {captions_, model.captions()};
    }
    if (!(marks_ == model.marks())) {
        change.marks = {marks_, model.marks()};
    }
    return change;
}

bool TimelineHistory::mentions(const std::string& sourcePath) const noexcept {
    const auto within = [&](const std::deque<Command>& commands) {
        return std::any_of(commands.begin(), commands.end(), [&](const Command& command) {
            const auto of = [&](const TimelineChange::Slot& slot) { return slot.clip.sourcePath == sourcePath; };
            return std::any_of(command.timeline.removed.begin(), command.timeline.removed.end(), of) ||
                   std::any_of(command.timeline.added.begin(), command.timeline.added.end(), of);
        });
    };
    return within(done_) || within(undone_) ||
           std::any_of(clips_.begin(), clips_.end(),
                       [&](const TimelineClip& clip) { return clip.sourcePath == sourcePath; });
}

bool TimelineHistory::record(const TimelineModel& model, const Mix& mix, const Edit& edit) {
    const ScopedProbe probe(Probe::HistoryRecord);
    Command command;
    command.timeline = pending(model);
    if (mix != mix_ && *mix != *mix_) {
        command.mixBefore = mix_;
        command.mixAfter = mix;
    }
    if (command.timeline.isEmpty() && !command.mixAfter) {
        return false;
    }
    command.playheadBefore = edit.playheadBefore;
    command.playheadAfter = edit.playheadBefore < 0 ? -1 : model.playheadFrame();
    push(std::move(command), edit);
    return true;
}

bool TimelineHistory::recordClips(const std::vector<TimelineClip>& clips, const Edit& edit) {
    const ScopedProbe probe(Probe::HistoryRecord);
    std::vector<const TimelineClip*> byId;
    byId.reserve(clips.size());
    for (const TimelineClip& clip : clips) {
        byId.push_back(&clip);
    }
    std::sort(byId.begin(), byId.end(), [](const TimelineClip* a, const TimelineClip* b) { return a->id < b->id; });
    Command command;
    std::size_t open = byId.size();
    for (std::size_t index = 0; index < clips_.size() && open > 0; ++index) {
        const int id = clips_[index].id;
        const auto place = std::lower_bound(byId.begin(), byId.end(), id, [](const TimelineClip* clip, int wanted) { return clip->id < wanted; });
        if (place != byId.end() && (*place)->id == id) {
            command.timeline.addContent(index, clips_[index], **place);
            --open;
        }
    }
    if (command.timeline.isEmpty()) {
        return false;
    }
    push(std::move(command), edit);
    return true;
}

bool TimelineHistory::recordMix(const Mix& mix, const Edit& edit) {
    if (mix == mix_ || *mix == *mix_) {
        return false;
    }
    Command command;
    command.mixBefore = mix_;
    command.mixAfter = mix;
    push(std::move(command), edit);
    return true;
}

bool TimelineHistory::mergeInto(Command& last, Command& next, const Edit& edit) const {
    if (!edit.merges || last.timeMs == 0 || last.label != edit.label || edit.nowMs - last.timeMs > MergeWindowMs) {
        return false;
    }
    if (last.timeline.isEmpty() && next.timeline.isEmpty()) {
        last.mixAfter = std::move(next.mixAfter);
        return true;
    }
    if (!last.mixAfter && !next.mixAfter && last.timeline.isContentOnly() && next.timeline.isContentOnly() &&
        std::equal(last.timeline.added.begin(), last.timeline.added.end(), next.timeline.added.begin(), next.timeline.added.end(),
                   [](const TimelineChange::Slot& a, const TimelineChange::Slot& b) { return a.clip.id == b.clip.id; })) {
        last.timeline.added = std::move(next.timeline.added);
        return true;
    }
    return false;
}

void TimelineHistory::push(Command command, const Edit& edit) {
    for (const Command& dropped : undone_) {
        bytes_ -= dropped.bytes;
    }
    undone_.clear();
    take(command, true);
    if (!done_.empty() && mergeInto(done_.back(), command, edit)) {
        done_.back().timeMs = edit.nowMs;
        return;
    }
    command.label = edit.label;
    command.timeMs = edit.merges ? edit.nowMs : 0;
    // The mix before is the one after of the command before: counted once.
    command.bytes = sizeof(Command) + command.timeline.bytes() + (command.mixAfter ? mixBytes(*command.mixAfter) : 0);
    bytes_ += command.bytes;
    done_.push_back(std::move(command));
    while (done_.size() > 1 && (done_.size() > MaximumCommands || bytes_ > MaximumBytes)) {
        bytes_ -= done_.front().bytes;
        done_.pop_front();
    }
}

void TimelineHistory::take(const Command& command, bool forward) {
    command.timeline.applyTo(clips_, forward);
    if (command.timeline.tracks) {
        tracks_ = command.timeline.tracks->to(forward);
    }
    if (command.timeline.markers) {
        markers_ = command.timeline.markers->to(forward);
    }
    if (command.timeline.captions) {
        captions_ = command.timeline.captions->to(forward);
    }
    if (command.timeline.marks) {
        marks_ = command.timeline.marks->to(forward);
    }
    if (command.mixAfter) {
        mix_ = forward ? command.mixAfter : command.mixBefore;
    }
}

const TimelineHistory::Command* TimelineHistory::undo() {
    if (done_.empty()) {
        return nullptr;
    }
    undone_.push_back(std::move(done_.back()));
    done_.pop_back();
    undone_.back().timeMs = 0;
    take(undone_.back(), false);
    return &undone_.back();
}

const TimelineHistory::Command* TimelineHistory::redo() {
    if (undone_.empty()) {
        return nullptr;
    }
    done_.push_back(std::move(undone_.back()));
    undone_.pop_back();
    take(done_.back(), true);
    return &done_.back();
}

QString TimelineHistory::describe(const AudioMix& before, const AudioMix& after, const TimelineModel& model) {
    for (const TimelineTrack& track : model.tracks()) {
        const AudioTrackMix a = before.track(track.id);
        const AudioTrackMix b = after.track(track.id);
        if (a == b) {
            continue;
        }
        const QString what = !(a.spatial == b.spatial) || !(a.rotation == b.rotation) ? text("Move in Room")
                             : !(a.gain == b.gain)                                    ? text("Volume")
                             : !(a.lfeSend == b.lfeSend)                              ? text("LFE Send")
                             : a.pan != b.pan                                         ? text("Pan")
                             : a.mute != b.mute                                       ? text("Mute")
                             : a.solo != b.solo                                       ? text("Solo")
                                                                                      : text("Track Mode");
        return QStringLiteral("%1 %2").arg(what, QString::fromStdString(track.name));
    }
    return text("Master Mix");
}
