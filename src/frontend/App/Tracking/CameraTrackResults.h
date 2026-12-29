#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/FrameAnalysis/FootageMask.h"
#include "backend/Tracking/Camera/CameraTrackAnalyzer.h"

#include <QString>
#include <QStringList>

#include <vector>

// What the Camera Tracker (3D) and the Object Tracker (3D) do to a clip's graph, without widgets: the
// job of a node, storing an analysis (cache + solved camera + markers),
// re-aligning, clearing, and Bake to Keyframes into the Camera 3D nodes on
// its output (with undo). The controller, MainWindow and the tests use the
// same functions.
namespace CameraTrackResults {

inline const QString TrackerId = QStringLiteral("scene3d.cameraTracker");
inline const QString ObjectTrackerId = QStringLiteral("scene3d.objectTracker");
inline const QString CameraId = QStringLiteral("scene3d.camera");

// The Camera Tracker (3D) or the Object Tracker (3D): one analysis, the camera
// around the shot or around the object.
bool isTracker3D(const EffectInstance& node);
bool isObjectTracker(const EffectInstance& node);

// The analysis job of tracker `nodeId` over the whole clip: settings from
// the node, its mask (`footage`: what a mask that reads pictures gets), its
// cache. An Object Tracker takes the lens of the Camera 3D on its Camera input,
// for a picture of `pictureAspect`.
bool buildJob(const EffectStack& stack, int nodeId, const TimelineClip& clip, const FrameRate& timelineRate,
              float pictureAspect, const FootageMask::Footage& footage, CameraTrackJob* job);

// Where tracker `node` keeps the marked point the panel calls by its value
// index in CameraTrackerValues; -1: this tracker has no such point.
int pointValue(const EffectInstance& node, int cameraValue);

struct Applied {
    bool ok = false;
    int frames = 0;
    int solved = 0;
    int segments = 0;
    double error = 0.0; // RMS reprojection error, px
    std::vector<ClipMarker> markers; // cuts and gaps (owner = node id)
};
// Stores `analysis` in tracker `nodeId`; the markers describe its solve.
Applied apply(EffectStack* stack, int nodeId, CameraTrackAnalysis analysis);
// The solve moved into the world of the node's current alignment values
// (no tracking, no solving). False if nothing changed.
bool realign(EffectStack* stack, int nodeId, QStringList* notes = nullptr);
// Whether realign would change anything (a cheap check without copying).
bool needsRealign(const EffectStack& stack, int nodeId);
// True if the node's lens / solve settings differ from what was solved
// (Analyze re-solves without tracking again).
bool needsSolve(const EffectStack& stack, int nodeId, float pictureAspect);
bool clear(EffectStack* stack, int nodeId);
std::vector<ClipMarker> markers(const CameraTrackData& data, int nodeId);

// True while the solved track replaces the pose of Camera 3D `cameraNodeId`
// at `sourceFrame` (Follow, enabled tracker with a solve): a gizmo move of
// that camera would be overwritten, so the viewer refuses it.
bool trackDrivesPose(const EffectStack& stack, int cameraNodeId, std::int64_t sourceFrame);

// The Camera 3D nodes whose Track input is tracker `nodeId`.
std::vector<int> trackedCameras(const EffectStack& stack, int nodeId);
// Whether any 3D node takes the track of `nodeId`.
bool isRead(const EffectStack& stack, int nodeId);

// Bake to Keyframes: every Camera 3D on the tracker gets keys of translate,
// rotate (continuous angles) and focal length on the solved frames,
// reduced to the fewest keys within `tolerance` (metres; degrees x 10),
// and its Track Mode set to Baked, so it keeps the motion without the
// tracker. A solved lens distortion goes into the camera's Manual lens
// values (a camera on "From track"; Manual and Off stay as they are), so
// the baked camera renders with the same distortion. Keys of those values
// inside the solved range are replaced, keys outside it stay. Frames
// without a solve get no keys (interpolated by the neighbours).
//
// What the bake replaced is pushed onto the tracker's bake history
// (EffectInstance::bakeHistory, saved with the project): Undo Bake works
// after saving and loading and after other edits, step by step for
// several bakes.
struct Bake {
    bool ok = false;
    int cameras = 0;
    int keys = 0;
    bool lens = false; // a solved distortion was written as Manual lens values
};
Bake bake(EffectStack* stack, int nodeId, float pictureAspect, float tolerance = 1e-3F);

// Bakes of tracker `nodeId` that Undo Bake can take back.
int undoableBakes(const EffectStack& stack, int nodeId);
// Undo Bake: the newest bake of tracker `nodeId` is taken back. Only the
// values the bake changed are restored (static value and keys); other
// edits of the cameras since then stay. Cameras deleted since are skipped
// (`missing`). The step leaves the history either way.
struct UndoBake {
    bool ok = false;
    int restored = 0;
    int missing = 0;
    int remaining = 0; // steps left in the history
};
UndoBake undoBake(EffectStack* stack, int nodeId);

// What the solve says about the lens per segment (for the status): a
// nodal (tripod) segment whose focal length could not be solved, the start
// value used instead, or a focal length solved from the rotation alone.
QStringList lensNotes(const CameraTrackData& data);

} // namespace CameraTrackResults
