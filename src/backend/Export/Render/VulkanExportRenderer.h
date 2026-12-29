#pragma once

#include "backend/Color/ColorGpuShader.h"
#include "backend/Color/ColorLut3D.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Export/Format/ExportPixelLayout.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Effects/VulkanMaskCache.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class VulkanHostFramePool;
struct ColorTransformRequest;

// One source picture of an export frame: a decoded YUV frame (converted on
// the GPU with the viewer's shaders) or an image (stills,
// blended frames).
struct ExportFrameSource {
    std::shared_ptr<const VideoFrameDescriptor> video;
    QImage image;
    // `image` is already in the working space.
    bool workingSpace = false;

    bool isNull() const { return !video && image.isNull(); }
    bool isWorking() const {
        return workingSpace || (video && video->colorState == VideoFrameDescriptor::ColorState::Working);
    }
};

// One export frame as layers (FrameComposition): the primary picture, the
// cross-dissolve partner (used with composition.hasSecondary) and the
// effects. The canvas of a composition is always the output size.
// `primaryMedia` / `secondaryMedia`: the pictures of the media nodes of the
// layer chains, by slot (EffectChain::media()); a null source renders
// transparent.
struct ExportComposition {
    ExportFrameSource primary;
    ExportFrameSource secondary;
    FrameComposition composition;
    std::vector<ExportFrameSource> primaryMedia;
    std::vector<ExportFrameSource> secondaryMedia;
    // Numbers, no colours (a data layer): they come out as they are, without
    // the output transform, filtering or alpha.
    bool data = false;
};

struct ExportRenderSettings {
    QSize outputSize;
    // 8 -> QImage::Format_RGBA8888, 16 -> Format_RGBA64, 32 ->
    // Format_RGBA32FPx4 (unclamped float). Alpha is always straight.
    int outputBits = 8;
    // Keep alpha; areas outside the picture are transparent. Otherwise the
    // picture is composited over black and alpha is 1.
    bool alpha = false;
    // Stage 0 (input -> working) and 1 (working -> display/view or target
    // colour space) as OpenColorIO's own GPU shader: exact. Compiled at run
    // time; when that fails, configure() fails and the caller may retry with
    // the LUTs below.
    std::shared_ptr<const ColorGpuProgram> program;
    // The same stages baked into 3D LUTs (used without a program); null
    // stages are skipped.
    ColorPipelineLuts color;
    // Memory the decoder writes into: its frames are read in place. Frames
    // from anywhere else are copied into upload memory.
    std::shared_ptr<VulkanHostFramePool> framePool;

    // Frames for an encoder (submit()): the samples it takes. Needs
    // outputBits 16, or 32 for Model::Rgba.
    std::optional<ExportPixelLayout> layout;
    // Finished frames that may be held at a time (at most
    // IndexPool::Maximum): one being encoded, one waiting, plus what the
    // encoder keeps.
    int outputs = 3;
    // The samples stay in device memory another API imports
    // (ExportPlanes::sharedMemory) instead of being copied to host memory.
    bool shareOutputs = false;
    // Device memory the images of the effects may take; 0 = what the device
    // has free. Below their need the picture is computed in tiles.
    std::uint64_t effectMemory = 0;
};

// Renders export frames on the shared Vulkan device (VulkanContext), at
// every bit depth and with alpha:
//
//   source -> RGBA32F working image (YUV conversion on the GPU)
//          -> stage 0 -> working-space effects: compute passes of the frame's
//             composition (VulkanEffectProcessor): clip effects, fit into the
//             canvas, transition, timeline effects
//          -> fit into the frame (area filter / bilinear, premultiplied)
//          -> stage 1 -> quantize -> samples of the encoder (export_pack.comp)
//
// The colour stages are OpenColorIO's GPU shader, inserted into the export
// shader and compiled at run time (exact), or baked LUTs sampled with
// tetrahedral interpolation from float data (so 10..16-bit outputs are not
// limited by texture filtering).
//
// A frame is one submission; up to FramesInFlight are recorded or running
// at a time. Working images are shared by all of them (the GPU runs the
// frames one after the other), so frames in flight cost no VRAM; each has
// its own command buffer, descriptors and uploads.
//
// Threads: configure(), submit() and render() on one thread; finish() on
// one (other) thread; release() and interrupt() on any.
class VulkanExportRenderer final {
public:
    static constexpr int FramesInFlight = 3;

    // `queue`: where frames are submitted; that of whoever makes the device images
    // they read (the viewer's 3D renders: Upload).
    explicit VulkanExportRenderer(VulkanContext::Queue queue = VulkanContext::Queue::Graphics);
    ~VulkanExportRenderer();
    VulkanExportRenderer(const VulkanExportRenderer&) = delete;
    VulkanExportRenderer& operator=(const VulkanExportRenderer&) = delete;

    // Creates the pipelines on first use and uploads the LUTs. Not while
    // frames are in flight or held.
    bool configure(const ExportRenderSettings& settings, QString* error);
    // The same with the colour stages for `color`: OpenColorIO's GPU shader, else
    // the stages baked into LUTs.
    bool configure(ExportRenderSettings settings, const ColorTransformRequest& color, QString* error);

    // A frame on its way: `output` is held until release().
    struct Ticket {
        int slot = -1;
        int output = -1;
    };
    // Records and submits a frame; waits only while every slot or output is
    // taken. False with an empty error after interrupt().
    bool submit(const ExportComposition& frame, Ticket* ticket, QString* error);
    // Waits for the GPU and gives the samples (settings.layout). In the
    // order of submit(), once per ticket.
    bool finish(const Ticket& ticket, ExportPlanes* planes, QString* error);
    void release(int output) noexcept;
    // Ends a waiting submit() and all later ones.
    void interrupt() noexcept;

    // submit() and finish() in one, as an image (settings without layout).
    bool render(const ExportComposition& frame, QImage* output, QString* error);
    // One picture with one chain of effect passes (no canvas, no partner).
    bool render(const ExportFrameSource& source, const EffectChain& effects,
                QImage* output, QString* error);
    // A chain that starts from its media (EffectChain::media(), by slot) as an
    // image that stays on the device: working space, straight alpha, of the size of
    // the first medium, else `fallback`. Submitted, not waited for: complete for
    // later submissions to the same queue. Its memory is used again when the last
    // reference goes. Not mixed with submit() on one renderer.
    std::shared_ptr<const DeviceImage> renderPicture(const std::vector<ExportFrameSource>& media, const EffectChain& chain,
                                                     const QSize& fallback, QString* error);
    QString deviceName() const;
    // "OpenColorIO shader", "3D LUT 129^3" or "none" for the configured stages.
    QString colorPath() const;
    // Masks read from VRAM instead of rendered again (VulkanMaskCache).
    VulkanMaskCache::Statistics maskCacheStatistics() const;

private:
    class Impl;
    std::shared_ptr<Impl> impl_; // shared with the pictures it lent out
};
