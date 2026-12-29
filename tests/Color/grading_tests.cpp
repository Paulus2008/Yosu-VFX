#include "Suites.h"

#include "Support/GpuComposition.h"
#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Grading/ShotMatch.h"
#include "backend/Effects/Roto/RotoParameters.h"

#include <QJsonDocument>
#include <QTemporaryDir>

#include <cmath>
#include <limits>

using namespace fxtest;

namespace {

using Rgb = std::array<float, 3>;

QImage solid(const Rgb& color, int width = 8, int height = 8) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            std::copy(color.begin(), color.end(), row + x * 4);
            row[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

// Hues across, brightness down (below 0 and far above 1), some transparent pixels.
QImage chart(int width, int height, float brightest = 40.0F) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        const float level = brightest * std::pow(static_cast<float>(y) / static_cast<float>(height - 1), 3.0F);
        for (int x = 0; x < width; ++x) {
            const float turn = 6.2831853F * static_cast<float>(x) / static_cast<float>(width);
            const float saturation = 0.5F + 0.5F * std::sin(5.0F * turn);
            for (int c = 0; c < 3; ++c) {
                const float wave = 0.5F + 0.6F * std::cos(turn - 2.0943951F * static_cast<float>(c));
                row[x * 4 + c] = level * (1.0F + saturation * (wave - 1.0F));
            }
            row[x * 4 + 3] = (x / 7 + y / 5) % 6 == 0 ? 0.35F : 1.0F;
        }
    }
    return image;
}

Rgb at(const QImage& image, int x, int y) {
    const float* p = floatPixel(image, x, y);
    return {p[0], p[1], p[2]};
}

bool close(const Rgb& a, const Rgb& b, float tolerance = 1e-3F) {
    for (std::size_t c = 0; c < 3; ++c) {
        if (std::abs(a[c] - b[c]) > tolerance * std::max(1.0F, std::abs(b[c]))) {
            return false;
        }
    }
    return true;
}

Rgb graded(const ColorGrade& grade, const Rgb& color, const GradeFrame& frame = {}) {
    return at(grade.chain(frame).applyReference(solid(color)), 4, 4);
}

ColorGrade gradeOf(GradeStage stage) {
    ColorGrade grade;
    grade.stages = {std::move(stage)};
    return grade;
}

GradeStage exposure(float stops) {
    GradeStage stage;
    stage.correction.exposureStops = stops;
    return stage;
}

float hueOf(const Rgb& rgb) {
    const float code[3] = {EffectKernels::gradeEncode(rgb[0], 1), EffectKernels::gradeEncode(rgb[1], 1), EffectKernels::gradeEncode(rgb[2], 1)};
    return EffectKernels::GradeColor::of(code, true).hue;
}

