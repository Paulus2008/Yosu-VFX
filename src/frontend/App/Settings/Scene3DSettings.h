#pragma once

#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Import/CoordinateConvention.h"
#include "backend/Scene3D/Model/Camera3D.h"
#include "backend/Scene3D/Render/ViewportOverlay.h"

#include <QJsonObject>
#include <QSize>

// Defaults of the 3D path. Three levels, like the timeline settings:
//  - program: the last accepted values (QSettings "scene3d/defaultSettings")
//    are the defaults of new projects,
//  - project: saved in the .yosuvfx file under "scene3d",
//  - node: the values of each 3D node (camera optics, transforms, render
//    precision "Settings default" or explicit) in the effect graph.
// The OCIO working space the renders are in is the timeline's
// (TimelineSettings::workingColorSpace); it is not repeated here.
struct Scene3DSettings {
    // Files without axis/unit metadata (OBJ), and an optional override for
    // all formats.
    CoordinateConvention importConvention;
    bool overrideFileConvention = false;
    bool computeMissingNormals = true;
    // Scenes without a camera.
    CameraOptics defaultCamera;
    // Viewer helpers drawn into 3D renders (never exported).
    bool showOverlays = true;
    ViewportOverlaySettings overlay;
    // Render 3D nodes set to "Settings default".
    Render3DOptions::Precision renderPrecision = Render3DOptions::Precision::Half;

    bool operator==(const Scene3DSettings& other) const;
    bool operator!=(const Scene3DSettings& other) const { return !(*this == other); }

    QJsonObject toJson() const;
    // Missing or invalid keys keep the defaults (older projects).
    static Scene3DSettings fromJson(const QJsonObject& object);
    // As last accepted in the settings dialog (QSettings): new projects.
    static Scene3DSettings lastAccepted();

    // The frame source settings for a render of `renderSize` (viewer:
    // timeline format with overlays; export: output format without).
    SceneFrameSource::Settings sourceSettings(const QSize& renderSize, bool viewer) const;
};
