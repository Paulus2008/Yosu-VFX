#include "CameraTrackingController.h"

#include "CameraTrackerPanel.h"
#include "TrackerResults.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Tracking/Analysis/LumaFrameReader.h"
#include "backend/Tracking/Camera/CameraTrackAnalyzer.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"


CameraTrackingController::CameraTrackingController(CameraTrackerPanel* panel, Host host, QObject* parent)
    : QObject(parent), panel_(panel), host_(std::move(host)),
      worker_(
          [this](const CameraTrackProgress& progress) {
              if (clipId_ == runClipId_ && nodeId_ == runNodeId_) {
                  panel_->setRunning(progress.stage == CameraTrackProgress::Stage::Solving, progress.done, progress.total,
                                     progress.computed, progress.reused);
              }
          },
          [this](const CameraTrackRunResult& result, const QString& error) { finished(result, error); }) {
    CameraTrackerPanel::Handlers handlers;
    handlers.analyze = [this] { analyze(); };
    handlers.cancel = [this] { cancel(); };
    handlers.clear = [this] { clear(); };
    handlers.bake = [this] { bake(); };
    handlers.undoBake = [this] { undoBake(); };
    handlers.options = [this](const CameraTrackOverlay::Options& options) {
        options_ = options;
        if (host_.overlayChanged) {
            host_.overlayChanged();
        }
    };
    handlers.assignPoint = [this](int valueIndex) { assignPoint(valueIndex); };
    panel_->setHandlers(std::move(handlers));
    options_ = panel_->options();
    refreshPanel();
}

CameraTrackingController::~CameraTrackingController() = default;

bool CameraTrackingController::isRunning() const {
    return worker_.isRunning();
}

void CameraTrackingController::notify(const QString& message) {
    if (host_.status) {
        host_.status(message);
    }
}

const EffectInstance* CameraTrackingController::targetNode() const {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return nullptr;
    }
    const int index = clip->effects->indexOfNode(nodeId_);
    if (index < 0) {
        return nullptr;
    }
    const EffectInstance& node = clip->effects->instances()[static_cast<std::size_t>(index)];
    return CameraTrackResults::isTracker3D(node) ? &node : nullptr;
}

void CameraTrackingController::setTarget(int clipId, int nodeId) {
    if (clipId != clipId_ || nodeId != nodeId_) {
        clipId_ = clipId;
        nodeId_ = nodeId;
        picked_ = -1;
        panel_->setPickedPoint(-1);
        notes_.clear();
        lastStatus_.clear(); // the status of another node
    }
    if (isRunning()) {
        return;
    }
    // Alignment values edited: re-align now (cheap; no tracking, no solve).
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (clip && clip->effects && targetNode() && CameraTrackResults::needsRealign(*clip->effects, nodeId_)) {
        EffectStack stack = *clip->effects; // copied only when it changes
        QStringList notes;
        if (CameraTrackResults::realign(&stack, nodeId_, &notes)) {
            notes_ = notes;
            if (host_.setEffects) {
                host_.setEffects(clipId_, stack);
            }
        }
    }
    // Per playhead move: nothing of the panel depends on the frame.
    const TimelineClip* shown = host_.clip ? host_.clip(clipId_) : nullptr;
    const std::shared_ptr<const EffectStack> graph = shown ? shown->effects : nullptr;
    if (graph && graph == shownGraph_ && nodeId_ == shownNode_ && notes_ == shownNotes_) {
        return;
    }
    refreshPanel();
}

