#include "TimelineEffectRules.h"

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("TimelineEffectRules", text);
}

TimelineEffectDrop blocked(QString message) {
    TimelineEffectDrop drop;
    drop.message = std::move(message);
    return drop;
}

} // namespace

QString TimelineEffect::id() const {
    switch (kind) {
    case Kind::FadeIn: return QStringLiteral("fadeIn");
    case Kind::FadeOut: return QStringLiteral("fadeOut");
    case Kind::Transition: break;
    }
    const std::string_view value = transitionKindId(transition);
    return QString::fromLatin1(value.data(), static_cast<qsizetype>(value.size()));
}

QString TimelineEffect::transitionName(TransitionKind kind) {
    switch (kind) {
    case TransitionKind::CrossDissolve: return tr("Cross Dissolve");
    case TransitionKind::DipToBlack: return tr("Dip to Black");
    case TransitionKind::DipToWhite: return tr("Dip to White");
    case TransitionKind::Wipe: return tr("Wipe");
    case TransitionKind::Slide: return tr("Slide");
    case TransitionKind::Push: return tr("Push");
    case TransitionKind::DipToColor: return tr("Dip to Color");
    case TransitionKind::Iris: return tr("Iris");
    case TransitionKind::Clock: return tr("Clock Wipe");
    case TransitionKind::Zoom: return tr("Smooth Zoom");
    case TransitionKind::WhipPan: return tr("Whip-Pan Blur");
    case TransitionKind::MorphCut: return tr("Morph Cut");
    case TransitionKind::LensBlur: return tr("Lens Blur");
    case TransitionKind::LightLeak: return tr("Light Leak");
    case TransitionKind::FilmBurn: return tr("Film Burn");
    case TransitionKind::Glitch: return tr("RGB Split Glitch");
    case TransitionKind::CameraPush: return tr("3D Camera Push-Through");
    case TransitionKind::Split: return tr("Split-Screen Wipe (Diagonal)");
    }
    return {};
}

QString TimelineEffect::name() const {
    switch (kind) {
    case Kind::FadeIn: return tr("Fade In");
    case Kind::FadeOut: return tr("Fade Out");
    case Kind::Transition: break;
    }
    return transitionName(transition);
}

std::optional<TimelineEffect> TimelineEffect::fromId(const QString& id) {
    if (id == QStringLiteral("fadeIn")) {
        return TimelineEffect{Kind::FadeIn};
    }
    if (id == QStringLiteral("fadeOut")) {
        return TimelineEffect{Kind::FadeOut};
    }
    for (const TransitionKind kind : transitionKinds) {
        if (TimelineEffect{Kind::Transition, kind}.id() == id) {
            return TimelineEffect{Kind::Transition, kind};
        }
    }
    return std::nullopt;
}

