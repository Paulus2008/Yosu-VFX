#include "TrackingController.h"

#include "TrackerPanel.h"
#include "TrackerResults.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Tracking/Analysis/LumaFrameReader.h"
#include "backend/Tracking/Model/TrackerParameters.h"

TrackingController::TrackingController(TrackerPanel* panel, Host host, QObject* parent)
    : QObject(parent), panel_(panel), host_(std::move(host)),
      worker_(
          [this](const TrackProgress& progress) {
              if (clipId_ == runClipId_ && nodeId_ == runNodeId_) {
                  panel_->setRunning(progress.done, progress.total, progress.computed, progress.reused);
              }
          },
          [this](const TrackRunResult& result, const QString& error) { finished(result, error); }) {
    panel_->setHandlers({[this] { analyze(); }, [this] { cancel(); }, [this] { reapply(); },
                         [this] { clear(); },
                         [this](bool on) {
                             showVectors_ = on;
                             if (host_.previewChanged) {
                                 host_.previewChanged();
                             }
                         }});
    showVectors_ = panel_->showVectors();
    refreshPanel();
}

TrackingController::~TrackingController() = default;

void TrackingController::setTarget(int clipId, int nodeId) {
    if (clipId == clipId_ && nodeId == nodeId_) {
        if (!isRunning()) {
            refreshPanel(); // the node's values may have changed
        }
        return;
    }
    clipId_ = clipId;
    nodeId_ = nodeId;
    lastStatus_.clear(); // the status of another node
    refreshPanel();
}

bool TrackingController::isRunning() const {
    return worker_.isRunning();
}

const EffectInstance* TrackingController::targetNode(const EffectStack** stack) const {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return nullptr;
    }
    const int index = clip->effects->indexOfNode(nodeId_);
    if (index < 0) {
        return nullptr;
    }
    const EffectInstance& node = clip->effects->instances()[static_cast<std::size_t>(index)];
    if (!TrackerResults::isTracker(node)) {
        return nullptr;
    }
    if (stack) {
        *stack = clip->effects.get();
    }
    return &node;
}

QString TrackingController::summary(const EffectInstance& node) const {
    if (!node.track || node.track->isEmpty()) {
        // A refused or failed run says why (it was hidden behind this line).
        const QString text = tr("Not analyzed yet. Wire the shot into Source (open = Media In), set the region "
                                "(viewer handles), the model and the options, then Analyze.");
        return lastStatus_.isEmpty() ? text : text + QLatin1Char('\n') + lastStatus_;
    }
    const MotionTrack& track = *node.track;
    int low = 0;
    int cuts = 0;
    double confidence = 0.0;
    for (const TrackSample& sample : track.samples) {
        low += sample.has(TrackFlags::LowConfidence) ? 1 : 0;
        cuts += sample.has(TrackFlags::SceneCut) ? 1 : 0;
        confidence += sample.confidence;
    }
    const double mean = confidence / static_cast<double>(track.samples.size());
    QString text = tr("%1 frames analyzed (%2 model), mean confidence %3%.")
                       .arg(track.samples.size())
                       .arg(QString::fromLatin1(motionModelId(track.model)))
                       .arg(qRound(mean * 100.0));
    if (low > 0 || cuts > 0) {
        text += QLatin1Char(' ') +
                tr("%1 low-confidence frames (interpolated), %2 scene cuts (held).").arg(low).arg(cuts);
    }
    if (!lastStatus_.isEmpty()) {
        text += QLatin1Char('\n') + lastStatus_;
    }
    return text;
}

void TrackingController::refreshPanel() {
    if (isRunning()) {
        return;
    }
    const EffectInstance* node = targetNode();
    panel_->setEnabled(node != nullptr);
    if (!node) {
        panel_->setIdle(false, tr("Select a Camera Tracker (2D) node."));
        return;
    }
    panel_->setIdle(node->track && !node->track->isEmpty(), summary(*node));
}

void TrackingController::analyze() {
    if (isRunning()) {
        return;
    }
    const EffectStack* stack = nullptr;
    const EffectInstance* node = targetNode(&stack);
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!node || !clip) {
        refreshPanel();
        return;
    }
    const FrameRate rate = host_.timelineRate ? host_.timelineRate() : FrameRate(24, 1);
    TrackJob job;
    LumaFrameReader::Options options;
    QString reason;
    if (!TrackerResults::buildJob(*stack, nodeId_, *clip, rate, host_.footageOf(clipId_), &job) ||
        !TrackerResults::footageReader(*stack, nodeId_, *clip, rate,
                                       host_.conversion ? host_.conversion() : FrameRateConversion::Nearest,
                                       host_.mediaTimebases ? host_.mediaTimebases() : QHash<QString, MediaTimebase>{},
                                       &options, &reason)) {
        lastStatus_ = reason.isEmpty() ? tr("This node cannot be analyzed.") : reason;
        if (host_.status) {
            host_.status(lastStatus_);
        }
        refreshPanel();
        return;
    }
    job.sourceName = options.path;
    options.analysisHeight = job.settings.analysisHeight;
    const float minimumConfidence =
        TrackerSettings::keys(EffectCatalog::instance()
                                  .find(node->effectId)
                                  ->normalizedValues(node->valuesAt(job.firstFrame)))
            .minimumConfidence;
    auto factory = [options](QString* error) { return TrackerResults::openFootage(options, error); };
    const int total = static_cast<int>(job.lastFrame - job.firstFrame + 1);
    const bool started = worker_.start(
        [job = std::move(job), minimumConfidence](TrackFrameSource& source, const std::atomic<bool>* cancel,
                                                  const auto& report) {
            return runTrackAnalysis(job, source, cancel, report, minimumConfidence);
        },
        std::move(factory));
    if (!started) {
        return;
    }
    runClipId_ = clipId_;
    runNodeId_ = nodeId_;
    lastStatus_.clear();
    panel_->setRunning(0, total, 0, 0);
    if (host_.status) {
        host_.status(tr("Analyzing the motion of %1…")
                         .arg(MediaAddress::displayName(options.path)));
    }
}