QString CameraTrackingController::summary(const EffectInstance& node) const {
    if (!node.cameraTrack || node.cameraTrack->features.isEmpty()) {
        // A refused or failed run says why (it was hidden behind this line).
        const QString text = CameraTrackResults::isObjectTracker(node) ?
            tr("Not analyzed yet. Wire the shot into Source (open = Media In), a mask of the object into Object Mask "
               "(roto, key or AI matte), the camera it was filmed with into Camera (open = the lens below), the output "
               "into the 3D Track input of a mesh, text, light or card, then Analyze.") :
            tr("Not analyzed yet. Wire the shot into Source (open = Media In), the output into the Track input of a "
               "Camera 3D, mask out moving objects (Analysis Mask), set the lens, then Analyze.");
        return lastStatus_.isEmpty() ? text : text + QLatin1Char('\n') + lastStatus_;
    }
    const CameraTrackAnalysis& analysis = *node.cameraTrack;
    const CameraTrackData& solve = analysis.solve;
    QString text;
    if (solve.isEmpty()) {
        text = tr("%1 frames tracked, not solved.").arg(analysis.features.frames.size());
    } else {
        int nodal = 0;
        for (const CameraTrackSegment& segment : solve.segments) {
            nodal += segment.nodal ? 1 : 0;
        }
        text = tr("%1 of %2 frames solved in %3 segment(s), reprojection error %4 px, %5 points. Lens: %6 mm")
                   .arg(solve.solvedFrames())
                   .arg(solve.frames.size())
                   .arg(solve.segments.size())
                   .arg(solve.error, 0, 'f', 2)
                   .arg(solve.points.size())
                   .arg(solve.lens.focalMm, 0, 'f', 2);
        if (solve.lens.k1 != 0.0 || solve.lens.k2 != 0.0 || solve.lens.p1 != 0.0 || solve.lens.p2 != 0.0) {
            text += tr(", k1 %1, k2 %2, p1 %3, p2 %4")
                        .arg(solve.lens.k1, 0, 'f', 4)
                        .arg(solve.lens.k2, 0, 'f', 4)
                        .arg(solve.lens.p1, 0, 'f', 4)
                        .arg(solve.lens.p2, 0, 'f', 4);
        }
        text += QLatin1Char('.');
        if (nodal > 0) {
            text += QLatin1Char(' ') + tr("%1 segment(s) without parallax: solved as a nodal pan.").arg(nodal);
        }
        for (const QString& note : CameraTrackResults::lensNotes(solve)) {
            text += QLatin1Char('\n') + note;
        }
        if (solve.lens.k1 != 0.0 || solve.lens.k2 != 0.0 || solve.lens.p1 != 0.0 || solve.lens.p2 != 0.0) {
            text += QLatin1Char('\n') +
                    tr("Render 3D applies this distortion to cameras on Lens Distortion \"From track\".");
        }
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (clip && clip->effects && CameraTrackResults::needsSolve(*clip->effects, nodeId_, pictureAspect())) {
        text += QLatin1Char('\n') + tr("Lens or solve settings changed: Analyze solves again (no new tracking).");
    }
    if (clip && clip->effects && !CameraTrackResults::isRead(*clip->effects, nodeId_)) {
        text += QLatin1Char('\n') + tr("No 3D node reads this track yet (wire it into a Track or 3D Track input).");
    }
    for (const QString& note : notes_) {
        text += QLatin1Char('\n') + note;
    }
    if (!lastStatus_.isEmpty()) {
        text += QLatin1Char('\n') + lastStatus_;
    }
    return text;
}

void CameraTrackingController::refreshPanel() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* shownClip = host_.clip ? host_.clip(clipId_) : nullptr;
    shownGraph_ = shownClip ? shownClip->effects : nullptr;
    shownNode_ = nodeId_;
    shownNotes_ = notes_;
    const EffectInstance* node = targetNode();
    panel_->setEnabled(node != nullptr);
    panel_->setGroundPoints(node && !CameraTrackResults::isObjectTracker(*node));
    if (!node) {
        panel_->setIdle(false, false, false, tr("Select a 3D tracker node."));
        return;
    }
    const TimelineClip* clip = host_.clip(clipId_);
    const bool solved = node->cameraTrack && node->cameraTrack->solve.solvedFrames() > 0;
    const bool cameras = !CameraTrackResults::trackedCameras(*clip->effects, nodeId_).empty();
    const bool undo = CameraTrackResults::undoableBakes(*clip->effects, nodeId_) > 0;
    panel_->setIdle(node->cameraTrack != nullptr, solved && cameras, undo, summary(*node));
}

