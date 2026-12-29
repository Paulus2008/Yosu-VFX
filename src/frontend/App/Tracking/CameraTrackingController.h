#pragma once

#include "App/Timeline/TimelineModel.h"
#include "CameraTrackOverlay.h"
#include "CameraTrackResults.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Tracking/Analysis/AnalysisWorker.h"
#include "backend/Tracking/Camera/CameraTrackAnalyzer.h"
#include "backend/Time/RationalTime.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class CameraTrackerPanel;

// Runs the Camera Tracker (3D) for the editor, like TrackingController for
// the 2D tracker: the job from the clip and the node
// (CameraTrackResults::buildJob), an AnalysisWorker with its own decoder,
// progress in the CameraTrackerPanel; at the end the analysis goes into the
// clip's graph and its markers. A cancelled run keeps the tracked frames.
// An edit of the alignment values re-aligns at once (no analysis); a
// changed lens or solve setting says so and re-solves on Analyze without
// tracking again. Bake to Keyframes and Undo Bake work on the Camera 3D
// nodes wired to the tracker.
class CameraTrackingController final : public QObject {
public:
    struct Host {
        std::function<const TimelineClip*(int clipId)> clip;
        std::function<FrameRate()> timelineRate;
        std::function<FrameRateConversion()> conversion;
        // Timebases of the bin media (a Media node at the tracker's Source).
        std::function<QHash<QString, MediaTimebase>()> mediaTimebases;
        // The footage of a path of the bin (empty: of the clip) for masks that read it.
        std::function<std::optional<AnalysisFootage>(int clipId, const QString& path)> footage;
        FootageMask::Footage footageOf(int clipId) const {
            return [find = footage, clipId](const QString& path) { return find ? find(clipId, path) : std::nullopt; };
        }
        std::function<float()> pictureAspect; // the render picture (width / height)
        std::function<void(int clipId, const EffectStack& stack)> setEffects;
        std::function<void(int clipId, std::vector<ClipMarker> markers)> setMarkers;
        std::function<void(const QString& message)> status;
        // The overlay must be refreshed (analysis, options, picked point).
        std::function<void()> overlayChanged;
    };

    CameraTrackingController(CameraTrackerPanel* panel, Host host, QObject* parent = nullptr);
    ~CameraTrackingController() override;

    void setTarget(int clipId, int nodeId);
    bool isRunning() const;
    void analyze();
    void cancel();
    // Another project is open: what still runs is of the last one.
    void projectChanged();
    void clear();
    void bake();
    void undoBake();
    void pick(std::int32_t id);
    void assignPoint(int valueIndex);

    std::int32_t pickedPoint() const noexcept { return picked_; }
    const CameraTrackOverlay::Options& overlayOptions() const noexcept { return options_; }

private:
    float pictureAspect() const { return host_.pictureAspect ? host_.pictureAspect() : 16.0F / 9.0F; }
    const EffectInstance* targetNode() const;
    void refreshPanel();
    QString summary(const EffectInstance& node) const;
    void finished(const CameraTrackRunResult& result, const QString& error);
    void applyMarkers(int clipId, int nodeId, const std::vector<ClipMarker>& markers);
    void notify(const QString& message);

    CameraTrackerPanel* panel_ = nullptr;
    Host host_;
    AnalysisWorker<CameraTrackProgress, CameraTrackRunResult> worker_;
    int clipId_ = -1;
    int nodeId_ = -1;
    int runClipId_ = -1;
    int runNodeId_ = -1;
    QString lastStatus_;
    QStringList notes_;
    std::int32_t picked_ = -1;
    CameraTrackOverlay::Options options_;
    // What the panel shows (refreshPanel): setTarget runs on every playhead
    // move, the panel is filled again only when graph, node or notes change.
    std::shared_ptr<const EffectStack> shownGraph_;
    int shownNode_ = -1;
    QStringList shownNotes_;
};
