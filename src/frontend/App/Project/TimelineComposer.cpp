#include "TimelineComposer.h"

#include "backend/Captions/CaptionPicture.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Grading/ColorGrade.h"

#include <algorithm>

namespace TimelineComposer {

EffectContext clipContext(const TimelineClip& clip, int frame, const QSize& picture,
                          const FrameRate& rate, const QSize& timelineSize) {
    const int duration = std::max(1, clip.durationFrames);
    const int local = std::clamp(frame - clip.startFrame, 0, duration - 1);
    EffectContext context;
    context.frame = local;
    context.totalFrames = duration;
    // Keyframes and media nodes run on the source's time line (timeline
    // rate), so a trimmed or split clip keeps them on the picture.
    context.sourceFrame = static_cast<qint64>(clip.sourceStartFrame) + local;
    context.rate = rate;
    context.timelineSize = timelineSize;
    context.retime = clip.retime;
    context.pictureSize = picture;
    context.clip = QString::fromStdString(clip.sourcePath);
    if (picture.width() > 0 && picture.height() > 0) {
        context.pictureAspect = static_cast<float>(picture.width()) / static_cast<float>(picture.height());
    }
    return context;
}

SourceFrameMapping mediaFrame(const EffectMediaRequest& request, const FrameRate& timelineRate,
                              const MediaTimebase& media, FrameRateConversion conversion) {
    if (!timelineRate.isValid() || !media.rate.isValid()) {
        return {};
    }
    const RationalTime time = timelineRate.timeOfFrame(std::max<std::int64_t>(0, request.frame));
    return mapToSourceFrame(time, media.rate, conversion, media.frameCount);
}

namespace {

PictureShape shapeOf(const Format& format, const TimelineClip* clip) {
    return clip && format.picture ? format.picture(QString::fromStdString(clip->sourcePath)) : PictureShape();
}

// The format of a picture of which a file of `source` pixels was decoded.
QSize formatSize(const PictureShape& shape, const QSize& source) {
    LayerLook look;
    look.margins = shape.marginShares();
    return look.formatIn(source).size();
}

// Pixels of `canvas` per pixel of the timeline format.
double canvasScale(const QSize& canvas, const Format& format) {
    return canvas.isEmpty() || format.timelineSize.isEmpty()
        ? 1.0 : static_cast<double>(canvas.height()) / format.timelineSize.height();
}

// Matte and plate nodes read the footage of the clip: by its name where the
// clip is not the picture the chain runs on, at the frame it really shows.
void nameFootage(const TimelineClip& clip, const FrameRate& rate, EffectChain* effects) {
    effects->nameFootage(QString::fromStdString(clip.sourcePath), [&clip, &rate](std::int64_t frame) {
        const RationalTime local = rate.timeOfFrame(frame - clip.sourceStartFrame);
        return std::max<std::int64_t>(0, rate.frameAt(clip.sourceTimeAt(local, rate)));
    });
}

// The stages of a clip on a picture of `source` pixels: its effects (VFX), its
// grade on top (skipped when off or neutral) and its fades (catalog fade
// effects, black), all in the raster of its LayerWindow; then how that lies on
// the canvas.
CompositionLayer clipLayer(const TimelineClip* clip, int frame, QSize source, const QSize& canvas, const Format& format) {
    CompositionLayer layer;
    if (!clip) {
        return layer;
    }
    if (source.isEmpty()) {
        source = canvas;
    }
    const PictureShape file = shapeOf(format, clip);
    const double perPixel = canvasScale(canvas, format);
    const std::int64_t sourceFrame = clipContext(*clip, frame).sourceFrame;
    LayerLook& look = layer.look;
    if (clip->look) {
        look = ClipLook::pictureAt(*clip->look, sourceFrame, format.timelineSize.isEmpty() ? source : format.timelineSize);
    }
    look.pixelAspect = file.pixelAspect;
    look.margins = file.marginShares();
    if (look.fit == MediaFit::Original) { // 1:1 with the pixels of the file, not of a smaller copy of it
        look.unit = perPixel * (file.isKnown() ? static_cast<double>(file.fileSize().height()) / source.height() : format.previewScale);
    }
    const bool onCanvas = format.effectsOnCanvas && !canvas.isEmpty();
    LayerWindow window = look.window(source, canvas, onCanvas);
    look.squeeze = static_cast<float>(window.squeeze);
    EffectContext context = clipContext(*clip, frame, window.format.size(), format.rate, format.timelineSize);
    context.pixelScale = static_cast<float>(onCanvas && !format.timelineSize.isEmpty()
                                                ? perPixel * window.raster.height() / window.onCanvas.height()
                                                : 1.0 / std::max(1, format.previewScale));
    context.draft = format.draft;
    context.pictures = format.pictures();
    if (clip->effects) {
        look.overscan = clip->effects->overscan(context);
        window = look.window(source, canvas, onCanvas);
    }
    if (const QRect shown = look.formatIn(window.picture.size()).translated(window.picture.topLeft()); shown.size() != window.raster) {
        const auto share = [](int part, int whole) { return static_cast<float>(part) / static_cast<float>(whole); };
        look.picture = {share(shown.x(), window.raster.width()), share(shown.y(), window.raster.height()),
                        share(shown.width(), window.raster.width()), share(shown.height(), window.raster.height())};
    }
    if (clip->effects) {
        layer.effects = clip->effects->chain(context);
        if (!clip->retime.isNeutral()) {
            nameFootage(*clip, format.rate, &layer.effects);
        }
    }
    if (clip->grade) {
        layer.grade = clip->grade->chain({context, clip->effects.get(), format.linear, clip->id == format.keyClip ? format.keyStage : -1});
    }
    EffectChain& chain = layer.fades;
    const auto fade = [&](const char* id, int frames, const TransitionStyle& style) {
        if (frames <= 0 || style.kind != TransitionKind::DipToBlack) { // others: TimelineModel::layersAt()
            return;
        }
        EffectInstance instance;
        instance.effectId = QString::fromLatin1(id);
        instance.values = {static_cast<float>(std::min<qint64>(frames, context.totalFrames)), 0.0F,
                           0.0F, 0.0F};
        EffectStack stack;
        stack.insert(0, instance);
        chain.appendStage(stack.chain(context));
    };
    fade("transition.fadeIn", clip->fadeInFrames, clip->fadeIn);
    fade("transition.fadeOut", clip->fadeOutFrames, clip->fadeOut);
    return layer;
}

// A clip below: as the primary, its picture from a media slot.
FrameComposition::Below belowLayer(const TimelineFrameLayers::Below& entry, int frame, const QSize& canvas, const Format& format) {
    const TimelineClip& clip = *entry.clip;
    const int scale = std::max(1, format.previewScale);
    const auto reduced = [scale](const QSize& size) {
        return QSize((size.width() + scale - 1) / scale, (size.height() + scale - 1) / scale);
    };
    FrameComposition::Below below;
    QSize source = reduced(shapeOf(format, &clip).fileSize());
    if (isCompositionSource(clip.sourcePath)) {
        source = below.madeSize = format.timelineSize.isEmpty() ? canvas : reduced(format.timelineSize);
    } else {
        below.source.media = QString::fromStdString(clip.sourcePath);
        below.source.frame = entry.sourceFrame;
    }
    below.layer = clipLayer(&clip, frame, source, canvas, format);
    if (clip.retime.isNeutral()) {
        nameFootage(clip, format.rate, &below.layer.effects);
    }
    return below;
}

} // namespace

FrameComposition compose(const TimelineFrameLayers& layers, int frame, int totalFrames,
                         const EffectStack& timelineEffects, const QSize& canvas,
                         const Format& format) {
    FrameComposition composition;
    composition.canvas = canvas;
    composition.effectsOnCanvas = format.effectsOnCanvas && !canvas.isEmpty();
    const auto pixelScale = static_cast<float>(composition.effectsOnCanvas && !format.timelineSize.isEmpty()
                                                   ? canvasScale(canvas, format) : 1.0 / std::max(1, format.previewScale));
    composition.primary = clipLayer(layers.primary, frame, format.primarySize, canvas, format);
    EffectContext timelineContext;
    timelineContext.frame = frame;
    timelineContext.totalFrames = std::max(1, totalFrames);
    timelineContext.sourceFrame = frame; // timeline keys: timeline frames
    timelineContext.rate = format.rate;
    timelineContext.timelineSize = format.timelineSize;
    timelineContext.pictureSize = canvas;
    timelineContext.pixelScale = pixelScale;
    timelineContext.draft = format.draft;
    composition.timeline = timelineEffects.chain(timelineContext);
    if (layers.caption >= 0) {
        // Over everything, on the raster of the canvas as the timeline effects.
        const QSize whole(qRound(canvas.width() / pixelScale), qRound(canvas.height() / pixelScale));
        composition.timeline.appendStage(CaptionPicture::graph(layers.captions->captions[static_cast<std::size_t>(layers.caption)].text,
                                                               layers.captions->style, whole, format.rate).chain(timelineContext));
    }
    if (layers.hasTransition()) {
        composition.hasSecondary = true;
        if (layers.secondary) {
            composition.secondary = clipLayer(layers.secondary, frame, format.secondarySize, canvas, format);
        } else {
            composition.secondary.effects = EffectChain::blank();
        }
        composition.secondaryWeight = layers.secondaryWeight;
        composition.transition = layers.transition;
        composition.transitionStep = layers.transitionStep;
        const float shapeScale = !canvas.isEmpty() && !format.timelineSize.isEmpty()
            ? static_cast<float>(canvas.height()) / static_cast<float>(format.timelineSize.height()) : pixelScale;
        composition.transition.shape.softness *= shapeScale;
        composition.transition.shape.borderWidth *= shapeScale;
        composition.secondaryIncoming = layers.secondaryIncoming;
    }
    if (!layers.below.empty() && !canvas.isEmpty()) {
        for (auto entry = layers.below.rbegin(); entry != layers.below.rend(); ++entry) {
            composition.below.push_back(belowLayer(*entry, frame, canvas, format));
        }
    }
    return composition;
}

FrameComposition composeForViewer(const TimelineFrameLayers& layers, int frame, int totalFrames,
                                  const EffectStack& timelineEffects, const QSize& primarySize,
                                  const GradeCompare& compare, bool simplified, Format format) {
    const auto placed = [](const TimelineClip* clip) { return clip && clip->look; };
    PictureShape shape = shapeOf(format, layers.primary);
    if (!shape.isKnown()) {
        shape.size = primarySize;
    }
    // A picture of the shape of the timeline is shown as it is, in all its
    // pixels and without a pass; any other one, or one with overscan, lies on
    // the canvas.
    const bool framed = !format.timelineSize.isEmpty() &&
        PictureWindow::onCanvas(shape, format.timelineSize, MediaFit::Fit).size() != format.timelineSize;
    const bool onTimeline = !format.timelineSize.isEmpty() &&
        (framed || shape.hasMargins() || shapeOf(format, layers.secondary).hasMargins() || shape.pixelAspect != 1.0 || shapeOf(format, layers.secondary).pixelAspect != 1.0 || format.effectsOnCanvas ||
         !layers.below.empty() || placed(layers.primary) || placed(layers.secondary));
    format.primarySize = primarySize;
    format.draft = true;
    FrameComposition composition = compose(layers, frame, totalFrames, timelineEffects,
                                           onTimeline ? format.timelineSize / std::max(1, format.previewScale)
                                                      : PictureShape{formatSize(shape, primarySize), shape.pixelAspect}.squareSize(),
                                           format);
    composition.framed = framed;
    if (simplified) {
        composition.primary.effects = composition.primary.effects.simplified();
        composition.secondary.effects = composition.secondary.effects.simplified();
        composition.timeline = composition.timeline.simplified();
        for (FrameComposition::Below& below : composition.below) {
            below.layer.effects = below.layer.effects.simplified();
        }
    }
    composition.primary.grade = compare.stage(composition.primary.grade);
    composition.secondary.grade = compare.stage(composition.secondary.grade);
    return composition;
}

bool isTimeDependent(const TimelineFrameLayers& layers, const EffectStack& timelineEffects) {
    const auto clipDependent = [](const TimelineClip* clip) {
        return clip && ((clip->effects && clip->effects->isTimeDependent()) || (clip->grade && clip->grade->isTimeDependent()) ||
                        (clip->look && !clip->look->animation.isEmpty()) || clip->fadeInFrames > 0 || clip->fadeOutFrames > 0);
    };
    return layers.hasTransition() || timelineEffects.isTimeDependent() || layers.captions ||
           !layers.below.empty() || clipDependent(layers.primary);
}

} // namespace TimelineComposer