void CameraTrackingController::analyze() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!targetNode() || !clip || !clip->effects) {
        refreshPanel();
        return;
    }
    const FrameRate rate = host_.timelineRate ? host_.timelineRate() : FrameRate(24, 1);
    CameraTrackJob job;
    LumaFrameReader::Options options;
    QString reason;
    if (!CameraTrackResults::buildJob(*clip->effects, nodeId_, *clip, rate, pictureAspect(), host_.footageOf(clipId_), &job) ||
        !TrackerResults::footageReader(*clip->effects, nodeId_, *clip, rate,
                                       host_.conversion ? host_.conversion() : FrameRateConversion::Nearest,
                                       host_.mediaTimebases ? host_.mediaTimebases() : QHash<QString, MediaTimebase>{},
                                       &options, &reason)) {
        lastStatus_ = reason.isEmpty() ? tr("This node cannot be analyzed.") : reason;
        notify(lastStatus_);
        refreshPanel();
        return;
    }
    job.sourceName = options.path;
    options.analysisHeight = job.features.settings.analysisHeight;
    auto factory = [options](QString* error) { return TrackerResults::openFootage(options, error); };
    const int total = static_cast<int>(job.features.lastFrame - job.features.firstFrame + 1);
    const bool started = worker_.start(
        [job = std::move(job)](TrackFrameSource& source, const std::atomic<bool>* cancel, const auto& report) {
            return runCameraTrackAnalysis(job, source, cancel, report);
        },
        std::move(factory));
    if (!started) {
        return;
    }
    runClipId_ = clipId_;
    runNodeId_ = nodeId_;
    lastStatus_.clear();
    panel_->setRunning(false, 0, total, 0, 0);
    notify(tr("Tracking %1…").arg(MediaAddress::displayName(options.path)));
}

void CameraTrackingController::cancel() {
    worker_.cancel();
}

void CameraTrackingController::projectChanged() {
    cancel();
    runClipId_ = -1; // finished() drops the result
    runNodeId_ = -1;
}

void CameraTrackingController::applyMarkers(int clipId, int nodeId, const std::vector<ClipMarker>& markers) {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId) : nullptr;
    if (clip && host_.setMarkers) {
        host_.setMarkers(clipId, TrackerResults::replaceMarkers(clip->markers, nodeId, markers));
    }
}

void CameraTrackingController::finished(const CameraTrackRunResult& result, const QString& error) {
    const int clipId = runClipId_;
    const int nodeId = runNodeId_;
    runClipId_ = -1;
    runNodeId_ = -1;
    const TimelineClip* clip = host_.clip ? host_.clip(clipId) : nullptr;
    if (!error.isEmpty() || !clip || !clip->effects || clip->effects->indexOfNode(nodeId) < 0) {
        lastStatus_ = error.isEmpty() ? tr("The clip or the tracker was removed during the analysis; the result was "
                                           "dropped.")
                                      : tr("Analysis failed: %1").arg(error);
        notify(lastStatus_);
        refreshPanel();
        return;
    }
    EffectStack stack = *clip->effects;
    const CameraTrackResults::Applied applied = CameraTrackResults::apply(&stack, nodeId, result.analysis);
    if (nodeId == nodeId_ && clipId == clipId_) {
        notes_ = result.notes;
    }
    if (result.cancelled) {
        lastStatus_ = tr("Canceled: %1 frames tracked, %2 from the cache. Analyze continues from here.")
                          .arg(result.computed)
                          .arg(result.reused);
    } else {
        lastStatus_ = tr("Done: %1 frames tracked, %2 from the cache%3; %4 of %5 frames solved, %6 px.")
                          .arg(result.computed)
                          .arg(result.reused)
                          .arg(result.solved ? tr(", solved again") : tr(", solve from the cache"))
                          .arg(applied.solved)
                          .arg(applied.frames)
                          .arg(applied.error, 0, 'f', 2);
    }
    if (host_.setEffects) {
        host_.setEffects(clipId, stack);
    }
    if (!result.cancelled) {
        applyMarkers(clipId, nodeId, applied.markers);
    }
    notify(lastStatus_);
    refreshPanel();
    if (host_.overlayChanged) {
        host_.overlayChanged();
    }
}