void testCurves() {
    std::printf("-- Curves: neutral, tones, hue\n");
    GradeCurves curves;
    require(curves.isIdentity() && gradeOf({}).chain().isEmpty(), "Curves nobody touched must cost nothing.");
    curves.insert(GradeCurveKind::Luma, {0.5F, 0.5F});
    require(curves.isIdentity(), "A point on the diagonal changes nothing.");

    // Monotone: no overshoot between steep points.
    curves.setPoints(GradeCurveKind::Red, {{0.0F, 0.0F}, {0.4F, 0.05F}, {0.45F, 0.9F}, {1.0F, 1.0F}});
    float last = -1.0F;
    for (int i = 0; i <= 400; ++i) {
        const float y = curves.valueAt(GradeCurveKind::Red, static_cast<float>(i) / 400.0F);
        require(y >= last - 1e-6F && y >= -1e-6F && y <= 1.0F + 1e-6F, "A rising curve must rise and stay inside.");
        last = y;
    }
    // Bad input: no numbers, the same place twice, too many points.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    GradeCurves odd;
    odd.setPoints(GradeCurveKind::Blue, {{nan, 0.0F}, {0.3F, 0.2F}, {0.3F, 0.8F}, {2.0F, -3.0F}});
    require(odd.points(GradeCurveKind::Blue).size() == 2 && odd.points(GradeCurveKind::Blue).back() == GradeCurves::Point{1.0F, 0.0F},
            "Points must be sorted out.");
    odd.setPoints(GradeCurveKind::Blue, {{0.5F, 0.5F}});
    require(odd.isNeutral(GradeCurveKind::Blue), "One point is no curve.");
    for (int i = 0; i < 100; ++i) {
        odd.insert(GradeCurveKind::Green, {static_cast<float>(i) / 100.0F + 0.004F, 0.7F});
    }
    require(odd.points(GradeCurveKind::Green).size() == GradeCurves::MaximumPoints, "The number of points is limited.");
    odd.move(GradeCurveKind::Green, 3, {0.9F, 0.4F});
    const GradeCurves::Points& moved = odd.points(GradeCurveKind::Green);
    require(moved[3].x < moved[4].x && moved[3].x > moved[2].x, "A point stays between its neighbours.");

    // Luma up by one step of the scale is a gain of 2 (one stop) at every level.
    GradeStage stop;
    stop.curves.setPoints(GradeCurveKind::Luma, {{0.0F, 1.0F / 17.52F}, {1.0F - 1.0F / 17.52F, 1.0F}});
    for (const float level : {0.02F, 0.18F, 1.0F, 30.0F}) {
        const Rgb result = graded(gradeOf(stop), {level, level * 0.5F, level * 0.25F});
        require(close(result, {level * 2.0F, level, level * 0.5F}, 4e-3F), "A step on ACEScct must be a gain that keeps the colour.");
    }
    // Beyond the scale the end goes on: nothing is clamped.
    require(graded(gradeOf(stop), {1000.0F, 1000.0F, 1000.0F})[0] > 1900.0F, "Highlights beyond the scale must not clip.");

    // Red to green by hue vs hue, blue untouched.
    GradeStage hue;
    hue.curves.setPoints(GradeCurveKind::HueHue, {{0.0F, 0.5F + 1.0F / 3.0F}, {1.0F / 6.0F, 0.5F}, {0.5F, 0.5F}, {5.0F / 6.0F, 0.5F}});
    const Rgb red{0.8F, 0.08F, 0.08F};
    const Rgb blue{0.08F, 0.08F, 0.8F};
    const Rgb turned = graded(gradeOf(hue), red);
    require(std::abs(hueOf(turned) - 1.0F / 3.0F) < 0.01F, "Red must become green.");
    require(close(graded(gradeOf(hue), blue), blue, 2e-3F), "Blue must stay.");
    // Greys have no hue: the curves by hue leave them alone.
    hue.curves.setPoints(GradeCurveKind::HueSaturation, {{0.0F, 1.0F}, {0.5F, 1.0F}});
    hue.curves.setPoints(GradeCurveKind::HueLuma, {{0.0F, 1.0F}, {0.5F, 1.0F}});
    require(close(graded(gradeOf(hue), {0.18F, 0.18F, 0.18F}), {0.18F, 0.18F, 0.18F}), "Grey must stay grey.");
    // The circle joins.
    require(std::abs(hue.curves.valueAt(GradeCurveKind::HueHue, 0.0F) - hue.curves.valueAt(GradeCurveKind::HueHue, 1.0F)) < 1e-5F,
            "A curve over hue must join at its ends.");
    // Lum vs sat 0 at the dark end: shadows grey, lights as they are.
    GradeStage dark;
    dark.curves.setPoints(GradeCurveKind::LumaSaturation, {{0.0F, 0.0F}, {0.3F, 0.0F}, {0.5F, 0.5F}, {1.0F, 0.5F}});
    const Rgb shadow = graded(gradeOf(dark), {0.02F, 0.01F, 0.01F});
    require(std::abs(shadow[0] - shadow[1]) < 1e-4F, "Shadows must lose their colour.");
    require(close(graded(gradeOf(dark), {4.0F, 2.0F, 2.0F}), {4.0F, 2.0F, 2.0F}, 2e-3F), "Lights must keep theirs.");
    // Sat vs sat: twice as much.
    GradeStage strong;
    strong.curves.setPoints(GradeCurveKind::SaturationSaturation, {{0.0F, 1.0F}, {1.0F, 1.0F}});
    const Rgb vivid = graded(gradeOf(strong), {0.3F, 0.2F, 0.2F});
    require(vivid[0] / vivid[1] > 2.2F && vivid[0] / vivid[1] < 2.3F, "Twice the chroma on a log scale squares the ratio.");
}

