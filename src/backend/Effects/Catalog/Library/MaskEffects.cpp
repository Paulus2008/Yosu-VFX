#include "EffectLibrary.h"
#include "TransformMotion.h"
#include "backend/Effects/Catalog/MaskValues.h"

#include "backend/Effects/Kernels/MaskOffset.h"
#include "backend/Effects/Kernels/MaskPathProgram.h"
#include "backend/Effects/Roto/RotoDocument.h"
#include "backend/Effects/Roto/RotoParameters.h"
#include "backend/Geometry/Transform2D.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Shared tail of every mask generator.
void addCommon(std::vector<EffectParameter>& parameters) {
    parameters.push_back(
        number(QStringLiteral("feather"), tr("Feather"), 0.0F, 500.0F, 10.0F, tr("px")));
    parameters.push_back(choice(QStringLiteral("invert"), tr("Invert"), {tr("Off"), tr("On")}));
    parameters.push_back(number(QStringLiteral("opacity"), tr("Opacity"), 0.0F, 1.0F, 1.0F));
}

// Antialiasing: without a feather the edge still runs over one pixel.
EffectParameter antialias() {
    return addedLater(choice(QStringLiteral("antialias"), tr("Antialiasing"), {tr("Off"), tr("On")}, 1),
                      0.0F);
}

// Grows (> 0) or shrinks the shape; its feather stays.
EffectParameter shapeOffset() {
    return addedLater(maskOffsetParameter(QStringLiteral("offset"), 0.0F), 0.0F);
}

float softEdge(float feather, float antialias) {
    return antialias > 0.5F ? std::max(feather, 1.0F) : feather;
}

// Generators have no picture input: they only use the picture's size and
// put out a mask stream (m, m, m, m). The optional Falloff port takes the
// curve of a Math node: across the feather the mask is then f(t), t = 0..1
// from the outer to the inner edge of the feather (else smoothstep).
std::unique_ptr<DefinedEffect> generator(std::unique_ptr<DefinedEffect> effect) {
    effect->setPorts({{EffectPorts::Second, tr("Falloff"), EffectStream::Curve, false}},
                     EffectStream::Mask);
    return effect;
}

// Kernel parameters plus the falloff program (MaskShapeCurve /
// MaskSplineCurve); an empty program means smoothstep.
std::vector<float> withFalloff(std::vector<float> parameters, const EffectContext& context) {
    if (context.falloff.empty()) {
        parameters.insert(parameters.end(), {0.0F, 1.0F, 0.0F});
    } else {
        parameters.insert(parameters.end(), context.falloff.begin(), context.falloff.end());
    }
    return parameters;
}

