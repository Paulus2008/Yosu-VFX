#pragma once

#include "TimelineModel.h"

#include <QString>

#include <optional>

// Effects of the Effects library (left panel, Transition) that go onto the
// edges of timeline clips by drag and drop: fades and transitions. The rules
// decide before a drop whether it is possible and how long it becomes.

// MIME type of a dragged timeline effect; the payload is TimelineEffect::id().
inline constexpr char TimelineEffectMimeType[] = "application/x-yosu-timeline-effect";
// Drag payload of the Composition tool (Effects library): dropped onto a
// video track it becomes a composition clip (TimelineWidget).
inline constexpr char TimelineCompositionMimeType[] = "application/x-yosu-composition";
// A title or template (StackTemplates id): a composition clip with its stack on a video
// track, its nodes in a node graph.
inline constexpr char TimelineTemplateMimeType[] = "application/x-yosu-template";

struct TimelineEffect {
    enum class Kind { FadeIn, FadeOut, Transition };
    Kind kind = Kind::Transition;
    TransitionKind transition = TransitionKind::CrossDissolve;

    // "fadeIn", "fadeOut" or the transition's id (transitionKindId).
    QString id() const;
    QString name() const;
    static std::optional<TimelineEffect> fromId(const QString& id);
    static QString transitionName(TransitionKind kind);
};

enum class ClipEdge { Start, End };

// Outcome of a planned drop. A warning is still allowed.
struct TimelineEffectDrop {
    enum class Verdict { Allowed, Warning, Blocked };
    Verdict verdict = Verdict::Blocked;
    QString message;
    // Fades: the clip. Transitions: the incoming clip (it stores the
    // transition) and the outgoing clip before the cut.
    int clipId = -1;
    int outgoingClipId = -1;
    // The edge on the timeline (the cut for transitions).
    int edgeFrame = -1;
    // Length to apply, in frames.
    int frames = 0;

    bool allowed() const noexcept { return verdict != Verdict::Blocked; }
};

namespace TimelineEffectRules {

// Checks `effect` on `edge` of `clipId`; fades always go to their own edge
// (fade in: start, fade out: end). `wantedFrames` is the default length.
//  - fades and transitions only on video clips;
//  - a fade never meets a transition at the same clip edge;
//  - a transition needs a clip directly at the edge;
//  - fades and transition parts together never exceed a clip;
//  - a transition longer than the media beyond the cut warns (frames held).
TimelineEffectDrop evaluate(const TimelineModel& model, const TimelineEffect& effect, int clipId,
                            ClipEdge edge, int wantedFrames);

// Frames of `clip` taken by the transitions at its start / end.
int transitionFramesInside(const TimelineModel& model, const TimelineClip& clip,
                           ClipEdge edge);
// Longest fade at `edge` that still fits (fades plus transition parts never
// exceed the clip); 0 if a transition sits at that edge.
int fadeRoom(const TimelineModel& model, const TimelineClip& clip, ClipEdge edge);
// Source material past the clip's in-point (Start) / out-point (End), in
// timeline frames; -1 = unbounded (stills, unknown length).
int handleFrames(const TimelineModel& model, const TimelineClip& clip, ClipEdge edge);

} // namespace TimelineEffectRules
