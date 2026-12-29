#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Effects/Grading/GradeCompare.h"

#include <QSize>

#include <functional>

// Builds the FrameComposition of one timeline frame from the model: the
// effects, grade and fades of the clip(s) at the frame (clip-relative time), the cross
// dissolve share and the timeline effects. The viewer and the export use
// the same function, so both show the same frame.
namespace TimelineComposer {

// Effect time of `clip` at timeline `frame`: frames since the clip start,
// clamped into the clip (dissolve partners outside their range hold the
// first/last frame's effect state); total = the clip length; sourceFrame =
// the clip's in-point plus that (time base of keyframes and media nodes).
// `picture`: the size its effects run on (empty = unknown); `rate`, `timelineSize`: of
// the timeline.
EffectContext clipContext(const TimelineClip& clip, int frame, const QSize& picture = {},
                          const FrameRate& rate = {}, const QSize& timelineSize = {});

// What the effects need to know about the project and the source pictures.
struct Format {
    FrameRate rate{24, 1};
    // Timeline setting "Effects canvas": the effects of a layer reach the
    // whole timeline format (LayerLook::window). Values in px are then px of
    // the timeline resolution, whatever the source or the output size.
    bool effectsOnCanvas = false;
    QSize timelineSize;
    // Viewer resolution 1, 2 or 4 (VideoFrameDescriptor::previewScale): the
    // pictures and the canvas are that much smaller, values in px with them.
    int previewScale = 1;
    bool draft = false; // simulations as their preview says (EffectContext::draft)
    // The working space is scene-linear (GradeFrame::linear).
    bool linear = true;
    // Of the colour pipeline (ColorManagement::workingIdentity): with `effectsOnCanvas`
    // it names the bakes of VFX containers (EffectContext::pictures).
    std::uint64_t working = 0;
    std::uint64_t pictures() const noexcept { return working * 2 + (effectsOnCanvas ? 1 : 0); }
    // The viewer shows the key of this stage of the clip's grade (GradeFrame::keyOf).
    int keyClip = -1;
    int keyStage = -1;
    // Own sizes of the layers' pictures (empty = the canvas).
    QSize primarySize;
    QSize secondarySize;
    // The whole picture of a file as shown, in its own pixels (null or empty =
    // unknown): its shape decides how it lies on the canvas.
    std::function<PictureShape(const QString& path)> picture;
};

// The frame of a media node's picture: `request.frame` (timeline rate, see
// EffectMediaRequest) as exact time, mapped onto the media's own rate with
// the timeline's rule for other rates (Hold / Nearest / Blend), as the
// frames of a clip. Viewer and export use it, so both pick the same frame.
SourceFrameMapping mediaFrame(const EffectMediaRequest& request, const FrameRate& timelineRate,
                              const MediaTimebase& media, FrameRateConversion conversion);

// `canvas`: the output size (export).
FrameComposition compose(const TimelineFrameLayers& layers, int frame, int totalFrames,
                         const EffectStack& timelineEffects, const QSize& canvas,
                         const Format& format = {});

// The viewer shows the display window, the shape of the timeline, whatever the
// shape of the clip: moving a clip never changes the frame it moves in, and
// the export has the same. A lone picture of that shape stays as it is, in its
// own pixels and without a pass (the canvas is then `primarySize`, also in a
// transition); anything else lies on a canvas of the timeline format.
// Without format.timelineSize the canvas is the primary picture.
// `compare` changes only how the clip grades run here (before / after /
// split on the Color page); `simplified` is the viewer's Simplified render
// type (EffectChain::simplified(): primitive sampling and 3D shading). The
// export never sees either.
FrameComposition composeForViewer(const TimelineFrameLayers& layers, int frame, int totalFrames,
                                  const EffectStack& timelineEffects, const QSize& primarySize,
                                  const GradeCompare& compare = {}, bool simplified = false,
                                  Format format = {});

// The samples `clip` hands to Media Out, as the one media request of the chain; none
// if there are none. As the graph has them: without grade, look, fades and
// timeline effects.
EffectChain composeDeep(const TimelineClip& clip, int frame, const QSize& canvas, const Format& format);

// The Node Viewer (Effects page): `clip` at timeline `frame` with the graph
// `viewed` (NodeView::graph, Media Out on the viewed node) instead of its
// own, and nothing after it (fades, transition partner, timeline effects; a
// grade only if one is given): the picture of one node, in the viewer's size and
// render type.
FrameComposition composeNodeView(const TimelineClip& clip, const EffectStack& viewed, int frame,
                                 const QSize& primarySize, bool simplified, const Format& format = {},
                                 const std::shared_ptr<const ColorGrade>& grade = nullptr);

// One layer of `clip` for a file (`tapped`: its graph with that layer at Media
// Out, layerTap()): where the clip lies on the canvas and nothing after its
// graph, not even its opacity.
FrameComposition composeLayer(const TimelineClip& clip, const EffectStack& tapped, int frame,
                              const QSize& canvas, const Format& format);

// True if the picture of `frame` changes with the frame number although the
// source does not (transitions, animated grain, dissolves).
bool isTimeDependent(const TimelineFrameLayers& layers, const EffectStack& timelineEffects);

} // namespace TimelineComposer
