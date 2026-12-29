#pragma once

#include "App/Project/TimelineComposer.h"
#include "App/Settings/Scene3DSettings.h"
#include "App/Timeline/TimelineModel.h"
#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Format/ExportFormat.h"

#include <QByteArray>
#include <QHash>
#include <QSize>
#include <QImage>
#include <QString>

// Everything a video export needs of the project, by value: the export reads
// it on its own threads.
struct VideoExportRequest {
    TimelineModel timeline; // clips and tracks
    QHash<QString, QImage> stillMedia;
    QHash<QString, PictureShape> pictures; // the whole ones, as shown
    QHash<QString, QString> mediaTypes;
    // Own rate and length of every video in the Media Bin (media nodes).
    QHash<QString, MediaTimebase> mediaTimebases;
    int totalFrames = 0;
    // Timeline timebase of all clip positions and of the output.
    FrameRate frameRate{24, 1};
    FrameRateConversion frameRateConversion = FrameRateConversion::Hold;
    // Timeline format: what px mean with effects on the canvas
    // (TimelineSettings::effectsOnCanvas).
    QSize timelineSize;
    bool effectsOnCanvas = false;
    // Normalized by the options dialog; codec-fixed values are already set.
    ExportFormat format;
    // Colour pipeline of the export: input -> working -> effects -> output.
    // color.outputColorSpace empty = the viewer's display/view (what the
    // viewer shows), otherwise that target colour space.
    ColorTransformRequest color;
    // Timeline effects (its grade included), evaluated per output frame;
    // clip effects and dissolves come with `timeline`. Compute passes on the GPU.
    EffectStack effects;
    // Strips, positions and layout of the timeline mix (as in playback).
    AudioMix audioMix;
    // 3D defaults of the project (Render 3D nodes; exported without helpers).
    Scene3DSettings scene3d;
    // The bake of a VFX container (EXR): each frame is what the graph of its clip puts
    // out, in the working space with straight alpha, without grade, look and transitions.
    bool bakesGraph = false;
    // Auto: GPU (VulkanExportRenderer) when a Vulkan device exists, else CPU.
    // Cpu: always the CPU path (exact OpenColorIO), e.g. for comparisons.
    enum class Renderer { Auto, Cpu };
    Renderer renderer = Renderer::Auto;
    // Of the project as it is (MainWindow::exportIdentity). Not empty: the file is written in
    // parts, and an export that stopped goes on (PartedVideoEncoder).
    QByteArray identity;
    static constexpr int MostParts = 99;
    int parts = 0; // of the same length, 0 = a new one every partSeconds
    double partSeconds = 120.0;
    static constexpr int MostTries = 99;
    int mostTries = 5; // from the same frame, then it gives up
    std::uint64_t mostHostBytes = std::uint64_t(3) << 30; // ExportPipelineSettings
};