// Math (falloff): one function f(x) with its own parameters, put out as a
// Curve (MathCurve) for the Falloff port of a mask.
std::unique_ptr<DefinedEffect> mathNode() {
    const QString function = QStringLiteral("function");
    const auto only = [&function](EffectParameter parameter, MathFunction shown) {
        return visibleIf(std::move(parameter), function, {static_cast<int>(shown)});
    };
    std::vector<EffectParameter> parameters{
        choice(function, tr("Function"),
               {tr("Linear"), tr("Quadratic"), tr("Exponential growth"), tr("Logistic growth"),
                tr("Custom")}),
        choice(QStringLiteral("normalize"), tr("Normalize 0…1"), {tr("Off"), tr("On")}, 1),
        // Linear: f = m·x + b
        only(number(QStringLiteral("slope"), tr("Slope m"), -10.0F, 10.0F, 1.0F),
             MathFunction::Linear),
        only(number(QStringLiteral("intercept"), tr("Intercept b"), -10.0F, 10.0F, 0.0F),
             MathFunction::Linear),
        // Quadratic: f = a·x² + b·x + c
        only(number(QStringLiteral("quadraticA"), tr("a (x²)"), -10.0F, 10.0F, 1.0F),
             MathFunction::Quadratic),
        only(number(QStringLiteral("quadraticB"), tr("b (x)"), -10.0F, 10.0F, 0.0F),
             MathFunction::Quadratic),
        only(number(QStringLiteral("quadraticC"), tr("c"), -10.0F, 10.0F, 0.0F),
             MathFunction::Quadratic),
        // Exponential growth: f = N0·e^(r·x)
        only(number(QStringLiteral("start"), tr("Start N0"), -100.0F, 100.0F, 1.0F),
             MathFunction::Exponential),
        only(number(QStringLiteral("rate"), tr("Rate r"), -20.0F, 20.0F, 3.0F),
             MathFunction::Exponential),
        // Logistic growth: f = L / (1 + e^(−k·(x − x0)))
        only(number(QStringLiteral("maximum"), tr("Maximum L"), -10.0F, 10.0F, 1.0F),
             MathFunction::Logistic),
        only(number(QStringLiteral("steepness"), tr("Steepness k"), -100.0F, 100.0F, 10.0F),
             MathFunction::Logistic),
        only(number(QStringLiteral("midpoint"), tr("Midpoint x0"), -1.0F, 2.0F, 0.5F),
             MathFunction::Logistic),
        // Custom: an expression in x with a, b, c
        only(text(QStringLiteral("expression"), tr("f(x) ="), QStringLiteral("x^a")),
             MathFunction::Custom),
        only(number(QStringLiteral("customA"), tr("a"), -100.0F, 100.0F, 2.0F),
             MathFunction::Custom),
        only(number(QStringLiteral("customB"), tr("b"), -100.0F, 100.0F, 0.0F),
             MathFunction::Custom),
        only(number(QStringLiteral("customC"), tr("c"), -100.0F, 100.0F, 0.0F),
             MathFunction::Custom)};
    auto effect = std::make_unique<DefinedEffect>(
        QStringLiteral("mask.math"), tr("Math (Falloff)"), EffectCategory::Mask,
        std::move(parameters),
        [](const std::vector<float>&, const EffectContext&, EffectChain*) {
            return true; // no pass: the curve is evaluated by the mask it feeds
        });
    effect->setPorts({}, EffectStream::Curve);
    effect->setCurve([](const std::vector<float>& v, const QString& expression, QString* error,
                        const MathFrame& frame) {
        // Values in parameter order (the Text parameter has no float).
        const auto kind = static_cast<MathFunction>(static_cast<int>(v[0]));
        const bool normalize = v[1] > 0.5F;
        std::array<float, 3> p{};
        switch (kind) {
        case MathFunction::Linear: p = {v[2], v[3], 0.0F}; break;
        case MathFunction::Quadratic: p = {v[4], v[5], v[6]}; break;
        case MathFunction::Exponential: p = {v[7], v[8], 0.0F}; break;
        case MathFunction::Logistic: p = {v[9], v[10], v[11]}; break;
        case MathFunction::Custom: p = {v[12], v[13], v[14]}; break;
        }
        return MathCurve::make(kind, p, expression, normalize, error, frame);
    });
    return effect;
}

std::unique_ptr<DefinedEffect> shapeMask(const char* id, const char* name, float shape) {
    std::vector<EffectParameter> parameters{
        number(QStringLiteral("centerX"), tr("Center X"), -0.5F, 1.5F, 0.5F),
        number(QStringLiteral("centerY"), tr("Center Y"), -0.5F, 1.5F, 0.5F),
        number(QStringLiteral("width"), tr("Width"), 0.0F, 2.0F, 0.5F),
        number(QStringLiteral("height"), tr("Height"), 0.0F, 2.0F, 0.5F),
        number(QStringLiteral("rotation"), tr("Rotation"), -180.0F, 180.0F, 0.0F, tr("°"))};
    addCommon(parameters);
    parameters.push_back(antialias());
    if (shape > 0.5F) {
        // The true distance gives a feather of the same width all around;
        // the approximation of older projects is thinner on the short axis.
        parameters.push_back(addedLater(choice(QStringLiteral("distance"), tr("Feather Distance"),
                                               {tr("Approximate"), tr("True (even width)")}, 1),
                                        0.0F));
    }
    parameters.push_back(shapeOffset());
    return generator(std::make_unique<DefinedEffect>(
        QString::fromLatin1(id), tr(name), EffectCategory::Mask, std::move(parameters),
        [shape](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const Turn2D turn = Turn2D::ofDegrees(v[4]);
            const bool ellipse = shape > 0.5F;
            const float kind = ellipse && v[9] > 0.5F ? 2.0F : shape;
            return chain->append({EffectKernel::MaskShape,
                                  withFalloff({kind, v[0], v[1], v[2], v[3], static_cast<float>(turn.c),
                                               static_cast<float>(turn.s), softEdge(v[5], v[8]), v[6], v[7], v[ellipse ? 10 : 9]},
                                              context)});
        }));
}

