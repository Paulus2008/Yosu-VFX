#include "PlanarTrackingController.h"

#include "PlanarTrackerPanel.h"
#include "TrackerResults.h"
#include "backend/Tracking/Keys/PlanarKeyWriter.h"

#include <algorithm>

namespace {

const EffectInstance* planarTrackerIn(const EffectStack& stack, int nodeId) {
    const int index = stack.indexOfNode(nodeId);
    const EffectInstance* node = index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
    return node && PlanarTrackingController::isPlanarTracker(*node) ? node : nullptr;
}

constexpr float Beside = 110.0F; // in the node graph

} // namespace

PlanarTrackingController::PlanarTrackingController(PlanarTrackerPanel* panel, Host host, QObject* parent)
    : QObject(parent), panel_(panel), host_(std::move(host)),
      worker_(
          [this](const TrackProgress& progress) {
              if (clipId_ == runClipId_ && nodeId_ == runNodeId_) {
                  panel_->setRunning(progress.done, progress.total);
              }
          },
          [this](const PlanarRunResult& result, const QString& error) { finished(result, error); }) {
    PlanarTrackerPanel::Handlers handlers;
    handlers.analyze = [this] { analyze(); };
    handlers.cancel = [this] { cancel(); };
    handlers.clear = [this] { clear(); };
    handlers.addMask = [this] { edit(clipId_, [this](EffectStack* stack) { return addMask(stack, nodeId_); }); };
    handlers.exportPin = [this] { edit(clipId_, [this](EffectStack* stack) { return exportPin(stack, nodeId_); }); };
    panel_->setHandlers(std::move(handlers));
}

bool PlanarTrackingController::isPlanarTracker(const EffectInstance& node) {
    return node.effectId == QLatin1String("transform.planartracker");
}

std::optional<PlanarJob> PlanarTrackingController::jobOf(const EffectStack& stack, int nodeId, const TimelineClip& clip,
                                                         std::int64_t playhead, const FootageMask::Footage& footage) {
    const EffectInstance* node = planarTrackerIn(stack, nodeId);
    if (!node) {
        return std::nullopt;
    }
    PlanarJob job;
    job.firstFrame = clip.sourceStartFrame;
    job.lastFrame = job.firstFrame + std::max(1, clip.durationFrames) - 1;
    const auto valuesAt = [node](std::int64_t frame) {
        return EffectCatalog::instance().find(node->effectId)->normalizedValues(node->valuesAt(frame));
    };
    const auto placed = static_cast<std::int64_t>(valuesAt(playhead)[PlanarValues::Reference]);
    job.reference = std::clamp(placed < 0 ? playhead : placed, job.firstFrame, job.lastFrame);
    const std::vector<float> values = valuesAt(job.reference);
    job.corners = PlanarResult::corners(values);
    job.settings = PlanarSettings::fromValues(values);
    if (const std::shared_ptr<FootageMask> mask = FootageMask::of(stack, nodeId, footage)) {
        job.occluder = [mask](std::int64_t frame, int width, int height) { return mask->weights(frame, width, height); };
    }
    return job;
}

bool PlanarTrackingController::addMask(EffectStack* stack, int nodeId) {
    const EffectInstance* node = planarTrackerIn(*stack, nodeId);
    if (!node || node->mask != EffectStack::Unconnected) {
        return false;
    }
    EffectInstance mask = EffectStack::instanceOf(QStringLiteral("mask.bezier"));
    mask.x = node->x - Beside;
    mask.y = node->y + Beside;
    mask.placed = true;
    const int index = stack->addUnconnected(std::move(mask));
    return stack->connect(stack->instances()[static_cast<std::size_t>(index)].nodeId, nodeId, EffectPorts::Mask);
}

bool PlanarTrackingController::exportPin(EffectStack* stack, int nodeId) {
    const EffectInstance* node = planarTrackerIn(*stack, nodeId);
    if (!node) {
        return false;
    }
    EffectInstance pin = PlanarKeyWriter::cornerPin(*node);
    pin.x = node->x + Beside;
    pin.y = node->y + Beside;
    pin.placed = true;
    return stack->addUnconnected(std::move(pin)) >= 0;
}

const EffectInstance* PlanarTrackingController::targetNode() const {
    const TimelineClip* clip = host_.clip(clipId_);
    return clip && clip->effects ? planarTrackerIn(*clip->effects, nodeId_) : nullptr;
}

