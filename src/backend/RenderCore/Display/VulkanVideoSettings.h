#pragma once

#include <QtGlobal>

#include <memory>

#include "backend/Color/ColorLut3D.h"
#include "backend/Effects/Stack/EffectChain.h"

// Precision of the intermediate RGBA image that decoded video is converted
// into before display. Follows the timeline working bit depth.
enum class VulkanWorkingPrecision {
    Rgba8,
    Rgba16F,
    Rgba32F
};

// Whether a viewer shows an HDR output transform as HDR (10 bit): when the
// surface offers it and the screen is switched to it, never, or whenever the
// surface offers it. Without it HDR is rolled off to an 8 bit SDR picture.
enum class HdrScreen {
    Automatic,
    Never,
    Always
};

// Process-wide settings of the GPU video path. Thread-safe; the frame
// uploader picks changes up before its next conversion (serial changes).
class VulkanVideoSettings final {
public:
    static void setWorkingPrecision(VulkanWorkingPrecision precision);
    static VulkanWorkingPrecision workingPrecision();

    static void setHdrScreen(HdrScreen use);
    static HdrScreen hdrScreen();

    // Colour pipeline applied by the viewer (stage 0 in the fragment shader,
    // or as the first effect pass when effects are set) (input ->
    // working -> display/view, see ColorPipelineLuts); empty = identity.
    // Callers repaint a paused frame themselves.
    static void setColorPipeline(ColorPipelineLuts luts);
    static ColorPipelineLuts colorPipeline(quint64* serial);
    // Working-space effects of the viewer: compute passes the upload worker
    // runs after the conversion (stage 0 first, then the chain). Setting an
    // equal chain changes nothing; otherwise the serial changes and frames
    // are processed again. Empty = none (no extra pass).
    static void setWorkingEffects(EffectChain effects);
    static EffectChain workingEffects(quint64* serial = nullptr);
};