// Gradient: full above a line through the centre, nothing below it, over a length.
// It is the edge of a box that reaches far beyond the picture.
std::unique_ptr<DefinedEffect> gradientMask() {
    std::vector<EffectParameter> parameters{
        number(QStringLiteral("centerX"), tr("Center X"), -0.5F, 1.5F, 0.5F),
        number(QStringLiteral("centerY"), tr("Center Y"), -0.5F, 1.5F, 0.5F),
        number(QStringLiteral("rotation"), tr("Rotation"), -180.0F, 180.0F, 0.0F, tr("°")),
        number(QStringLiteral("length"), tr("Length"), 0.0F, 4000.0F, 300.0F, tr("px")),
        choice(QStringLiteral("invert"), tr("Invert"), {tr("Off"), tr("On")}),
        number(QStringLiteral("opacity"), tr("Opacity"), 0.0F, 1.0F, 1.0F)};
    return generator(std::make_unique<DefinedEffect>(
        MaskValues::Gradient, tr("Gradient Mask"), EffectCategory::Mask, std::move(parameters),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            using namespace MaskValues;
            constexpr double Half = 8.0; // of the picture's height
            const double aspect = !context.pictureSize.isEmpty()
                ? static_cast<double>(context.pictureSize.width()) / context.pictureSize.height()
                : context.pictureAspect > 0.0F ? static_cast<double>(context.pictureAspect) : 16.0 / 9.0;
            const Turn2D turn = Turn2D::ofDegrees(v[GradientRotation]);
            return chain->append({EffectKernel::MaskShape,
                                  withFalloff({0.0F, static_cast<float>(v[CenterX] + turn.s * Half / aspect),
                                               static_cast<float>(v[CenterY] - turn.c * Half), static_cast<float>(2.0 * Half / aspect),
                                               static_cast<float>(2.0 * Half), static_cast<float>(turn.c), static_cast<float>(turn.s),
                                               std::max(v[GradientLength], 1.0F), v[GradientInvert], v[GradientOpacity], 0.0F},
                                              context)});
        }));
}

// The shapes at each moment of the shutter, which is open around the frame.
std::vector<BezierPath> momentsOf(const RotoDocument& document, const std::vector<float>& v, const EffectContext& context) {
    const double aspect = context.pictureAspect > 0.0F ? context.pictureAspect : 16.0 / 9.0;
    RotoMotion motion = RotoMotion::at(context.motion, aspect);
    std::vector<BezierPath> moments{document.rendered(context.sourceFrame, motion)};
    if (v[RotoValues::MotionBlur] < 0.5F || v[RotoValues::Shutter] <= 0.0F) {
        return moments;
    }
    motion.around = {context.neighbours[0].motion, context.motion, context.neighbours[1].motion};
    for (std::optional<MotionMatrix>& around : motion.around) {
        around = around ? around : context.motion;
    }
    const float half = 0.5F * v[RotoValues::Shutter] / 360.0F;
    if (document.rendered(context.sourceFrame, motion, -half) == moments.front() &&
        document.rendered(context.sourceFrame, motion, half) == moments.front()) {
        return moments; // nothing moves
    }
    const int count = std::clamp(static_cast<int>(std::lround(v[RotoValues::Samples])), 2, MaskPathProgram::MaximumMoments);
    moments.clear();
    for (int moment = 0; moment < count; ++moment) {
        const float t = ((static_cast<float>(moment) + 0.5F) / static_cast<float>(count) * 2.0F - 1.0F) * half;
        moments.push_back(document.rendered(context.sourceFrame, motion, t));
    }
    return moments;
}

