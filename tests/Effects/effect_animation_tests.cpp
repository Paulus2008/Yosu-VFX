// Keyframes (EffectKeyframes), media nodes (MediaSource in EffectChain),
// the viewer geometry (ViewerTransform), the mask handles (MaskOverlay), the
// Math falloff (MathCurve), the Background node and the merge tool.
// CPU only.

#include "App/Project/TimelineComposer.h"
#include "App/Viewer/MaskOverlay.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/EffectKeyframes.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Stack/MathCurve.h"
#include "backend/ImageRendering/ViewerTransform.h"

#include <QCoreApplication>
#include <QImage>
#include <QJsonArray>

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

bool near(double a, double b, double tolerance = 1e-4) {
    return std::abs(a - b) <= tolerance;
}

const float* pixel(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

QImage solid(float r, float g, float b, int width, int height) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            p[x * 4] = r;
            p[x * 4 + 1] = g;
            p[x * 4 + 2] = b;
            p[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

EffectInstance node(const char* id) {
    EffectInstance instance;
    instance.effectId = QString::fromLatin1(id);
    instance.values = EffectCatalog::instance().find(instance.effectId)->defaultValues();
    return instance;
}

void testTrack() {
    KeyframeTrack track;
    track.set(10, 1.0F);
    track.set(20, 3.0F);
    require(near(track.valueAt(0), 1.0), "Before the first key the first value holds.");
    require(near(track.valueAt(15), 2.0), "Linear interpolation halfway.");
    require(near(track.valueAt(30), 3.0), "After the last key the last value holds.");
    track.set(10, 1.0F, KeyframeInterpolation::Hold);
    require(near(track.valueAt(19), 1.0), "Hold keeps the value until the next key.");
    track.set(10, 1.0F, KeyframeInterpolation::EaseInOut);
    require(near(track.valueAt(15), 2.0) && track.valueAt(12) < 1.3F,
            "Ease in/out is symmetric and slow at the start.");
    require(track.previous(15) == 10 && track.next(15) == 20 && !track.next(20),
            "Previous / next key.");
    const KeyframeTrack loaded = KeyframeTrack::fromJson(track.toJson());
    require(loaded == track, "Keys survive JSON with their modes.");
    // 24 -> 48 fps: frames double, exactly.
    KeyframeTrack rescaled = track;
    rescaled.rescale({24, 1}, {48, 1});
    require(rescaled.keys()[0].frame == 20 && rescaled.keys()[1].frame == 40,
            "Keys move onto the new frame grid.");
    require(track.remove(10) && !track.at(10) && track.keys().size() == 1, "Remove a key.");
}

void testInstanceEdits() {
    EffectInstance mask = node("mask.rectangle");
    // Static: the value itself changes.
    require(mask.editValue(0, 0.3F, 5, false) == KeyedEdit::Static && near(mask.values[0], 0.3),
            "A static value is edited directly.");
    // Animate centre X: key at 0 and 10.
    require(mask.toggleKey(0, 0) && mask.animation.hasKey(0, 0), "Diamond sets a key.");
    require(mask.editValue(0, 0.3F, 0, false) == KeyedEdit::UpdatedKey, "Key at the frame.");
    require(mask.editValue(0, 0.9F, 10, false) == KeyedEdit::Rejected,
            "An animated value without a key here is refused without Auto-Key.");
    require(mask.editValue(0, 0.9F, 10, true) == KeyedEdit::AddedKey, "Auto-Key adds a key.");
    require(near(mask.valuesAt(5)[0], 0.6), "Evaluated exactly per frame (linear).");
    require(mask.animation.keyFrames() == std::vector<std::int64_t>({0, 10}),
            "Key frames of the node.");
    // Deleting the last key keeps the value shown there.
    require(!mask.toggleKey(0, 10) && !mask.toggleKey(0, 0) && !mask.animation.isAnimated(0) &&
                near(mask.values[0], 0.3),
            "Deleting all keys leaves the value of the last one shown.");
}

void testStackAnimation() {
    EffectStack stack;
    stack.append(node("mask.rectangle"));
    stack.editValue(0, 0, 0.2F, 0, true);
    stack.toggleKey(0, 0, 0);
    stack.editValue(0, 0, 0.8F, 24, true);
    require(stack.isAnimated() && stack.isTimeDependent(), "Animated stacks are time dependent.");
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    require(loaded == stack, "Keyframes survive save / load.");
    // The chain at frame 12 carries the interpolated centre.
    EffectContext context;
    context.sourceFrame = 12;
    context.totalFrames = 100;
    const EffectChain chain = loaded.chain(context);
    require(!chain.passes().empty() && chain.passes().front().kernel == EffectKernel::MaskShape &&
                near(chain.passes().front().parameters[1], 0.5),
            "The graph evaluates the keys at the source frame.");
    const EffectStack doubled = stack.rescaled({24, 1}, {48, 1});
    require(doubled.instances()[0].animation.keyFrames() ==
                std::vector<std::int64_t>({0, 48}),
            "A new timeline rate moves the keys.");
}

void testClipTimeBase() {
    TimelineClip clip;
    clip.startFrame = 100;
    clip.durationFrames = 50;
    clip.sourceStartFrame = 30;
    const EffectContext context = TimelineComposer::clipContext(clip, 110);
    require(context.frame == 10 && context.sourceFrame == 40,
            "Keys run on the clip's source frames (in-point + clip time).");
}

void testMediaChain() {
    const EffectDefinition* media = EffectCatalog::instance().find(QStringLiteral("composite.media"));
    require(media && media->usesMedia() && media->inputPorts().empty(),
            "The media node is a generator that uses media.");
    EffectChain chain;
    require(chain.appendMedia({QStringLiteral("a.png"), 5}, MediaFit::Fit) &&
                chain.appendMedia({QStringLiteral("a.png"), 5}, MediaFit::Fill) &&
                chain.appendMedia({QStringLiteral("b.mov"), 7}, MediaFit::Fit),
            "Media passes append.");
    require(chain.media().size() == 2, "Equal requests share a slot.");
    EffectChain joined;
    joined.appendMedia({QStringLiteral("b.mov"), 7}, MediaFit::Fit);
    joined.appendChain(chain);
    require(joined.media().size() == 2 && joined.passes()[1].parameters[0] == 1.0F &&
                joined.passes()[3].parameters[0] == 0.0F,
            "Joined chains renumber their media slots.");

    // Geometry of the fit modes.
    require(PictureWindow::onCanvas({{100, 50}}, {100, 100}, MediaFit::Fit) == QRect(0, 25, 100, 50),
            "Fit keeps the aspect inside.");
    require(PictureWindow::onCanvas({{100, 50}}, {100, 100}, MediaFit::Fill) ==
                QRect(-50, 0, 200, 100),
            "Fill covers the picture (cropped).");
    require(PictureWindow::onCanvas({{10, 10}}, {20, 30}, MediaFit::Original) == QRect(5, 10, 10, 10),
            "Original is 1:1, centred.");

    // CPU reference: a red still fitted (letterboxed) into a 16x16 clip.
    EffectChain still;
    still.appendMedia({QStringLiteral("red.png"), 0}, MediaFit::Fit);
    const QImage out = still.applyReference(solid(0, 0, 1, 16, 16), {solid(1, 0, 0, 16, 8)});
    require(near(pixel(out, 8, 8)[0], 1.0) && near(pixel(out, 8, 8)[3], 1.0),
            "The still fills its rectangle.");
    require(near(pixel(out, 8, 0)[3], 0.0), "Outside the fitted still it is transparent.");
    const QImage missing = still.applyReference(solid(0, 0, 1, 16, 16), {});
    require(near(pixel(missing, 8, 8)[3], 0.0), "A missing picture is transparent.");

    // Media over the clip through a merge: Background = clip, Foreground = still.
    EffectStack stack;
    EffectInstance mediaNode = node("composite.media");
    mediaNode.media = QStringLiteral("red.png");
    const int mediaIndex = stack.addUnconnected(mediaNode);
    stack.append(node("composite.merge"));
    const int merge = stack.indexOfNode(stack.instances().back().nodeId);
    require(stack.connect(stack.instances()[static_cast<std::size_t>(mediaIndex)].nodeId,
                          stack.instances()[static_cast<std::size_t>(merge)].nodeId,
                          EffectPorts::Second),
            "The media node feeds the merge's foreground.");
    EffectContext context;
    context.sourceFrame = 3;
    const EffectChain merged = stack.chain(context);
    require(merged.media().size() == 1 && merged.media()[0].media == QLatin1String("red.png") &&
                merged.media()[0].frame == 3,
            "The request carries the media id and the clip's source frame.");
    require(EffectStack::fromJson(stack.toJson()) == stack, "Media nodes survive save / load.");
    const QImage composed = merged.applyReference(solid(0, 0, 1, 16, 16), {solid(1, 0, 0, 16, 8)});
    require(near(pixel(composed, 8, 8)[0], 1.0) && near(pixel(composed, 8, 0)[2], 1.0),
            "Merged: the still over the clip, the clip in the bars.");

    // Video time: 24 fps timeline, 12 fps video -> every frame twice.
    const SourceFrameMapping mapped = TimelineComposer::mediaFrame(
        {QStringLiteral("v.mov"), 5}, {24, 1}, {{12, 1}, 100}, FrameRateConversion::Hold);
    require(mapped.frame == 2, "Media frames follow the rule for other rates.");
}

void testViewerTransform() {
    // The display pass's letterbox (int truncation).
    require(ViewerTransform::fitRect({1920, 1080}, {1000, 1000}) == QRect(0, 219, 1000, 562),
            "Letterbox as the GPU computes it.");
    const ViewerMapping fit({}, {1920, 1080}, {1000, 1000});
    const QPointF centre = fit.fromNormalized({0.5, 0.5});
    require(near(centre.x(), 500.0) && near(centre.y(), 500.0), "Centre of the picture.");
    require(near(fit.toNormalized(centre).x(), 0.5) && near(fit.toNormalized(centre).y(), 0.5),
            "Widget <-> picture round trip.");
    // HiDPI: device target 2000x2000 at ratio 2 = the same logical geometry.
    const ViewerMapping hiDpi({}, {1920, 1080}, {2000, 2000}, 2.0);
    require(near(hiDpi.fromNormalized({0.5, 0.5}).x(), 500.0), "Device pixel ratio.");
    // Zoom around a point keeps that picture point under it.
    const QPointF anchor(300, 400);
    const QPointF before = fit.toNormalized(anchor);
    const ViewerTransform zoomed = fit.zoomedAt(2.0, anchor);
    const ViewerMapping after(zoomed, {1920, 1080}, {1000, 1000});
    require(near(zoomed.zoom, 2.0) && near(after.toNormalized(anchor).x(), before.x()) &&
                near(after.toNormalized(anchor).y(), before.y()),
            "Zoom keeps the anchor.");
    require(near(after.scale(), 2.0 * fit.scale()), "Zoom scales the picture.");
}

void testMaskOverlay() {
    const ViewerMapping mapping({}, {200, 100}, {200, 100}); // 1 px = 1 px
    std::vector<MaskOverlay::Edit> last;
    MaskOverlay rectangle(MaskOverlay::Kind::Rectangle, {0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 10, 0, 1});
    rectangle.setEditHandler([&last](const std::vector<MaskOverlay::Edit>& edits) { last = edits; });

    // Move: drag the body by (20, 10) px = (0.1, 0.1).
    require(rectangle.hitTest({100, 50}, mapping).handle == MaskOverlay::Handle::Body,
            "Inside = body.");
    require(rectangle.press({100, 50}, mapping, {}), "Press grabs the body.");
    rectangle.move({120, 60}, mapping, {});
    rectangle.release({120, 60}, mapping);
    require(near(rectangle.values()[0], 0.6) && near(rectangle.values()[1], 0.6) &&
                last.size() == 2,
            "Moving edits centre X / Y.");

    // Resize: the bottom-right corner (170, 85) dragged to (190, 95); the
    // opposite corner (70, 35) stays.
    const QPointF corner = rectangle.handlePosition({MaskOverlay::Handle::Corner, 2}, mapping);
    require(near(corner.x(), 170) && near(corner.y(), 85), "Corner position.");
    rectangle.press(corner, mapping, {});
    rectangle.move({190, 95}, mapping, {});
    rectangle.release({190, 95}, mapping);
    require(near(rectangle.values()[2], 0.6) && near(rectangle.values()[3], 0.6) &&
                near(rectangle.values()[0], 0.65) && near(rectangle.values()[1], 0.65),
            "Corner resize keeps the opposite corner.");

    // Rotation: drag the handle to the right of the centre = 90 degrees.
    const QPointF handle = rectangle.handlePosition({MaskOverlay::Handle::Rotation, 0}, mapping);
    require(rectangle.hitTest(handle, mapping).handle == MaskOverlay::Handle::Rotation,
            "Rotation handle.");
    rectangle.press(handle, mapping, {});
    const QPointF centre = mapping.fromNormalized({rectangle.values()[0], rectangle.values()[1]});
    rectangle.move(centre + QPointF(50, 0), mapping, {});
    rectangle.release({}, mapping);
    require(near(rectangle.values()[4], 90.0, 1e-3), "Rotation follows the handle.");

    // Spline: drag point 0.
    std::vector<float> values = EffectCatalog::instance()
                                    .find(QStringLiteral("mask.spline"))
                                    ->defaultValues();
    MaskOverlay spline(MaskOverlay::Kind::Spline, values);
    const QPointF point = spline.handlePosition({MaskOverlay::Handle::Point, 0}, mapping);
    require(spline.press(point, mapping, {}), "A spline point is grabbed.");
    spline.move(point + QPointF(10, 5), mapping, {});
    require(near(spline.values()[4], values[4] + 0.05) && near(spline.values()[5], values[5] + 0.05),
            "The point moves by the drag.");
    require(MaskOverlay::kindOf(QStringLiteral("mask.ellipse")) == MaskOverlay::Kind::Ellipse &&
                !MaskOverlay::kindOf(QStringLiteral("blur.gaussian")),
            "Only mask nodes get handles.");
}

float curveAt(const QString& expression, float x, std::array<float, 3> p = {2.0F, 0.0F, 0.0F}) {
    QString error;
    const auto curve = MathCurve::make(MathFunction::Custom, p, expression, false, &error);
    require(curve.has_value(), qPrintable(QStringLiteral("Parse failed: ") + expression + error));
    return (*curve)(x);
}

void testMathCurve() {
    const auto make = [](MathFunction function, std::array<float, 3> p, bool normalize) {
        return *MathCurve::make(function, p, {}, normalize);
    };
    // Each function exactly as written.
    for (const float x : {0.0F, 0.3F, 1.0F}) {
        require(near(make(MathFunction::Linear, {2.0F, 0.5F, 0.0F}, false)(x), 2.0 * x + 0.5),
                "Linear m·x + b.");
        require(near(make(MathFunction::Quadratic, {3.0F, -1.0F, 0.25F}, false)(x),
                     3.0 * x * x - x + 0.25),
                "Quadratic a·x² + b·x + c.");
        require(near(make(MathFunction::Exponential, {0.5F, 3.0F, 0.0F}, false)(x),
                     0.5 * std::exp(3.0 * x), 1e-4),
                "Exponential growth N0·e^(r·x).");
        require(near(make(MathFunction::Logistic, {2.0F, 10.0F, 0.4F}, false)(x),
                     2.0 / (1.0 + std::exp(-10.0 * (x - 0.4))), 1e-5),
                "Logistic growth L / (1 + e^(−k(x − x0))).");
    }
    // Normalized: f(0) = 0, f(1) = 1, affine in between.
    const MathCurve exponential = make(MathFunction::Exponential, {1.0F, 3.0F, 0.0F}, true);
    require(near(exponential(0.0F), 0.0) && near(exponential(1.0F), 1.0) &&
                near(exponential(0.5F), (std::exp(1.5) - 1.0) / (std::exp(3.0) - 1.0)),
            "Normalize maps the function onto 0..1.");
    require(exponential.formula().contains(QStringLiteral("e^(3·x)")), "Formula with numbers.");
    // Custom expressions: precedence, implicit products, functions, a b c.
    require(near(curveAt(QStringLiteral("x^a"), 0.5F), 0.25), "x^a with a = 2.");
    require(near(curveAt(QStringLiteral("-x^2"), 0.5F), -0.25), "Power binds before minus.");
    require(near(curveAt(QStringLiteral("2x + 3(x - 1)"), 0.5F), -0.5), "Implicit products.");
    require(near(curveAt(QStringLiteral("2^3^2"), 0.0F), 512.0), "Power is right-associative.");
    require(near(curveAt(QStringLiteral("min(x, b) + max(x, 0.75) + pow(x, 3)"), 0.5F,
                         {0.0F, 0.2F, 0.0F}),
                 0.2 + 0.75 + 0.125),
            "Two-argument functions.");
    require(near(curveAt(QStringLiteral("1 - (1 - x)^3"), 0.5F), 0.875), "Ease-out roll-off.");
    require(near(curveAt(QStringLiteral("sin(pi x / 2)"), 1.0F), 1.0), "Constants and sin.");
    require(near(curveAt(QStringLiteral("ln(e^x) + sqrt(abs(-4)) + floor(2.7)"), 0.5F), 4.5),
            "ln, sqrt, abs, floor.");
    require(near(curveAt(QStringLiteral("1.5e1 * x"), 1.0F), 15.0), "Number exponents.");
    // Undefined values are 0, overflow is limited (no NaN, no infinity).
    require(near(curveAt(QStringLiteral("ln(x - 1)"), 0.5F), 0.0) &&
                near(curveAt(QStringLiteral("sqrt(-x)"), 0.5F), 0.0) &&
                near(curveAt(QStringLiteral("(-x)^0.5"), 0.5F), 0.0),
            "Undefined values are 0.");
    require(near(curveAt(QStringLiteral("(-2)^3"), 0.0F), -8.0), "Odd integer powers of negatives.");
    require(curveAt(QStringLiteral("1/0"), 0.0F) == 1e30F && curveAt(QStringLiteral("0/0"), 0.0F) == 0.0F,
            "Division by zero is limited.");
    require(curveAt(QStringLiteral("exp(1000)"), 0.0F) > 9e29F &&
                curveAt(QStringLiteral("exp(1000)"), 0.0F) <= 1e30F,
            "Overflow is limited (exp at e^69).");
    // Errors are reported, not guessed.
    for (const char* bad : {"", "x +", "foo(x)", "(x", "min(x)", "x $ 2"}) {
        QString error;
        require(!MathCurve::make(MathFunction::Custom, {}, QString::fromLatin1(bad), false, &error) &&
                    !error.isEmpty(),
                "A broken expression must be refused with a message.");
    }
    QString deep;
    for (int i = 0; i < 20; ++i) {
        deep += QStringLiteral("(x+");
    }
    deep += QStringLiteral("1") + QString(20, QLatin1Char(')'));
    QString error;
    require(!MathCurve::make(MathFunction::Custom, {}, deep, false, &error),
            "Too deep expressions are refused (GPU stack).");
}

EffectInstance mathNode(MathFunction function, bool normalize = true) {
    EffectInstance math = EffectStack::instanceOf(QStringLiteral("mask.math"));
    math.values[0] = static_cast<float>(function);
    math.values[1] = normalize ? 1.0F : 0.0F;
    return math;
}

void testFalloff() {
    const EffectDefinition* definition = EffectCatalog::instance().find(QStringLiteral("mask.math"));
    require(definition && definition->outputStream() == EffectStream::Curve &&
                definition->inputPorts().empty() && definition->defaultText() == QLatin1String("x^a"),
            "The Math node puts out a curve.");
    // Every function parameter is shown only for its function.
    for (const EffectParameter& parameter : definition->parameters()) {
        require(parameter.id == QLatin1String("function") ||
                    parameter.id == QLatin1String("normalize") ||
                    (parameter.visibleIf == QLatin1String("function") &&
                     parameter.visibleFor.size() == 1),
                "Function parameters belong to one function.");
    }
    const auto rectangle = EffectCatalog::instance().find(QStringLiteral("mask.rectangle"));
    require(rectangle->port(EffectPorts::Second)->stream == EffectStream::Curve &&
                !rectangle->port(EffectPorts::Second)->required &&
                !rectangle->hasPort(EffectPorts::Main),
            "Mask generators have an optional Falloff (curve) port and stay generators.");

    // A 100 x 10 picture; rectangle 50 px wide, full height, feather 20 px.
    EffectStack stack;
    EffectInstance mask = node("mask.rectangle");
    mask.values = {0.5F, 0.5F, 0.5F, 2.0F, 0.0F, 20.0F, 0.0F, 1.0F};
    const int maskIndex = stack.addUnconnected(mask);
    const int maskId = stack.instances()[static_cast<std::size_t>(maskIndex)].nodeId;
    const int mathIndex = stack.addUnconnected(mathNode(MathFunction::Exponential));
    const int mathId = stack.instances()[static_cast<std::size_t>(mathIndex)].nodeId;
    require(stack.connect(maskId, EffectStack::MediaOut), "The mask shows as the picture.");
    require(stack.bestPort(mathId, maskId) == EffectPorts::Second &&
                stack.connect(mathId, maskId, EffectPorts::Second),
            "A curve wire snaps into the Falloff port.");
    require(!stack.canConnect(mathId, EffectStack::MediaOut) &&
                !stack.canConnect(EffectStack::MediaIn, maskId, EffectPorts::Second),
            "Curves and pictures never connect to each other.");
    require(EffectStack::fromJson(stack.toJson()) == stack, "Falloff wiring survives save / load.");

    const QImage picture = solid(0, 0, 0, 100, 10);
    const auto alphaAt = [&](const EffectStack& graph, int x) {
        return pixel(graph.chain({}).applyReference(picture), x, 5)[3];
    };
    // Pixel 80: 5.5 px outside the edge -> t = 0.5 - 5.5 / 20 = 0.225.
    const double t = 0.225;
    require(near(alphaAt(stack, 80), (std::exp(3.0 * t) - 1.0) / (std::exp(3.0) - 1.0), 1e-5),
            "The mask across the feather is exactly f(t) of the Math node.");
    EffectStack linear = stack;
    linear.setValues(mathIndex, mathNode(MathFunction::Linear).values);
    require(near(alphaAt(linear, 80), t), "Linear falloff = the distance itself.");
    EffectStack custom = stack;
    custom.setValues(mathIndex, mathNode(MathFunction::Custom, false).values);
    custom.setText(mathIndex, QStringLiteral("1 - (1 - x)^3"));
    require(near(alphaAt(custom, 80), 1.0 - std::pow(1.0 - t, 3.0), 1e-5),
            "A custom roll-off is evaluated in the mask.");
    require(near(alphaAt(custom, 50), 1.0) && near(alphaAt(custom, 99), 0.0),
            "Inside f(1), outside f(0).");
    EffectStack broken = custom;
    broken.setText(mathIndex, QStringLiteral("x +"));
    EffectStack bypassed = stack;
    bypassed.setEnabled(mathIndex, false);
    const double smooth = t * t * (3.0 - 2.0 * t);
    require(near(alphaAt(broken, 80), smooth) && near(alphaAt(bypassed, 80), smooth),
            "Without a valid, enabled curve the feather is smoothstep as before.");
    // Keyframes of the Math node apply per frame.
    EffectStack animated = linear;
    animated.toggleKey(mathIndex, 2, 0);
    animated.editValue(mathIndex, 2, 1.0F, 0, false);
    animated.editValue(mathIndex, 2, 3.0F, 10, true);
    animated.setValues(mathIndex, [&] {
        auto v = animated.instances()[static_cast<std::size_t>(mathIndex)].values;
        v[1] = 0.0F; // not normalized: the slope shows directly
        return v;
    }());
    EffectContext at5;
    at5.sourceFrame = 5;
    require(animated.isTimeDependent() &&
                near(pixel(animated.chain(at5).applyReference(picture), 80, 5)[3], 2.0 * t, 1e-5),
            "An animated curve is evaluated at the frame (slope 2 at frame 5).");
}

void testBackgroundAndComposite() {
    // Background: the colour with its opacity over the whole picture.
    EffectStack stack;
    EffectInstance background = node("composite.background");
    background.values = {0.2F, 0.4F, 1.5F, 0.5F}; // unclamped colour
    background.values = EffectCatalog::instance()
                            .find(QStringLiteral("composite.background"))
                            ->normalizedValues(background.values);
    const int index = stack.addUnconnected(background);
    const int id = stack.instances()[static_cast<std::size_t>(index)].nodeId;
    // Behind the clip: a new merge, Background = this node, Foreground = the clip.
    const int merge = stack.composite(id, true);
    require(merge >= 0 && stack.isConnected() && stack.sourceOf(EffectStack::MediaOut) ==
                stack.instances()[static_cast<std::size_t>(merge)].nodeId,
            "Merge behind the clip goes in front of Media Out.");
    const int mergeId = stack.instances()[static_cast<std::size_t>(merge)].nodeId;
    require(stack.sourceOf(mergeId, EffectPorts::Main) == id &&
                stack.sourceOf(mergeId, EffectPorts::Second) == EffectStack::MediaIn,
            "Background node below, clip above.");
    // A half-transparent clip over the background shows both.
    QImage clip = solid(1.0F, 0.0F, 0.0F, 8, 8);
    for (int y = 0; y < 8; ++y) {
        auto* p = reinterpret_cast<float*>(clip.scanLine(y));
        for (int x = 0; x < 8; ++x) {
            p[x * 4 + 3] = x < 4 ? 0.0F : 1.0F;
        }
    }
    const QImage out = stack.chain({}).applyReference(clip);
    require(near(pixel(out, 1, 1)[0], 0.2) && near(pixel(out, 1, 1)[2], 1.0) &&
                near(pixel(out, 1, 1)[3], 0.5),
            "Where the clip is transparent the background shows (its colour and opacity).");
    require(near(pixel(out, 6, 1)[0], 1.0) && near(pixel(out, 6, 1)[3], 1.0),
            "Where the clip is opaque it covers the background.");
    // Swap: now the background covers the clip.
    require(stack.swapInputs(merge) && stack.sourceOf(mergeId, EffectPorts::Second) == id,
            "Swap exchanges Background and Foreground.");
    require(!stack.swapInputs(index), "Only nodes with two picture inputs swap.");
    EffectStack over;
    over.addUnconnected(node("composite.background"));
    require(over.composite(over.instances()[0].nodeId, false) >= 0 &&
                over.sourceOf(over.instances()[1].nodeId, EffectPorts::Second) ==
                    over.instances()[0].nodeId,
            "Merge over the clip: the node is the Foreground.");
    EffectStack curve;
    curve.addUnconnected(mathNode(MathFunction::Linear));
    require(curve.composite(curve.instances()[0].nodeId, true) < 0,
            "A curve is no picture: no merge.");

    // Colours are keyframed like numbers (three floats).
    EffectInstance animated = node("composite.background");
    for (int channel = 0; channel < 3; ++channel) {
        animated.toggleKey(channel, 0);
        animated.editValue(channel, 0.0F, 0, false);
        animated.editValue(channel, 1.0F, 10, true);
    }
    const std::vector<float> mid = animated.valuesAt(5);
    require(near(mid[0], 0.5) && near(mid[1], 0.5) && near(mid[2], 0.5),
            "A keyed colour interpolates per channel.");
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    testTrack();
    testInstanceEdits();
    testStackAnimation();
    testClipTimeBase();
    testMediaChain();
    testViewerTransform();
    testMaskOverlay();
    testMathCurve();
    testFalloff();
    testBackgroundAndComposite();
    std::printf("effect_animation_tests passed\n");
    return 0;
}
