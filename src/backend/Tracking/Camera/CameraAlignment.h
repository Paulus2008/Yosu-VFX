#pragma once

#include "CameraTrackData.h"
#include "CameraTrackerParameters.h"

#include <QStringList>

// World alignment of a solved camera track (phase 3): each segment's own
// frame (first keyframe at the origin, baseline 1) is moved, rotated and
// scaled into the scene world (+Y up, metres) by a similarity transform:
//
//  - Ground: Auto fits the dominant plane of the segment's 3D points
//    (RANSAC + least squares), Points uses the plane through points A, B,
//    C; it becomes Y = 0 with the cameras above it. Off keeps the first
//    camera's up as +Y.
//  - Origin: the marked point (on the ground: its foot point), else the
//    foot point of the first camera (Ground off: the first camera).
//  - Axis: +X towards the marked point, else along the first camera's right.
//  - Scale: the distance of the two scale points, else the first camera's
//    height above the ground (Camera Height), else a median point depth of
//    10 m.
//
// Object (Object Tracker (3D)): the origin is the marked point or the middle of
// the points, the axes are those of the first camera (X towards the marked
// point), the scale is that of the two points or puts the origin at Object
// Distance from the first camera. Each segment starts anew: after a cut or a
// dropout the axes of the object are those of the camera again.
//
// Pure function of the raw solve and the settings: quick, so changing the
// alignment never re-tracks or re-solves. Notes (a marked point that is not
// in a segment, a degenerate plane) go to *notes.
CameraTrackData alignCameraTrack(const CameraTrackData& raw, const CameraAlignSettings& settings,
                                 QStringList* notes = nullptr);