// Roto: shapes with any number of points, tangents and keys
// (EffectInstance::roto, edited in the viewer), which a tracker may move.
std::unique_ptr<DefinedEffect> roto() {
    std::vector<EffectParameter> parameters;
    addCommon(parameters);
    parameters.push_back(antialias());
    parameters.push_back(
        number(QStringLiteral("strokeWidth"), tr("Open Path Width"), 1.0F, 500.0F, 4.0F, tr("px")));
    const QString blur = QStringLiteral("motionBlur");
    parameters.push_back(choice(blur, tr("Motion Blur"), {tr("Off"), tr("On")}));
    parameters.push_back(visibleIf(stepped(number(QStringLiteral("samples"), tr("Samples"), 2.0F, static_cast<float>(MaskPathProgram::MaximumMoments), 12.0F), 1.0F),
                                   blur, {1}));
    parameters.push_back(visibleIf(number(QStringLiteral("shutter"), tr("Shutter Angle"), 0.0F, 360.0F, 180.0F, QStringLiteral("°")), blur, {1}));
    parameters.push_back(shapeOffset());
    auto effect = std::make_unique<DefinedEffect>(
        RotoValues::Shapes, tr("Roto"), EffectCategory::Mask, std::move(parameters),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            using namespace RotoValues;
            MaskPathProgram::Settings settings;
            settings.feather = softEdge(v[Feather], v[Antialias]);
            settings.offset = v[Offset];
            settings.invert = v[Invert] > 0.5F;
            settings.opacity = v[Opacity];
            settings.strokeWidth = v[StrokeWidth];
            settings.falloff = context.falloff;
            const QSize size = context.pictureSize.isEmpty() ? QSize(1920, 1080) : context.pictureSize;
            return chain->append({EffectKernel::MaskPath,
                                  MaskPathProgram::build(momentsOf(context.roto ? *context.roto : RotoDocument::ellipse(), v, context),
                                                         settings, size)});
        });
    effect->setPorts({{EffectPorts::Second, tr("Falloff"), EffectStream::Curve, false},
                      {EffectPorts::Motion, tr("Tracker"), EffectStream::Transform, false}},
                     EffectStream::Mask);
    effect->setRotoContent(RotoContent::Shapes);
    effect->setNeighbours(RotoValues::MotionBlur);
    return effect;
}

// Transform Mask: moves a mask by pixels and by shares of the picture, turns
// and scales it about the picture centre. Outside its picture a mask is 0.
std::unique_ptr<DefinedEffect> transformMask() {
    auto effect = std::make_unique<DefinedEffect>(
        QStringLiteral("mask.transform"), tr("Transform Mask"), EffectCategory::Mask,
        std::vector<EffectParameter>{
            number(QStringLiteral("offsetX"), tr("Offset X"), -8192.0F, 8192.0F, 0.0F, tr("px")),
            number(QStringLiteral("offsetY"), tr("Offset Y"), -8192.0F, 8192.0F, 0.0F, tr("px")),
            number(QStringLiteral("shareX"), tr("Offset X (of the width)"), -2.0F, 2.0F, 0.0F),
            number(QStringLiteral("shareY"), tr("Offset Y (of the height)"), -2.0F, 2.0F, 0.0F),
            number(QStringLiteral("rotation"), tr("Rotation"), -180.0F, 180.0F, 0.0F, tr("°")),
            number(QStringLiteral("scaleX"), tr("Scale X"), 0.01F, 10.0F, 1.0F),
            number(QStringLiteral("scaleY"), tr("Scale Y"), 0.01F, 10.0F, 1.0F),
            choice(QStringLiteral("filter"), tr("Filter"), {tr("Bilinear"), tr("Bicubic")})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const double aspect = context.pictureAspect > 0.0F ? context.pictureAspect : 16.0 / 9.0;
            MotionParameters manual;
            manual.tx = v[2] * aspect;
            manual.ty = v[3];
            manual.rotation = v[4];
            manual.scaleX = v[5];
            manual.scaleY = v[6];
            MotionMatrix motion = manual.matrix();
            if (context.motion) {
                motion = motion * *context.motion;
            }
            const int filter = static_cast<int>(v[7]);
            return chain->appendTransform(motion, 0, filter) &&
                   chain->appendPixelOffset(v[0], v[1], 0, filter);
        });
    effect->setPorts({{EffectPorts::Main, tr("Mask"), EffectStream::Mask, true},
                      {EffectPorts::Motion, tr("Motion"), EffectStream::Transform, false}},
                     EffectStream::Mask);
    return effect;
}