void testQualifier() {
    std::printf("-- Qualifier: ranges, picker, clean-up\n");
    GradeQualifier q;
    require(!q.isActive(), "Off as long as nobody turns it on.");
    const Rgb skin{0.45F, 0.26F, 0.18F};
    const Rgb sky{0.12F, 0.25F, 0.6F};
    q.pick({skin}, true, false);
    require(q.isActive(), "Picking turns it on.");
    const auto keyOf = [](const GradeQualifier& qualifier, const Rgb& color) {
        EffectChain chain;
        qualifier.append(&chain, true, 1.0F);
        return floatPixel(chain.applyReference(solid(color)), 4, 4)[3];
    };
    require(keyOf(q, skin) > 0.99F && keyOf(q, sky) < 0.01F, "The key must hold what was picked and nothing else.");
    const Rgb paler{4.0F, 2.4F, 1.7F};
    const float before = keyOf(q, paler);
    q.pick({paler}, true, true);
    require(before < 0.9F && keyOf(q, paler) > 0.99F && keyOf(q, skin) > 0.99F && keyOf(q, sky) < 0.01F, "Adding must widen the key.");
    // Around red the hue passes 0.
    GradeQualifier reds;
    reds.pick({{0.8F, 0.05F, 0.12F}, {0.8F, 0.12F, 0.05F}}, true, false);
    require(reds.hueWidth < 0.3F && keyOf(reds, {0.8F, 0.08F, 0.08F}) > 0.99F && keyOf(reds, {0.08F, 0.8F, 0.08F}) < 0.01F,
            "Reds on both sides of 0 are one range.");
    // A grey is picked by its brightness.
    GradeQualifier grey;
    grey.pick({{0.18F, 0.18F, 0.18F}}, true, false);
    require(!grey.hueOn && keyOf(grey, {0.18F, 0.18F, 0.18F}) > 0.99F && keyOf(grey, {5.0F, 5.0F, 5.0F}) < 0.01F, "A grey has no hue to key.");
    GradeQualifier inverted = q;
    inverted.invert = true;
    require(keyOf(inverted, skin) < 0.01F && keyOf(inverted, sky) > 0.99F, "Inverted: everything else.");
    // Clean black and white push the ends of the key; blur softens its edge.
    GradeQualifier soft = q;
    soft.luma.soft = 0.5F;
    soft.cleanBlack = 0.3F;
    soft.cleanWhite = 0.3F;
    EffectChain clean;
    soft.append(&clean, true, 1.0F);
    require(clean.passes().back().kernel == EffectKernel::MatteLevels, "Clean-up comes after the key.");
    soft.denoise = 6.0F;
    soft.blur = 6.0F;
    EffectChain full;
    soft.append(&full, true, 0.5F);
    require(full.passes().front().kernel == EffectKernel::BlurHorizontal && full.passes().front().parameters[1] == 3.0F,
            "Pixels of the timeline must scale with the picture.");
}

