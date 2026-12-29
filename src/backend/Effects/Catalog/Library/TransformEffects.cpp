#include "EffectLibrary.h"
#include "TransformMotion.h"

#include "backend/Tracking/Model/TrackerParameters.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

} // namespace

void addTransformEffects(EffectCatalog& catalog) {
    // Camera Tracker (2D): measures the motion of the whole picture (Effects page:
    // Analyze) and puts it out as a Transform stream, keyframed on its result
    // values. The analysis region (rectangle, edited in the viewer like a
    // mask) and the optional Analysis Mask port pick what is measured;
    // nothing here renders a picture. Wire its output into the Motion port
    // of a Transform (match-move / stabilise) or a Merge (moves the
    // foreground).
    const QStringList motionModels{tr("Translation"), tr("Translation + Rotation + Scale"),
                                   tr("Affine"), tr("Perspective (planar)")};
    auto tracker = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.tracker"), tr("Camera Tracker (2D)"), EffectCategory::Transform,
        std::vector<EffectParameter>{
            number(QStringLiteral("regionX"), tr("Region X"), -0.5F, 1.5F, 0.5F),
            number(QStringLiteral("regionY"), tr("Region Y"), -0.5F, 1.5F, 0.5F),
            number(QStringLiteral("regionWidth"), tr("Region Width"), 0.01F, 2.0F, 1.0F),
            number(QStringLiteral("regionHeight"), tr("Region Height"), 0.01F, 2.0F, 1.0F),
            number(QStringLiteral("regionRotation"), tr("Region Rotation"), -180.0F, 180.0F, 0.0F,
                   QStringLiteral("°")),
            choice(QStringLiteral("regionMode"), tr("Region"),
                   {tr("Analyze inside"), tr("Analyze outside (exclude)")}),
            choice(QStringLiteral("model"), tr("Motion Model"), motionModels, 1),
            number(QStringLiteral("reference"), tr("Reference Frame"), -1.0F, 10000000.0F, -1.0F,
                   tr("frames")),
            number(QStringLiteral("smoothing"), tr("Smoothing"), 0.0F, 25.0F, 0.0F, tr("frames")),
            choice(QStringLiteral("output"), tr("Output"),
                   {tr("Full motion"), tr("Jitter only (keep camera path)")}),
            visibleIf(number(QStringLiteral("pathSmoothing"), tr("Camera Path Smoothing"), 1.0F,
                             200.0F, 15.0F, tr("frames")),
                      QStringLiteral("output"), {1}),
            number(QStringLiteral("tolerance"), tr("Key Tolerance"), 0.0F, 0.01F, 0.0005F,
                   tr("heights")),
            number(QStringLiteral("minimumConfidence"), tr("Minimum Confidence"), 0.0F, 1.0F, 0.3F),
            number(QStringLiteral("cutSensitivity"), tr("Cut Sensitivity"), 0.0F, 1.0F, 0.5F),
            choice(QStringLiteral("markers"), tr("Markers"), {tr("Off"), tr("On")}, 1),
            choice(QStringLiteral("analysisSize"), tr("Analysis Size"),
                   {tr("270p"), tr("540p"), tr("1080p"), tr("Full size")}, 1),
            number(QStringLiteral("pyramidLevels"), tr("Pyramid Levels"), 1.0F, 6.0F, 4.0F),
            number(QStringLiteral("gridSpacing"), tr("Grid Spacing"), 4.0F, 64.0F, 16.0F,
                   QStringLiteral("px")),
            number(QStringLiteral("windowRadius"), tr("Window Radius"), 2.0F, 15.0F, 7.0F,
                   QStringLiteral("px")),
            number(QStringLiteral("translateX"), tr("Translate X"), -10.0F, 10.0F, 0.0F,
                   tr("heights")),
            number(QStringLiteral("translateY"), tr("Translate Y"), -10.0F, 10.0F, 0.0F,
                   tr("heights")),
            number(QStringLiteral("rotation"), tr("Rotation"), -36000.0F, 36000.0F, 0.0F,
                   QStringLiteral("°")),
            number(QStringLiteral("scaleX"), tr("Scale X"), 0.01F, 100.0F, 1.0F),
            number(QStringLiteral("scaleY"), tr("Scale Y"), 0.01F, 100.0F, 1.0F),
            number(QStringLiteral("shear"), tr("Shear"), -10.0F, 10.0F, 0.0F),
            number(QStringLiteral("perspectiveX"), tr("Perspective X"), -10.0F, 10.0F, 0.0F),
            number(QStringLiteral("perspectiveY"), tr("Perspective Y"), -10.0F, 10.0F, 0.0F),
            number(QStringLiteral("confidence"), tr("Confidence"), 0.0F, 1.0F, 1.0F)},
        [](const std::vector<float>&, const EffectContext&, EffectChain*) {
            return true; // data only: no passes
        });
    // Source: the footage it analyses (TrackSource; open = Media In).
    tracker->setPorts({{EffectPorts::Main, tr("Source"), EffectStream::Image, false},
                       {EffectPorts::Mask, tr("Analysis Mask"), EffectStream::Mask, false}},
                      EffectStream::Transform);
    tracker->setMotion([](const std::vector<float>& values) -> std::optional<MotionMatrix> {
        return TrackerSettings::motion(values).matrix();
    });
    catalog.add(std::move(tracker));

    // Transform: moves the picture by the tracked motion (Motion port) and a
    // manual transform after it, in one premultiplied resampling. Match-Move
    // puts the motion on the picture (an element follows the camera),
    // Stabilize applies its inverse (the shake leaves the picture; a later
    // Match-Move from the same tracker puts it back). Consecutive transforms
    // concatenate (EffectChain::appendTransform): stabilise -> paint ->
    // match-move resamples twice, stabilise -> match-move not at all. The
    // picture keeps its format; what moves in from outside follows Edge
    // (Crop: transparent, zoomed by Crop Zoom so no edge is visible).
    auto transform = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.transform"), tr("Transform"), EffectCategory::Transform,
        std::vector<EffectParameter>{
            choice(QStringLiteral("mode"), tr("Motion"), {tr("Match-Move"), tr("Stabilize (inverse)")}),
            choice(QStringLiteral("edge"), tr("Edge"),
                   {tr("Transparent"), tr("Clamp"), tr("Mirror"), tr("Crop (zoom)")}),
            choice(QStringLiteral("filter"), tr("Filter"), {tr("Bilinear"), tr("Bicubic")}, 1),
            number(QStringLiteral("amount"), tr("Motion Amount"), 0.0F, 1.0F, 1.0F),
            visibleIf(number(QStringLiteral("cropZoom"), tr("Crop Zoom"), 1.0F, 4.0F, 1.0F),
                      QStringLiteral("edge"), {static_cast<int>(TransformEdge::Crop)}),
            number(QStringLiteral("translateX"), tr("Translate X"), -4.0F, 4.0F, 0.0F, tr("heights")),
            number(QStringLiteral("translateY"), tr("Translate Y"), -4.0F, 4.0F, 0.0F, tr("heights")),
            number(QStringLiteral("rotation"), tr("Rotation"), -180.0F, 180.0F, 0.0F,
                   QStringLiteral("°")),
            number(QStringLiteral("scaleX"), tr("Scale X"), 0.01F, 10.0F, 1.0F),
            number(QStringLiteral("scaleY"), tr("Scale Y"), 0.01F, 10.0F, 1.0F),
            number(QStringLiteral("shear"), tr("Shear"), -4.0F, 4.0F, 0.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            MotionParameters manual;
            manual.tx = v[TransformValues::TranslateX];
            manual.ty = v[TransformValues::TranslateY];
            manual.rotation = v[TransformValues::Rotation];
            manual.scaleX = v[TransformValues::ScaleX];
            manual.scaleY = v[TransformValues::ScaleY];
            manual.shear = v[TransformValues::Shear];
            MotionMatrix motion = manual.matrix();
            if (context.motion) {
                motion = motion * TransformMotion::applied(
                                      *context.motion,
                                      static_cast<int>(std::lround(v[TransformValues::Mode])),
                                      v[TransformValues::Amount]);
            }
            return TransformMotion::append(chain, motion,
                                           static_cast<int>(std::lround(v[TransformValues::Edge])),
                                           static_cast<int>(std::lround(v[TransformValues::Filter])),
                                           v[TransformValues::CropZoom]);
        });
    transform->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                         {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                         {EffectPorts::Motion, tr("Motion"), EffectStream::Transform, false}},
                        EffectStream::Image);
    catalog.add(std::move(transform));
}

} // namespace EffectLibrary
