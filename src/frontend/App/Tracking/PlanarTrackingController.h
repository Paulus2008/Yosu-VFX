#pragma once

#include "TrackingController.h"
#include "backend/Tracking/Analysis/AnalysisWorker.h"
#include "backend/Tracking/Analysis/PlanarAnalyzer.h"

#include <QObject>
#include <QString>

#include <optional>

class PlanarTrackerPanel;

// Runs the Planar Tracker for the editor, like TrackingController does for the
// global one: the job from clip and node, an AnalysisWorker with its own
// decoder, progress in the panel, the result as keys in the clip's graph.
class PlanarTrackingController final : public QObject {
public:
    using Host = TrackingController::Host;

    PlanarTrackingController(PlanarTrackerPanel* panel, Host host, QObject* parent = nullptr);

    static bool isPlanarTracker(const EffectInstance& node);
    // The job for node `nodeId`: the corners at its reference frame, or at
    // `playhead` (a source frame) if it has none yet. Nothing if the node is no
    // planar tracker of `stack`.
    static std::optional<PlanarJob> jobOf(const EffectStack& stack, int nodeId, const TimelineClip& clip, std::int64_t playhead,
                                          const FootageMask::Footage& footage);
    // A Bézier mask wired into the occluder port. False if there is one.
    static bool addMask(EffectStack* stack, int nodeId);
    // A Corner Pin with the keys of the tracker, beside it in the graph.
    static bool exportPin(EffectStack* stack, int nodeId);

    // The node the panel works on (-1: none) and the playhead on its clip.
    void setTarget(int clipId, int nodeId, std::int64_t playhead);
    bool isRunning() const { return worker_.isRunning(); }
    void analyze();
    void cancel() { worker_.cancel(); }
    // Another project is open: what still runs is of the last one.
    void projectChanged() {
        cancel();
        runClipId_ = -1; // finished() drops the result
    }
    void clear();

private:
    const EffectInstance* targetNode() const;
    // Runs `change` on a copy of the graph and hands it back if it says so.
    template <typename Change>
    bool edit(int clipId, Change&& change);
    void refreshPanel();
    void say(const QString& message);
    void finished(const PlanarRunResult& result, const QString& error);

    PlanarTrackerPanel* panel_ = nullptr;
    Host host_;
    AnalysisWorker<TrackProgress, PlanarRunResult> worker_;
    int clipId_ = -1;
    int nodeId_ = -1;
    std::int64_t playhead_ = 0;
    int runClipId_ = -1;
    int runNodeId_ = -1;
    QString lastStatus_;
};