void testWindows() {
    std::printf("-- Windows: shapes, keys, trackers\n");
    GradeFrame frame;
    frame.context.pictureSize = {160, 90};
    const QImage grey = solid({0.18F, 0.18F, 0.18F}, 160, 90);
    const auto bright = [&](const GradeStage& stage, int x, int y) {
        return at(gradeOf(stage).chain(frame).applyReference(grey), x, y)[0] / 0.18F;
    };
    for (const auto kind : {GradeWindow::Kind::Circle, GradeWindow::Kind::Rectangle, GradeWindow::Kind::Path, GradeWindow::Kind::Gradient}) {
        GradeStage stage = exposure(1.0F);
        stage.window = GradeWindow::of(kind);
        require(stage.window.kind() == kind && GradeWindow::fromJson(stage.window.toJson()) == stage.window, "A window must survive JSON.");
        EffectInstance node = *stage.window.node();
        const bool path = kind == GradeWindow::Kind::Path;
        const int feather = path ? static_cast<int>(RotoValues::Feather) : MaskValues::featherOf(node.effectId);
        const int invert = path ? static_cast<int>(RotoValues::Invert) : MaskValues::invertOf(node.effectId);
        node.values[static_cast<std::size_t>(feather)] = 6.0F;
        stage.window.shape = {};
        stage.window.shape.append(node);
        const bool gradient = kind == GradeWindow::Kind::Gradient;
        const int inX = 80;
        const int inY = gradient ? 20 : 45;
        const int outX = 4;
        const int outY = gradient ? 80 : 4;
        require(std::abs(bright(stage, inX, inY) - 2.0F) < 1e-3F && std::abs(bright(stage, outX, outY) - 1.0F) < 1e-3F,
                QStringLiteral("window %1 must grade its inside only").arg(static_cast<int>(kind)));
        node.values[static_cast<std::size_t>(invert)] = 1.0F;
        stage.window.shape = {};
        stage.window.shape.append(node);
        require(std::abs(bright(stage, inX, inY) - 1.0F) < 1e-3F && std::abs(bright(stage, outX, outY) - 2.0F) < 1e-3F,
                "Inverted it must grade the outside.");
    }

    // Keys: the circle travels from left to right.
    GradeStage moving = exposure(1.0F);
    EffectInstance circle = *GradeWindow::of(GradeWindow::Kind::Circle).node();
    circle.values = {0.2F, 0.5F, 0.2F, 0.35F, 0.0F, 4.0F, 0.0F, 1.0F, 1.0F, 1.0F, 0.0F};
    circle.toggleKey(MaskValues::CenterX, 0);
    circle.editValue(MaskValues::CenterX, 0.8F, 10, true);
    moving.window.shape.append(circle);
    require(moving.window.isTimeDependent() && gradeOf(moving).isTimeDependent(), "A window with keys changes over time.");
    require(bright(moving, 32, 45) > 1.99F && bright(moving, 128, 45) < 1.01F, "At the start it is left.");
    frame.context.sourceFrame = 10;
    require(bright(moving, 32, 45) < 1.01F && bright(moving, 128, 45) > 1.99F, "At the end it is right.");
    const ColorGrade later = gradeOf(moving).withKeysMoved([](std::int64_t at) { return at * 2; });
    require(later.stages[0].window.node()->animation.isEmpty() == false && at(later.chain(frame).applyReference(grey), 80, 45)[0] > 0.35F,
            "Keys must move with a retimed clip.");

    // A tracker that shifts, turns and scales: every shape follows.
    EffectStack graph;
    const EffectInstance tracker = EffectStack::instanceOf(QStringLiteral("transform.tracker"));
    require(!tracker.effectId.isEmpty(), "There must be a tracker node.");
    const int added = graph.addUnconnected(tracker);
    const int trackerId = graph.instances()[static_cast<std::size_t>(added)].nodeId;
    frame.graph = &graph;
    require(graph.motionOf(trackerId, frame.context).has_value() && !graph.motionOf(999, frame.context),
            "A tracker nobody wired must tell its motion, another id none.");
}

