#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Time/RationalTime.h"
#include "backend/FrameAnalysis/FootageMask.h"
#include "backend/Tracking/Analysis/AnalysisWorker.h"

#include <QObject>
#include <QString>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

class TrackerPanel;

// Runs the analysis of a Camera Tracker (2D) node for the editor: builds the job
// from the clip and the node (TrackerResults::buildJob), runs it on an
// AnalysisWorker with its own decoder (LumaFrameReader), shows the progress
// in the TrackerPanel and, when it ends, writes the result into the clip's
// node graph (cache, keys, auto-crop) and its markers. A cancelled run keeps
// what was measured as cache. While it runs the editor stays usable; if the
// clip or node disappears in the meantime, the result is dropped.
class TrackingController final : public QObject {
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
        // Writes a new graph / new markers of a clip.
        std::function<void(int clipId, const EffectStack& stack)> setEffects;
        std::function<void(int clipId, std::vector<ClipMarker> markers)> setMarkers;
        std::function<void(const QString& message)> status;
        // The preview vectors changed (viewer overlay).
        std::function<void()> previewChanged;
    };

    TrackingController(TrackerPanel* panel, Host host, QObject* parent = nullptr);
    ~TrackingController() override;

    // The tracker node the panel works on (clip, node id); -1 = none.
    void setTarget(int clipId, int nodeId);
    bool isRunning() const;
    void analyze();
    void cancel();
    // Another project is open: what still runs is of the last one.
    void projectChanged();
    void reapply();
    void clear();

    // Measured vectors of `sourceFrame` of the target node (motion space),
    // empty if none.
    std::vector<PreviewVector> previewAt(std::int64_t sourceFrame) const;
    bool showVectors() const noexcept { return showVectors_; }

private:
    void refreshPanel();
    QString summary(const EffectInstance& node) const;
    const EffectInstance* targetNode(const EffectStack** stack = nullptr) const;
    void finished(const TrackRunResult& result, const QString& error);
    void applyMarkers(int clipId, int nodeId, const std::vector<ClipMarker>& markers);

    TrackerPanel* panel_ = nullptr;
    Host host_;
    AnalysisWorker<TrackProgress, TrackRunResult> worker_;
    int clipId_ = -1;
    int nodeId_ = -1;
    // The running job's clip / node.
    int runClipId_ = -1;
    int runNodeId_ = -1;
    bool showVectors_ = true;
    QString lastStatus_;
    // Preview vectors of the last run, per (clip, node).
    int previewClipId_ = -1;
    int previewNodeId_ = -1;
    std::map<std::int64_t, std::vector<PreviewVector>> preview_;
};
