#pragma once

#include "CompositionLayer.h"
#include "TransitionKind.h"

#include <QImage>
#include <QSize>

// One output frame as layers. Built per frame by the timeline (clip effects,
// clip grades, transition at a cut, timeline effects) and run by
// VulkanEffectProcessor (viewer and export) or composeReference() (CPU):
//
//   layer: picture of the file -> effects -> grade -> fades -> crop, opacity
//          -> one resampling onto the canvas (fit * transform)
//
//   primary   --+
//               +-> mix (transition) -> over `below` -> timeline effects
//   secondary --+
//
// Data window and display window (Geometry/PictureWindow.h): the stages of a
// layer run on the whole picture in its own raster, whatever its aspect ratio
// and pixel shape; the canvas cuts once, at the end, when the layer is
// resampled into it. One layer and many take the same way
// (CompositionProgram: Builder::layer).
//
// What lies on the tracks below shows where these leave room: `below` paints
// it on the canvas, and the picture goes over it with the blend mode of the
// primary, before the timeline effects.
//
// With `effectsOnCanvas` the raster of a layer is widened to cover the canvas
// too (LayerLook::window), in square pixels and no coarser than the picture:
// masks reach the letterbox, and nothing is cut or thrown away for it. The
// canvas is then always used, also by a clip without effects.
//
// Each layer (CompositionLayer) keeps its stages apart: the clip's VFX, the
// Color page's grade on top of them, the edit's fades. An inactive grade is
// empty and adds no pass.
//
// The canvas is the timeline resolution in the viewer and the output size
// in the export. It is used when there is a second layer or timeline
// effects, or when a layer lies on it in its own way (LayerLook); layers meet
// there, so effects of one never see the other.
// Without it (one layer, clip effects only, or no canvas known) the result
// keeps the source size and the caller fits it as before; the timeline
// effects then follow the clip effects (flattened()).
struct FrameComposition {
    CompositionLayer primary;
    EffectChain timeline;
    bool hasSecondary = false;
    CompositionLayer secondary;
    // Share of the second layer: 0 = primary only, 1 = secondary only.
    float secondaryWeight = 0.0F;
    // How the layers meet, and whether the secondary is the incoming clip
    // (directional kinds need to know; the dissolve does not).
    TransitionStyle transition; // lengths in pixels of the canvas
    // Progress of the transition per frame (motion blur).
    float transitionStep = 0.0F;
    bool secondaryIncoming = false;
    // The clips below, from the lowest up.
    struct Below {
        CompositionLayer layer;
        EffectMediaRequest source; // its picture; a media slot before those of the layer
        // A clip without a file (a composition): a clear picture of this size.
        QSize madeSize;

        bool isMade() const noexcept { return !madeSize.isEmpty(); }
        bool operator==(const Below& other) const {
            return layer == other.layer && source == other.source && madeSize == other.madeSize;
        }
    };
    std::vector<Below> below;
    QSize canvas;
    bool effectsOnCanvas = false;
    // The picture has another shape than the canvas and is shown with it, bars
    // and all (viewer; an encoder fits the picture in its last step anyway).
    bool framed = false;

    bool isLayered() const noexcept { return !below.empty() || primary.look.blend != MergeMode::Over; }

    bool usesCanvas() const noexcept {
        return !canvas.isEmpty() && (hasSecondary || !timeline.isEmpty() || effectsOnCanvas || framed || isLayered() ||
                                      !primary.look.isNeutral());
    }
    // Nothing to compute: the source is shown as is.
    bool isEmpty() const noexcept {
        return !usesCanvas() && primary.isEmpty() && timeline.isEmpty();
    }
    // The single-layer chain when !usesCanvas(): primary, then timeline.
    EffectChain flattened() const;
    // The media requests of the primary layer as the GPU and the CPU reference
    // run it: of flattened() without a canvas, else of primary.chain(), then
    // of `below`, then of `timeline`. (The partner's are secondary.chain().media().)
    std::vector<EffectMediaRequest> primaryMedia() const;

    // CPU reference with the GPU math. Working-space RGBA32F (straight
    // alpha) in; `secondary` is ignored without hasSecondary. The result
    // has the canvas size when usesCanvas(), else the primary's size.
    // `primaryMedia` / `secondaryMedia`: working-space pictures of the
    // layer chains' media slots (EffectChain::media(), MediaSource).
    QImage composeReference(const QImage& primary, const QImage& secondary = {},
                            const std::vector<QImage>& primaryMedia = {},
                            const std::vector<QImage>& secondaryMedia = {}) const;
    // `layer` over what is below it, `background` (canvas size), as kernel Merge.
    static QImage mergeReference(const QImage& layer, const QImage& background, MergeMode mode);
    // Of kernel Mix (TransitionProgram).
    std::vector<float> mixParameters() const;
    // The two layers joined on the CPU (`parameters` = mixParameters()).
    static QImage mixReference(const QImage& a, const QImage& b,
                               const std::vector<float>& parameters);

    bool operator==(const FrameComposition& other) const {
        return primary == other.primary && timeline == other.timeline &&
               hasSecondary == other.hasSecondary && secondary == other.secondary &&
               secondaryWeight == other.secondaryWeight && transition == other.transition &&
               transitionStep == other.transitionStep &&
               secondaryIncoming == other.secondaryIncoming && below == other.below && canvas == other.canvas &&
               effectsOnCanvas == other.effectsOnCanvas && framed == other.framed;
    }
    bool operator!=(const FrameComposition& other) const { return !(*this == other); }
};