void CameraTrackingController::clear() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return;
    }
    EffectStack stack = *clip->effects;
    if (!CameraTrackResults::clear(&stack, nodeId_)) {
        return;
    }
    lastStatus_.clear();
    notes_.clear();
    const int clipId = clipId_;
    const int nodeId = nodeId_;
    if (host_.setEffects) {
        host_.setEffects(clipId, stack);
    }
    applyMarkers(clipId, nodeId, {});
    refreshPanel();
    if (host_.overlayChanged) {
        host_.overlayChanged();
    }
}

void CameraTrackingController::bake() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return;
    }
    EffectStack stack = *clip->effects;
    const CameraTrackResults::Bake baked = CameraTrackResults::bake(&stack, nodeId_, pictureAspect());
    if (!baked.ok) {
        notify(tr("Nothing to bake: solve the camera and wire it into a Camera 3D first."));
        return;
    }
    lastStatus_ = tr("Baked %1 keys into %2 camera(s); they now keep the motion without the tracker%3. Undo Bake "
                     "restores them (%4 bake(s) to undo, saved with the project).")
                      .arg(baked.keys)
                      .arg(baked.cameras)
                      .arg(baked.lens ? tr(" and the solved lens distortion (Manual)") : QString())
                      .arg(CameraTrackResults::undoableBakes(stack, nodeId_));
    if (host_.setEffects) {
        host_.setEffects(clipId_, stack);
    }
    notify(lastStatus_);
    refreshPanel();
}

void CameraTrackingController::undoBake() {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (isRunning() || !clip || !clip->effects) {
        return;
    }
    EffectStack stack = *clip->effects;
    const CameraTrackResults::UndoBake undone = CameraTrackResults::undoBake(&stack, nodeId_);
    if (!undone.ok) {
        refreshPanel();
        return;
    }
    lastStatus_ = tr("Bake undone: %1 camera(s) restored%2; %3 more bake(s) to undo.")
                      .arg(undone.restored)
                      .arg(undone.missing > 0 ? tr(" (%1 deleted since, skipped)").arg(undone.missing) : QString())
                      .arg(undone.remaining);
    if (host_.setEffects) {
        host_.setEffects(clipId_, stack);
    }
    notify(lastStatus_);
    refreshPanel();
}

void CameraTrackingController::pick(std::int32_t id) {
    picked_ = id;
    panel_->setPickedPoint(id);
    if (host_.overlayChanged) {
        host_.overlayChanged();
    }
}

void CameraTrackingController::assignPoint(int valueIndex) {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (picked_ < 0 || !clip || !clip->effects || isRunning()) {
        return;
    }
    EffectStack stack = *clip->effects;
    const int index = stack.indexOfNode(nodeId_);
    if (index < 0) {
        return;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    const int target = CameraTrackResults::pointValue(node, valueIndex);
    if (target < 0) {
        return;
    }
    std::vector<float> values = EffectCatalog::instance().find(node.effectId)->normalizedValues(node.values);
    values[static_cast<std::size_t>(target)] = static_cast<float>(picked_);
    // Ground points imply the "through points" ground mode.
    if (valueIndex == CameraTrackerValues::GroundA || valueIndex == CameraTrackerValues::GroundB ||
        valueIndex == CameraTrackerValues::GroundC) {
        values[static_cast<std::size_t>(CameraTrackerValues::Ground)] = static_cast<float>(CameraGroundMode::Points);
    }
    stack.setValues(index, std::move(values));
    QStringList notes;
    CameraTrackResults::realign(&stack, nodeId_, &notes);
    notes_ = notes;
    if (host_.setEffects) {
        host_.setEffects(clipId_, stack);
    }
    refreshPanel();
    if (host_.overlayChanged) {
        host_.overlayChanged();
    }
}
