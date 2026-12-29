#pragma once

#include "TimelineChange.h"

#include "backend/Audio/Mix/AudioMix.h"

#include <QString>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>

// Undo and redo of everything that is edited on the timeline, in one order:
// tracks, clips, node graphs, grades, markers, In/Out and the audio mix with
// its keys. An edit that makes tracks for its clips is one command.
//
// It keeps the last recorded state and stores what record() finds different.
// So an edit works on the model as it likes (a drag previews there on every
// mouse move) and is recorded once when it is done; none can forget to say
// what it touched, and undo brings back exactly what was there. Commands are
// bounded in number and memory. Not thread-safe (GUI thread).
class TimelineHistory final {
public:
    using Mix = std::shared_ptr<const AudioMix>; // never null

    static constexpr std::size_t MaximumCommands = 200;
    static constexpr std::size_t MaximumBytes = 32U << 20U;
    // Edits of one kind on one thing closer than this are one command
    // (turning a dial, dragging a node or a sound through the room).
    static constexpr std::int64_t MergeWindowMs = 700;

    struct Command {
        TimelineChange timeline;
        Mix mixBefore; // null: the mix did not change
        Mix mixAfter;
        QString label;
        // Where the playhead was when the edit moved it itself, -1: it did not.
        int playheadBefore = -1;
        int playheadAfter = -1;
        std::int64_t timeMs = 0; // 0: takes no further edit in
        std::size_t bytes = 0;
    };
    struct Edit {
        QString label;
        bool merges = false;
        std::int64_t nowMs = 0;
        int playheadBefore = -1;
    };

    // Starts again from this state (new project, frame rate, relinked media).
    void reset(const TimelineModel& model, Mix mix);
    // Records what changed since the last record; false: nothing did. A new
    // edit drops everything that could be redone.
    bool record(const TimelineModel& model, const Mix& mix, const Edit& edit);
    // The same for an edit that changed the content of these clips and nothing
    // else: `clips` as they are after it, each once. No other one is compared.
    bool recordClips(const std::vector<TimelineClip>& clips, const Edit& edit);
    // The same for an edit that touched the mix only.
    bool recordMix(const Mix& mix, const Edit& edit);
    // A clip of this source is on the timeline or would come back.
    bool mentions(const std::string& sourcePath) const noexcept;
    // What changed since the last record (a drag that is given up).
    TimelineChange pending(const TimelineModel& model) const;

    // The command to take back or do again, null: none. Apply it at once:
    // Command::timeline to the model (TimelineModel::apply), then the mix.
    const Command* undo();
    const Command* redo();

    const QString* undoLabel() const noexcept { return done_.empty() ? nullptr : &done_.back().label; }
    const QString* redoLabel() const noexcept { return undone_.empty() ? nullptr : &undone_.back().label; }
    std::size_t size() const noexcept { return done_.size(); }
    std::size_t bytes() const noexcept { return bytes_; }

    // Name of a mix edit ("Volume A1").
    static QString describe(const AudioMix& before, const AudioMix& after, const TimelineModel& model);

private:
    void push(Command command, const Edit& edit);
    bool mergeInto(Command& last, Command& next, const Edit& edit) const;
    void take(const Command& command, bool forward);

    // The state of the last record; before the first, that of a new timeline.
    TimelineTracks tracks_ = TimelineModel().tracks();
    std::vector<TimelineClip> clips_;
    std::vector<ClipMarker> markers_;
    std::shared_ptr<const CaptionTrack> captions_ = std::make_shared<const CaptionTrack>();
    TimelineMarks marks_;
    Mix mix_ = std::make_shared<const AudioMix>();

    std::deque<Command> done_;
    std::deque<Command> undone_;
    std::size_t bytes_ = 0; // of done_ and undone_
};