// Mask Offset: moves the edge of any mask by a true distance.
std::unique_ptr<DefinedEffect> maskOffset() {
    auto effect = std::make_unique<DefinedEffect>(
        QStringLiteral("mask.choker"), tr("Dilate / Erode (Mask Offset)"), EffectCategory::Mask,
        std::vector<EffectParameter>{maskOffsetParameter(QStringLiteral("amount"), 10.0F),
                                     maskSoftnessParameter(QStringLiteral("softness"))},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return MaskOffset::append(chain, v[0], v[1]);
        });
    effect->setPorts({{EffectPorts::Main, tr("Mask"), EffectStream::Mask, true}}, EffectStream::Mask);
    return effect;
}

} // namespace

void addMaskEffects(EffectCatalog& catalog) {
    catalog.add(shapeMask("mask.rectangle", "Rectangle Mask", 0.0F));
    catalog.add(shapeMask("mask.ellipse", "Ellipse Mask", 1.0F));
    catalog.add(gradientMask());

    // Closed Catmull-Rom spline through up to 8 points (0..1 of the
    // picture); feathered by the distance to the curve.
    std::vector<EffectParameter> spline{
        number(QStringLiteral("points"), tr("Points"), 3.0F,
               static_cast<float>(MaskSplinePoints), 5.0F)};
    addCommon(spline);
    for (int i = 0; i < MaskSplinePoints; ++i) {
        const Turn2D turn = Turn2D::ofDegrees(72.0 * i - 90.0);
        const bool used = i < 5; // the default five points form a ring
        const float x = used ? 0.5F + 0.3F * static_cast<float>(turn.c) : 0.5F;
        const float y = used ? 0.5F + 0.3F * static_cast<float>(turn.s) : 0.5F;
        spline.push_back(number(QStringLiteral("point%1x").arg(i + 1),
                                tr("Point %1 X").arg(i + 1), -0.5F, 1.5F, x));
        spline.push_back(number(QStringLiteral("point%1y").arg(i + 1),
                                tr("Point %1 Y").arg(i + 1), -0.5F, 1.5F, y));
    }
    spline.push_back(antialias());
    spline.push_back(shapeOffset());
    catalog.add(generator(std::make_unique<DefinedEffect>(
        QStringLiteral("mask.spline"), tr("Spline Mask"), EffectCategory::Mask, std::move(spline),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            constexpr std::size_t Antialias = MaskSplineCurve - 1; // after the points
            std::vector<float> parameters(v.begin(), v.begin() + Antialias);
            parameters[1] = softEdge(v[1], v[Antialias]);
            parameters.push_back(v[Antialias + 1]);
            return chain->append({EffectKernel::MaskSpline, withFalloff(std::move(parameters), context)});
        })));
    catalog.add(roto());
    catalog.add(transformMask());
    catalog.add(maskOffset());

    // Invert a mask stream (or any picture's alpha).
    auto invert = std::make_unique<DefinedEffect>(
        QStringLiteral("mask.invert"), tr("Invert Mask"), EffectCategory::Mask,
        std::vector<EffectParameter>{},
        [](const std::vector<float>&, const EffectContext&, EffectChain* chain) {
            return chain->append({EffectKernel::MaskInvert, {}});
        });
    invert->setPorts({{EffectPorts::Main, tr("Mask"), EffectStream::Mask, true}},
                     EffectStream::Mask);
    catalog.add(std::move(invert));
    catalog.add(mathNode());
}

} // namespace EffectLibrary