void testStages() {
    std::printf("-- Stages: serial, parallel, keys, JSON\n");
    ColorGrade serial;
    serial.stages = {exposure(1.0F), exposure(1.0F)};
    require(close(graded(serial, {0.1F, 0.2F, 0.3F}), {0.4F, 0.8F, 1.2F}), "Serial stages multiply.");
    ColorGrade parallel = serial;
    parallel.stages[1].parallel = true;
    require(close(graded(parallel, {0.1F, 0.2F, 0.3F}), {0.3F, 0.6F, 0.9F}), "Parallel stages add what they change.");
    parallel.stages.push_back(exposure(2.0F));
    parallel.stages.back().parallel = true;
    parallel.stages.push_back(exposure(-1.0F));
    require(close(graded(parallel, {0.1F, 0.2F, 0.3F}), {0.3F, 0.6F, 0.9F}), "(1 + 1 + 1 + 3) / 2 of the picture.");
    parallel.stages[1].enabled = false;
    require(close(graded(parallel, {0.1F, 0.2F, 0.3F}), {0.25F, 0.5F, 0.75F}), "A stage that is off adds nothing.");
    parallel.enabled = false;
    require(parallel.chain().isEmpty(), "A grade that is off has no pass.");

    // A keyed stage inside a parallel run; the hold stack must balance.
    ColorGrade keyed;
    keyed.stages = {exposure(1.0F), exposure(1.0F), exposure(1.0F)};
    keyed.stages[1].parallel = true;
    keyed.stages[1].qualifier.pick({{0.8F, 0.05F, 0.05F}}, true, false);
    keyed.stages[2].window = GradeWindow::of(GradeWindow::Kind::Circle);
    EffectInstance sharp = *keyed.stages[2].window.node();
    sharp.values[MaskValues::Feather] = 0.0F;
    keyed.stages[2].window.shape.setValues(0, sharp.values);
    keyed.stages[2].qualifier.pick({{0.8F, 0.05F, 0.05F}}, true, false);
    keyed.stages[2].qualifier.luma.on = false;
    require(close(graded(keyed, {0.05F, 0.05F, 0.8F}), {0.1F, 0.1F, 1.6F}), "Blue gets the first stage only.");
    const Rgb red = graded(keyed, {0.8F, 0.05F, 0.05F});
    require(red[0] > 4.0F && red[0] < 4.9F, "Red gets all three.");
    // The key as a picture.
    GradeFrame key;
    key.keyOf = 1;
    require(close(graded(keyed, {0.8F, 0.05F, 0.05F}, key), {1.0F, 1.0F, 1.0F}) && close(graded(keyed, {0.05F, 0.05F, 0.8F}, key), {0.0F, 0.0F, 0.0F}),
            "The key must be a grey picture.");
    key.keyOf = 0;
    require(close(graded(keyed, {0.3F, 0.3F, 0.3F}, key), {1.0F, 1.0F, 1.0F}), "A stage without a key works everywhere.");

    keyed.stages[0].name = QStringLiteral("Base");
    keyed.stages[1].curves.setPoints(GradeCurveKind::HueSaturation, {{0.1F, 0.2F}, {0.6F, 0.9F}});
    const QJsonObject json = QJsonDocument::fromJson(QJsonDocument(keyed.toJson()).toJson()).object();
    require(ColorGrade::fromJson(json) == keyed && ColorGrade::isGrade(json), "All stages must survive JSON.");
    // A project from before there were stages.
    QJsonObject old = exposure(1.5F).toJson();
    old.insert(QStringLiteral("enabled"), false);
    const ColorGrade migrated = ColorGrade::fromJson(old);
    require(migrated.stages.size() == 1 && !migrated.enabled && migrated.stages[0].enabled && migrated.stages[0].correction.exposureStops == 1.5F,
            "An old grade must become the first stage.");
    require(ColorGrade::fromJson({}) == ColorGrade(), "Nothing is a neutral grade.");
}