namespace TimelineEffectRules {

int transitionFramesInside(const TimelineModel& model, const TimelineClip& clip,
                           ClipEdge edge) {
    if (edge == ClipEdge::Start) {
        const TransitionWindow into = model.transitionWindow(clip);
        return into.frames - clip.transition.framesBefore(into.frames); // the part after the cut
    }
    const TimelineClip* next = model.nextAdjacentClip(clip);
    if (!next) {
        return 0;
    }
    const TransitionWindow out = model.transitionWindow(*next);
    return out.outgoing && out.outgoing->id == clip.id ? next->transition.framesBefore(out.frames) : 0; // the part before the cut
}

int fadeRoom(const TimelineModel& model, const TimelineClip& clip, ClipEdge edge) {
    if (transitionFramesInside(model, clip, edge) > 0) {
        return 0;
    }
    const ClipEdge other = edge == ClipEdge::Start ? ClipEdge::End : ClipEdge::Start;
    const int otherFade = std::min(
        edge == ClipEdge::Start ? clip.fadeOutFrames : clip.fadeInFrames, clip.durationFrames);
    return std::max(0, clip.durationFrames - otherFade -
                           transitionFramesInside(model, clip, other));
}

int handleFrames(const TimelineModel& model, const TimelineClip& clip, ClipEdge edge) {
    if (!clip.sourceRate.isValid() || clip.sourceFrameCount <= 0) {
        return -1; // stills (and unknown lengths) can be held as long as needed
    }
    if (edge == ClipEdge::Start) {
        return clip.sourceStartFrame;
    }
    return std::max(0, model.availableFrames(clip) - clip.sourceStartFrame - clip.durationFrames);
}

namespace {

TimelineEffectDrop evaluateFade(const TimelineModel& model, const TimelineClip& clip,
                                bool fadeIn, int wantedFrames) {
    const ClipEdge edge = fadeIn ? ClipEdge::Start : ClipEdge::End;
    if (transitionFramesInside(model, clip, edge) > 0) {
        return blocked(fadeIn
            ? tr("Fade In can't be combined with a transition at the same clip start.")
            : tr("Fade Out can't be combined with a transition at the same clip end."));
    }
    const int room = fadeRoom(model, clip, edge);
    if (room < 1) {
        return blocked(tr("The clip is too short: its fades and transitions would be longer "
                          "than the clip."));
    }
    TimelineEffectDrop drop;
    drop.clipId = clip.id;
    drop.edgeFrame = fadeIn ? clip.startFrame : clip.endFrame();
    drop.frames = std::min(std::max(1, wantedFrames), room);
    const QString name = fadeIn ? tr("Fade In") : tr("Fade Out");
    const int existing = fadeIn ? clip.fadeInFrames : clip.fadeOutFrames;
    QStringList notes;
    notes << tr("%1: %2 frames").arg(name).arg(drop.frames);
    if (existing > 0) {
        notes << tr("replaces the current one (%1 frames)").arg(existing);
    }
    drop.verdict = TimelineEffectDrop::Verdict::Allowed;
    if (drop.frames < wantedFrames) {
        drop.verdict = TimelineEffectDrop::Verdict::Warning;
        notes << tr("shortened to fit the clip");
    }
    drop.message = notes.join(QStringLiteral(" · "));
    return drop;
}

TimelineEffectDrop evaluateTransition(const TimelineModel& model, const TimelineClip& clip,
                                      TransitionKind kind, ClipEdge edge, int wantedFrames) {
    const TimelineClip* outgoing =
        edge == ClipEdge::Start ? model.previousAdjacentClip(clip) : &clip;
    const TimelineClip* incoming =
        edge == ClipEdge::Start ? &clip : model.nextAdjacentClip(clip);
    if (!outgoing || !incoming) {
        return blocked(tr("A transition needs a clip directly next to this edge."));
    }
    if (outgoing->fadeOutFrames > 0) {
        return blocked(tr("Fade Out can't be combined with a transition at the same clip end."));
    }
    if (incoming->fadeInFrames > 0) {
        return blocked(tr("Fade In can't be combined with a transition at the same clip start."));
    }
    // Room in each clip: its length minus its fades and the transition at
    // its other edge.
    const int roomOut = outgoing->durationFrames - std::min(outgoing->fadeInFrames,
                                                            outgoing->durationFrames) -
        transitionFramesInside(model, *outgoing, ClipEdge::Start);
    const int roomIn = incoming->durationFrames - std::min(incoming->fadeOutFrames,
                                                           incoming->durationFrames) -
        transitionFramesInside(model, *incoming, ClipEdge::End);
    const int longest = TimelineModel::longestTransition(std::max(0, roomOut),
                                                         std::max(0, roomIn), incoming->transition.alignment);
    if (longest < 1) {
        return blocked(tr("The clips are too short for a transition at this cut."));
    }
    TimelineEffectDrop drop;
    drop.clipId = incoming->id;
    drop.outgoingClipId = outgoing->id;
    drop.edgeFrame = incoming->startFrame;
    drop.frames = std::min(std::max(1, wantedFrames), longest);
    drop.verdict = TimelineEffectDrop::Verdict::Allowed;
    QStringList notes;
    notes << tr("%1: %2 frames").arg(TimelineEffect::transitionName(kind)).arg(drop.frames);
    if (const TransitionWindow current = model.transitionWindow(*incoming);
        current.frames > 0) {
        notes << tr("replaces %1").arg(TimelineEffect::transitionName(incoming->transition.kind));
    }
    if (drop.frames < wantedFrames) {
        drop.verdict = TimelineEffectDrop::Verdict::Warning;
        notes << tr("shortened to fit the clips");
    }
    // Media beyond the cut: the outgoing clip runs on after it, the
    // incoming one starts before it.
    const int afterCut = drop.frames - incoming->transition.framesBefore(drop.frames);
    const int beforeCut = incoming->transition.framesBefore(drop.frames);
    const int tail = handleFrames(model, *outgoing, ClipEdge::End);
    const int head = handleFrames(model, *incoming, ClipEdge::Start);
    if ((tail >= 0 && tail < afterCut) || (head >= 0 && head < beforeCut)) {
        drop.verdict = TimelineEffectDrop::Verdict::Warning;
        notes << tr("not enough media beyond the cut: the edge frames are held");
    }
    drop.message = notes.join(QStringLiteral(" · "));
    return drop;
}

} // namespace

TimelineEffectDrop evaluate(const TimelineModel& model, const TimelineEffect& effect, int clipId,
                            ClipEdge edge, int wantedFrames) {
    const TimelineClip* clip = model.clipById(clipId);
    if (!clip) {
        return blocked(tr("Drop the effect onto a clip."));
    }
    if (model.isTrackLocked(clip->trackId)) {
        return blocked(tr("The track is locked."));
    }
    if (effect.kind == TimelineEffect::Kind::Transition && !model.isVideoClip(*clip)) {
        return blocked(tr("Transitions apply to video clips only."));
    }
    switch (effect.kind) {
    case TimelineEffect::Kind::FadeIn: return evaluateFade(model, *clip, true, wantedFrames);
    case TimelineEffect::Kind::FadeOut: return evaluateFade(model, *clip, false, wantedFrames);
    case TimelineEffect::Kind::Transition: break;
    }
    return evaluateTransition(model, *clip, effect.transition, edge, wantedFrames);
}

} // namespace TimelineEffectRules