void TrackingController::cancel() {
    worker_.cancel();
}

void TrackingController::projectChanged() {
    cancel();
    runClipId_ = -1; // finished() drops the result
    runNodeId_ = -1;
}

void TrackingController::applyMarkers(int clipId, int nodeId,
                                      const std::vector<ClipMarker>& markers) {
    const TimelineClip* clip = host_.clip ? host_.clip(clipId) : nullptr;
    if (clip && host_.setMarkers) {
        host_.setMarkers(clipId, TrackerResults::replaceMarkers(clip->markers, nodeId, markers));
    }
}

void TrackingController::finished(const TrackRunResult& result, const QString& error) {
    const int clipId = runClipId_;
    const int nodeId = runNodeId_;
    runClipId_ = -1;
    runNodeId_ = -1;
    const TimelineClip* clip = host_.clip ? host_.clip(clipId) : nullptr;
    if (!error.isEmpty() || !clip || !clip->effects ||
        clip->effects->indexOfNode(nodeId) < 0) {
        lastStatus_ = error.isEmpty()
            ? tr("The clip or the tracker node was removed during the analysis; the result was "
                 "dropped.")
            : tr("Analysis failed: %1").arg(error);
        if (host_.status) {
            host_.status(lastStatus_);
        }
        refreshPanel();
        return;
    }
    EffectStack stack = *clip->effects;
    const TrackerResults::Applied applied =
        TrackerResults::apply(&stack, nodeId, result.track, result.cancelled);
    previewClipId_ = clipId;
    previewNodeId_ = nodeId;
    preview_ = result.preview;
    if (result.cancelled) {
        lastStatus_ = tr("Canceled: %1 frames measured, %2 from the cache. Analyze continues "
                         "from here.")
                          .arg(result.computed)
                          .arg(result.reused);
    } else {
        lastStatus_ = tr("Done: %1 frames measured, %2 from the cache, %3 keys written, "
                         "%4 markers.")
                          .arg(result.computed)
                          .arg(result.reused)
                          .arg(applied.keys)
                          .arg(applied.markers.size());
    }
    if (host_.setEffects) {
        host_.setEffects(clipId, stack);
    }
    if (!result.cancelled) {
        applyMarkers(clipId, nodeId, applied.markers);
    }
    if (host_.status) {
        host_.status(lastStatus_);
    }
    refreshPanel();
    if (host_.previewChanged) {
        host_.previewChanged();
    }
}

void TrackingController::reapply() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return;
    }
    EffectStack stack = *clip->effects;
    const TrackerResults::Applied applied = TrackerResults::reapply(&stack, nodeId_);
    if (!applied.ok) {
        return;
    }
    const int clipId = clipId_;
    const int nodeId = nodeId_;
    lastStatus_ = tr("%1 keys written from the cached analysis, %2 markers.")
                      .arg(applied.keys)
                      .arg(applied.markers.size());
    if (host_.setEffects) {
        host_.setEffects(clipId, stack);
    }
    applyMarkers(clipId, nodeId, applied.markers);
    refreshPanel();
}

void TrackingController::clear() {
    if (isRunning()) {
        return;
    }
    const TimelineClip* clip = host_.clip ? host_.clip(clipId_) : nullptr;
    if (!clip || !clip->effects) {
        return;
    }
    EffectStack stack = *clip->effects;
    if (!TrackerResults::clear(&stack, nodeId_)) {
        return;
    }
    const int clipId = clipId_;
    const int nodeId = nodeId_;
    lastStatus_.clear();
    if (previewClipId_ == clipId && previewNodeId_ == nodeId) {
        preview_.clear();
    }
    if (host_.setEffects) {
        host_.setEffects(clipId, stack);
    }
    applyMarkers(clipId, nodeId, {});
    refreshPanel();
    if (host_.previewChanged) {
        host_.previewChanged();
    }
}

std::vector<PreviewVector> TrackingController::previewAt(std::int64_t sourceFrame) const {
    if (previewClipId_ != clipId_ || previewNodeId_ != nodeId_) {
        return {};
    }
    const auto found = preview_.find(sourceFrame);
    return found == preview_.end() ? std::vector<PreviewVector>() : found->second;
}