void testTables() {
    std::printf("-- Tables: .cube in and out\n");
    const QByteArray identity = CubeLut::fromLattice(QStringLiteral("same"), 5, CubeLut::lattice(5))->toText();
    QString error;
    const CubeLut::Handle same = CubeLut::parse(identity, QStringLiteral("file"), &error);
    require(same && same->size() == 5 && same->name() == QLatin1String("same"), error);
    GradeStage stage;
    stage.lut = {same, LutCode::Working, 1.0F};
    const Rgb color{0.13F, 0.77F, 0.42F};
    require(close(graded(gradeOf(stage), color), color, 1e-5F), "A table of the identity must change nothing.");
    // Half and half.
    const QImage dark = [] {
        QImage lattice = CubeLut::lattice(17);
        for (int y = 0; y < lattice.height(); ++y) {
            auto* row = reinterpret_cast<float*>(lattice.scanLine(y));
            for (int x = 0; x < lattice.width() * 4; ++x) {
                row[x] *= 0.5F;
            }
        }
        return lattice;
    }();
    stage.lut = {CubeLut::fromLattice(QStringLiteral("half"), 17, dark), LutCode::Working, 0.5F};
    require(close(graded(gradeOf(stage), color), {0.75F * color[0], 0.75F * color[1], 0.75F * color[2]}, 1e-4F), "The amount must blend.");
    // Curves, a range of their own, comments, line ends of another system.
    const CubeLut::Handle curves = CubeLut::parse("# made by hand\r\nLUT_1D_SIZE 3\r\nDOMAIN_MIN 0 0 0\r\nDOMAIN_MAX 2 2 2\r\n\r\n0 0 0\r\n1 0.5 1\r\n2 2 0\r\n",
                                                  QStringLiteral("c"), &error);
    require(curves && curves->isCurves(), error);
    stage.lut = {curves, LutCode::Working, 1.0F};
    require(close(graded(gradeOf(stage), {0.5F, 0.5F, 1.5F}), {0.5F, 0.25F, 0.5F}, 1e-5F), "A table per channel must be read per channel.");
    // Broken files say why.
    for (const char* text : {"", "LUT_3D_SIZE 2\n0 0 0\n", "LUT_3D_SIZE 1\n0 0 0\n", "LUT_3D_SIZE 200\n", "LUT_1D_SIZE 2\n0 0\n1 1 1\n",
                             "LUT_1D_SIZE 2\nnan 0 0\n1 1 1\n", "LUT_1D_SIZE 2\nDOMAIN_MAX 0 0 0\n0 0 0\n1 1 1\n", "LUT_3D_SIZE 99999999999999\n",
                             "\x89PNG\r\n\x1a\n"}) {
        error.clear();
        require(!CubeLut::parse(text, QString(), &error) && !error.isEmpty(), QStringLiteral("a broken table was taken: %1").arg(QLatin1String(text)));
    }
    // With the project; a damaged one is left out.
    QJsonObject saved = same->toJson();
    require(CubeLut::fromJson(saved) && CubeLut::fromJson(saved)->identity() == same->identity(), "A table must survive JSON.");
    saved.insert(QStringLiteral("points"), 7);
    require(!CubeLut::fromJson(saved), "A table of the wrong size must not be read.");

    // The grade as a table and back: the same colours.
    ColorGrade look;
    look.stages = {exposure(0.7F), GradeStage()};
    look.stages[0].correction.saturation = 0.7F;
    look.stages[1].curves.setPoints(GradeCurveKind::Luma, {{0.0F, 0.02F}, {0.4F, 0.36F}, {0.6F, 0.65F}, {1.0F, 0.98F}});
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("look.cube"));
    require(look.baked(QStringLiteral("Look \"1\""), 65, true)->save(path, &error), error);
    const CubeLut::Handle loaded = CubeLut::load(path, &error);
    require(loaded != nullptr, error);
    GradeStage applied;
    applied.lut = {loaded, GradeLut::codeFor(*loaded, true), 1.0F};
    require(applied.lut.code == LutCode::AcesCct, "The file must say which values it wants.");
    for (const Rgb& probe : {Rgb{0.18F, 0.18F, 0.18F}, Rgb{0.9F, 0.4F, 0.2F}, Rgb{6.0F, 7.0F, 9.0F}, Rgb{0.02F, 0.03F, 0.05F}}) {
        require(close(graded(gradeOf(applied), probe), graded(look, probe), 0.012F), "The table must look like the grade.");
    }
    require(!CubeLut::load(directory.filePath(QStringLiteral("missing.cube")), &error) && !error.isEmpty(), "A missing file must be told.");
}

void testShotMatch() {
    std::printf("-- Shot match\n");
    const QImage reference = chart(320, 180, 3.0F);
    // Another exposure and balance come back almost whole; lost colour as far as
    // curves can tell it.
    for (const auto& [saturation, share] : {std::pair(1.0F, 0.12F), std::pair(0.6F, 0.45F)}) {
        ColorGrade other;
        other.stages = {exposure(-1.2F)};
        other.stages[0].correction.slope = {1.3F, 1.0F, 0.7F};
        other.stages[0].correction.saturation = saturation;
        const QImage shot = other.chain().applyReference(reference);
        const std::optional<GradeStage> match = ShotMatch::match(shot, reference, true);
        require(match.has_value(), "Two pictures must match.");
        const float before = ShotMatch::difference(shot, reference, true);
        const float after = ShotMatch::difference(gradeOf(*match).chain().applyReference(shot), reference, true);
        std::printf("   saturation %.1f: distance %.4f -> %.4f\n", static_cast<double>(saturation), static_cast<double>(before), static_cast<double>(after));
        require(after < share * before, "The shot must come close to the reference.");
    }
    const std::optional<GradeStage> same = ShotMatch::match(reference, reference, true);
    require(same && ShotMatch::difference(gradeOf(*same).chain().applyReference(reference), reference, true) < 0.003F, "Two equal shots need no change.");
    QImage clear(8, 8, QImage::Format_RGBA32FPx4);
    clear.fill(Qt::transparent);
    require(!ShotMatch::match(clear, reference, true) && !ShotMatch::match(QImage(), reference, true), "Nothing cannot be matched.");
    require(ShotMatch::match(solid({0.0F, 0.0F, 0.0F}), reference, true).has_value(), "A black picture must not upset it.");
}