template <typename Change>
bool PlanarTrackingController::edit(int clipId, Change&& change) {
    const TimelineClip* clip = host_.clip(clipId);
    if (isRunning() || !clip || !clip->effects) {
        return false;
    }
    EffectStack stack = *clip->effects;
    if (!change(&stack)) {
        return false;
    }
    host_.setEffects(clipId, stack);
    refreshPanel();
    host_.previewChanged();
    return true;
}

void PlanarTrackingController::setTarget(int clipId, int nodeId, std::int64_t playhead) {
    playhead_ = playhead;
    if (clipId != clipId_ || nodeId != nodeId_) {
        clipId_ = clipId;
        nodeId_ = nodeId;
        lastStatus_.clear();
    }
    if (!isRunning()) {
        refreshPanel();
    }
}

void PlanarTrackingController::refreshPanel() {
    const EffectInstance* node = targetNode();
    if (!node) {
        return;
    }
    const bool keys = PlanarKeyWriter::hasKeys(*node);
    const auto reference = static_cast<std::int64_t>(node->values[PlanarValues::Reference]);
    const QString state = keys ? tr("Followed from frame %1.").arg(reference)
                               : tr("Drag the four corners onto the surface in the viewer, then Analyze. The frame they are placed at is the reference.");
    panel_->setIdle(keys, node->mask != EffectStack::Unconnected,
                    lastStatus_.isEmpty() ? state : state + QLatin1Char('\n') + lastStatus_);
}

void PlanarTrackingController::say(const QString& message) {
    lastStatus_ = message;
    host_.status(message);
    refreshPanel();
}

void PlanarTrackingController::analyze() {
    const TimelineClip* clip = host_.clip(clipId_);
    if (isRunning() || !targetNode()) {
        return;
    }
    std::optional<PlanarJob> job = jobOf(*clip->effects, nodeId_, *clip, playhead_, host_.footageOf(clipId_));
    LumaFrameReader::Options options;
    QString reason;
    if (!TrackerResults::footageReader(*clip->effects, nodeId_, *clip, host_.timelineRate(), host_.conversion(), host_.mediaTimebases(),
                                       &options, &reason)) {
        say(reason);
        return;
    }
    options.analysisHeight = job->settings.analysisHeight;
    const int total = static_cast<int>(job->lastFrame - job->firstFrame + 1);
    const bool started = worker_.start(
        [job = std::move(*job)](TrackFrameSource& source, const std::atomic<bool>* cancel, const auto& report) {
            return runPlanarAnalysis(job, source, cancel, report);
        },
        [options](QString* error) { return TrackerResults::openFootage(options, error); });
    if (!started) {
        return;
    }
    runClipId_ = clipId_;
    runNodeId_ = nodeId_;
    lastStatus_.clear();
    panel_->setRunning(0, total);
}

void PlanarTrackingController::finished(const PlanarRunResult& result, const QString& error) {
    if (!error.isEmpty() || result.frames.empty()) {
        say(tr("The surface could not be followed: %1").arg(error.isEmpty() ? tr("the reference frame cannot be read") : error));
        return;
    }
    const bool written = edit(runClipId_, [&](EffectStack* stack) {
        const EffectInstance* node = planarTrackerIn(*stack, runNodeId_);
        if (!node) {
            return false;
        }
        EffectInstance tracked = *node;
        PlanarKeyWriter::write(&tracked, result);
        return stack->setNodeData(stack->indexOfNode(runNodeId_), std::move(tracked.values), std::move(tracked.animation), tracked.track);
    });
    if (!written) {
        say(tr("The clip or the tracker was removed meanwhile; the result was dropped."));
        return;
    }
    const auto frames = static_cast<int>(result.frames.size());
    say(result.cancelled ? tr("Canceled: %1 frames were followed.").arg(frames - result.lost)
        : result.lost > 0 ? tr("Done: %1 of %2 frames followed, the rest put between their neighbors.").arg(frames - result.lost).arg(frames)
                          : tr("Done: all %1 frames followed.").arg(frames));
}

void PlanarTrackingController::clear() {
    lastStatus_.clear();
    edit(clipId_, [this](EffectStack* stack) {
        const EffectInstance* node = planarTrackerIn(*stack, nodeId_);
        if (!node) {
            return false;
        }
        EffectInstance cleared = *node;
        PlanarKeyWriter::clear(&cleared);
        return stack->setNodeData(stack->indexOfNode(nodeId_), std::move(cleared.values), std::move(cleared.animation), cleared.track);
    });
}
