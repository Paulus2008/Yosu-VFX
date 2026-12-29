#pragma once

#include "ColorLut3D.h"
#include "ColorGpuShader.h"

#include <QHash>
#include <QImage>
#include <QString>
#include <QStringList>

#include <memory>

// The colour pipeline, in this order (see docs/ARCHITECTURE.md):
//
//   1. input:   decoded media in its own encoding (camera log, Rec.709, ...)
//   2. working: input -> working colour space (scene-linear float, never
//               clamped: highlights, HDR, glow above 1.0 survive)
//   3. effects: the effect/compositing stack runs in the working space
//   4. output:  working -> display/view (viewer), or working -> a target
//               colour space (export, outputColorSpace set)
//
// Empty names fall back to the defaults of the active config.
struct ColorTransformRequest {
    QString inputColorSpace;
    QString workingColorSpace;
    QString display;
    QString view;
    // Export target: empty = the viewer's display/view transform; otherwise
    // the working space is converted to this colour space (e.g. ACES2065-1).
    QString outputColorSpace;
    // Process in 32-bit float instead of 8-bit integer buffers.
    bool floatPrecision = false;
    // Last step of the output: the broadcast legalizer.
    SignalLimit limit = SignalLimit::Off;
};

// Thin wrapper around OpenColorIO. The config is $OCIO when set and valid,
// otherwise the built-in "studio-config-latest" shipped with OCIO. When the
// application is built without OpenColorIO, the lists contain a small fixed
// set of names and transforms are the identity.
class ColorManagement final {
public:
    static ColorManagement& instance();

    ColorManagement(const ColorManagement&) = delete;
    ColorManagement& operator=(const ColorManagement&) = delete;

    bool isOcioAvailable() const noexcept;
    QString ocioVersion() const;
    QString configDescription() const;
    QString lastError() const;

    QStringList colorSpaces() const;
    QStringList displays() const;
    QStringList views(const QString& display) const;

    QString defaultInputColorSpace() const;
    QString defaultWorkingColorSpace() const;
    QString defaultDisplay() const;
    QString defaultView(const QString& display) const;

    // Replaces empty or unknown names by the config defaults.
    ColorTransformRequest resolved(const ColorTransformRequest& request) const;

    // True if the resolved transform changes pixel values.
    bool isIdentity(const ColorTransformRequest& request) const;
    // Scene-linear colour space (OCIO reference space scene)? Selects the
    // log2 shaper for LUT stages that start in this space.
    bool isLinear(const QString& colorSpace) const;
    // What the values are after the output transform and in the working space.
    VideoSignal outputSignal(const ColorTransformRequest& request) const;
    // The light an HDR view is made for, by its name ("... 1000 nits ..."); 1000 without one.
    float outputPeakNits(const ColorTransformRequest& request) const;
    VideoSignal workingSignal(const ColorTransformRequest& request) const;
    // Of the working space of `request`, the default one included. Looked up once for each
    // pair of spaces: every edit asks for it.
    struct Working {
        bool linear = false;
        // What pictures in the working space depend on: the config, the space, and how
        // footage gets into it.
        std::uint64_t identity = 0;
    };
    Working working(const ColorTransformRequest& request) const;

    // Pipeline stage 2: input -> working space. Always returns
    // RGBA32FPx4 (straight alpha), unclamped; the effect stack runs on it.
    QImage toWorking(const QImage& image, const ColorTransformRequest& request,
                     QString* error = nullptr) const;
    // Pipeline stage 4: working image (RGBA32FPx4) -> display/view or the
    // target colour space. deep = RGBA64 output, otherwise RGBA8888;
    // floatOutput = keep RGBA32FPx4 (values above 1.0 survive).
    QImage toOutput(const QImage& working, const ColorTransformRequest& request,
                    bool deep, QString* error = nullptr, bool floatOutput = false) const;

    // Applies the transform to a copy of the image. Returns the input image
    // unchanged when OCIO is unavailable or the transform fails; *error then
    // holds the reason.
    // 8-bit images come back as RGBA8888 (float math when floatPrecision is
    // set); 16-bit and float images are processed in float and come back as
    // RGBA64, so deep exports keep their precision.
    QImage apply(const QImage& image, const ColorTransformRequest& request,
                 QString* error = nullptr) const;

    // Bakes stages 2 and 4 into two shaped 3D LUTs for the GPU (see
    // ColorPipelineLuts). Each stage samples its own input domain through a
    // shaper: log2 over 2^-12..2^10 for scene-linear spaces, linear over
    // -0.125..1.5 otherwise, so the working space is never clipped to
    // [0, 1]. Identity stages are null.
    ColorPipelineLuts bakePipeline(const ColorTransformRequest& request,
                                   int size = ColorLut3D::DefaultSize,
                                   QString* error = nullptr) const;

    // Stages 2 and 4 as OpenColorIO GPU shaders (GLSL for Vulkan): exact,
    // unlike the baked LUTs. Stage resources use descriptor sets 1 and 2.
    // Identity stages are marked as such; false (and *error) if OCIO fails.
    bool gpuProgram(const ColorTransformRequest& request, ColorGpuProgram* program,
                    QString* error = nullptr) const;

private:
    ColorManagement();
    ~ColorManagement();

    // processorOut points to an OCIO::ConstCPUProcessorRcPtr; kept untyped so
    // this header does not depend on OpenColorIO.
    enum class Stage {
        Complete,      // input -> output in one optimized processor
        InputToWorking,
        WorkingToOutput
    };
    bool processorFor(const ColorTransformRequest& resolvedRequest, Stage stage,
                      bool floatPrecision, void* processorOut,
                      QString* error) const;
    std::shared_ptr<const ColorLut3D> bakeStage(const ColorTransformRequest& resolvedRequest,
                                                Stage stage, const ColorLutShaper& shaper,
                                                int size, QString* error) const;

    class Impl;
    std::unique_ptr<Impl> impl_;
};