namespace TimelineComposer {

namespace {

// The clip with another graph and nothing after it: no grade, no fades.
TimelineClip bare(const TimelineClip& clip, const EffectStack& graph) {
    TimelineClip shown = clip;
    shown.effects = std::make_shared<const EffectStack>(graph);
    shown.grade.reset();
    shown.fadeInFrames = 0;
    shown.fadeOutFrames = 0;
    return shown;
}

} // namespace

FrameComposition composeLayer(const TimelineClip& clip, const EffectStack& tapped, int frame,
                              const QSize& canvas, const Format& format) {
    const TimelineClip shown = bare(clip, tapped);
    TimelineFrameLayers layers;
    layers.primary = &shown;
    FrameComposition composition = compose(layers, frame, 0, EffectStack(), canvas, format);
    composition.primary.look.opacity = 1.0F;
    return composition;
}

EffectChain composeDeep(const TimelineClip& clip, int frame, const QSize& canvas, const Format& format) {
    EffectChain chain;
    if (clip.effects) {
        EffectContext context = clipContext(clip, frame, canvas, format.rate, format.timelineSize);
        context.pictures = format.pictures();
        context.pixelScale = format.timelineSize.isEmpty() ? 1.0F
                                                           : static_cast<float>(canvas.height()) / static_cast<float>(format.timelineSize.height());
        chain.appendDeep(clip.effects->deepAtOutput(context), SceneLayer::Picture, MediaFit::InPlace);
        if (!clip.retime.isNeutral()) {
            nameFootage(clip, format.rate, &chain);
        }
    }
    return chain;
}

FrameComposition composeNodeView(const TimelineClip& clip, const EffectStack& viewed, int frame,
                                 const QSize& primarySize, bool simplified, const Format& format,
                                 const std::shared_ptr<const ColorGrade>& grade) {
    // No transition partner and no timeline effects either; the picture of
    // the node.
    TimelineClip shown = bare(clip, viewed);
    shown.grade = grade;
    shown.look.reset();
    TimelineFrameLayers layers;
    layers.primary = &shown;
    Format own = format;
    own.primarySize = primarySize;
    own.draft = true;
    FrameComposition composition = compose(layers, frame, 0, EffectStack(),
                                           format.effectsOnCanvas && !format.timelineSize.isEmpty()
                                               ? format.timelineSize / std::max(1, format.previewScale)
                                               : formatSize(shapeOf(format, &clip), primarySize), own);
    if (!composition.effectsOnCanvas) {
        LayerLook whole; // the format of the graph as it is
        whole.margins = composition.primary.look.margins;
        whole.overscan = composition.primary.look.overscan;
        composition.primary.look = whole;
    }
    if (simplified) {
        composition.primary.effects = composition.primary.effects.simplified();
    }
    return composition;
}

} // namespace TimelineComposer