void testOnGpu() {
    std::printf("-- GPU against CPU, 4K cost\n");
    const QSize size(256, 144);
    GpuComposition gpu(size);
    if (!gpu.isAvailable()) {
        return;
    }
    const QImage picture = chart(size.width(), size.height());
    GradeFrame frame;
    frame.context.pictureSize = size;
    ColorGrade curves;
    for (int kind = 0; kind < GradeCurveKinds; ++kind) {
        curves.stages[0].curves.setPoints(static_cast<GradeCurveKind>(kind), {{0.0F, 0.1F}, {0.3F, 0.42F}, {0.6F, 0.55F}, {0.95F, 0.8F}});
    }
    ColorGrade all;
    all.stages = {exposure(0.5F), exposure(-0.5F), curves.stages[0]};
    all.stages[0].window = GradeWindow::of(GradeWindow::Kind::Gradient);
    all.stages[1].parallel = true;
    all.stages[1].qualifier.pick({{0.8F, 0.3F, 0.1F}}, true, false);
    all.stages[1].qualifier.denoise = 3.0F;
    all.stages[1].qualifier.blur = 4.0F;
    all.stages[1].qualifier.cleanBlack = 0.1F;
    all.stages[1].window = GradeWindow::of(GradeWindow::Kind::Path);
    QImage warm = CubeLut::lattice(33);
    for (int y = 0; y < warm.height(); ++y) {
        auto* row = reinterpret_cast<float*>(warm.scanLine(y));
        for (int x = 0; x < warm.width(); ++x) {
            row[x * 4] = std::pow(row[x * 4], 0.8F);
            row[x * 4 + 2] *= 0.7F;
        }
    }
    ColorGrade table;
    table.stages[0].lut = {CubeLut::fromLattice(QStringLiteral("warm"), 33, warm), LutCode::AcesCct, 0.8F};
    ColorGrade gamma = table;
    gamma.stages[0].lut.code = LutCode::Gamma24;
    ColorGrade perChannel;
    perChannel.stages[0].lut = {CubeLut::parse("LUT_1D_SIZE 4\n0 0 0\n.2 .4 .3\n.7 .6 .5\n1 .9 .8\n", QStringLiteral("p")), LutCode::Gamma24, 1.0F};
    GradeFrame key = frame;
    key.keyOf = 1;
    const std::pair<const char*, EffectChain> cases[]{
        {"curves", curves.chain(frame)}, {"stages", all.chain(frame)},   {"key", all.chain(key)},
        {"table", table.chain(frame)},   {"gamma", gamma.chain(frame)}, {"channels", perChannel.chain(frame)}};
    for (const auto& [name, chain] : cases) {
        FrameComposition composition;
        composition.primary.grade = chain;
        // Relative to the values, which reach 40.
        const PictureDifference d = pictureDifference(gpu.render(composition, picture), chain.applyReference(picture));
        std::printf("   %-9s %2d passes, largest %.5f, mean %.6f\n", name, chain.size(), d.largest, d.mean);
        require(d.mean < 5e-4 && d.apart < 0.02, QStringLiteral("GPU and CPU differ: %1").arg(QLatin1String(name)));
    }

    const QSize uhd(3840, 2160);
    GpuComposition large(uhd);
    const QImage frame4k = chart(uhd.width(), uhd.height());
    GradeFrame at4k;
    at4k.context.pictureSize = uhd;
    FrameComposition plain;
    plain.primary.grade = exposure(0.5F).isActive() ? gradeOf(exposure(0.5F)).chain(at4k) : EffectChain();
    const double base = large.cost(plain, frame4k);
    std::printf("   4K: one stage %.1f ms with upload and download\n", base);
    for (const auto& [name, grade] : {std::pair<const char*, const ColorGrade&>("curves", curves), {"table", table}, {"stages", all}}) {
        FrameComposition composition;
        composition.primary.grade = grade.chain(at4k);
        const double cost = large.cost(composition, frame4k) - base;
        std::printf("   4K: %-7s %+.1f ms\n", name, cost);
        require(cost < 40.0, QStringLiteral("%1 is too slow for a frame").arg(QLatin1String(name)));
    }
}

} // namespace

void colortests::testGrading() {
    testCurves();
    testQualifier();
    testWindows();
    testStages();
    testTables();
    testShotMatch();
    testOnGpu();
}
