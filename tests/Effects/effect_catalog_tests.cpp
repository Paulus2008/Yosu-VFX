// Effect library (catalog, categories, stack, chain limits, transitions, CPU
// reference kernels), audio mix gains and the project form of both
// (TimelineProcessing). No GPU needed; the GPU kernels are compared with the
// same reference in vulkan_export_tests.
#include "App/Color/Controls/ToneBalance.h"
#include "Support/StartingTracks.h"
#include "App/Project/TimelineComposer.h"
#include "App/Project/TimelineProcessing.h"
#include "App/Timeline/TimelineEffectRules.h"
#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Effects/Grading/ColorCorrection.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Grading/GradeCompare.h"
#include "backend/Effects/Grading/GradeLooks.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Stack/NodeView.h"
#include "backend/Tracking/Camera/CameraTrackData.h"

#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

bool near(float a, float b, float tolerance = 1e-5F) {
    return std::abs(a - b) <= tolerance;
}

const float* pixel(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

QImage solid(float r, float g, float b, int width = 16, int height = 16) {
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

void testCatalog() {
    const EffectCatalog& catalog = EffectCatalog::instance();
    require(effectCategories().size() == 15, "Fifteen categories expected (Deep, Motion, Text, 3D, Simulation and Plugin included).");
    std::set<QString> ids;
    for (const EffectCategory category : effectCategories()) {
        const auto effects = catalog.inCategory(category);
        // Those of others come when they are found on the computer.
        require(!effects.empty() || category == EffectCategory::Plugin, "A category has no effects.");
        for (const EffectDefinition* effect : effects) {
            require(effect->category() == category, "An effect is listed in a foreign category.");
            require(ids.insert(effect->id()).second, "Duplicate effect id.");
            for (const EffectParameter& parameter : effect->parameters()) {
                require(!(parameter.unit + parameter.label).contains(QChar(0x00C2)), "A unit or label was read in the wrong encoding.");
            }
            // The luma and chroma keyer keep the ids they were saved with.
            const bool moved = category == EffectCategory::Keying && effect->id().startsWith(QLatin1String("mask."));
            require(moved || effect->id().startsWith(effectCategoryId(category)),
                    "Effect ids start with their category id.");
            // Defaults build a chain within the limits.
            EffectChain chain;
            require(effect->build(effect->defaultValues(), {0, 10}, &chain),
                    "An effect does not build with its defaults.");
        }
    }
    require(ids.size() == catalog.all().size(), "Some effects have no category.");
    std::printf("catalog: %zu effects in %zu categories\n", ids.size(), effectCategories().size());
}

void testStack() {
    EffectStack stack;
    require(!stack.append(QStringLiteral("does.not.exist")), "Unknown ids must be rejected.");
    require(stack.append(QStringLiteral("blur.gaussian")) &&
                stack.append(QStringLiteral("color.blackWhite")) &&
                stack.append(QStringLiteral("transition.fadeOut")),
            "Adding catalog effects failed.");
    require(stack.move(2, 0) && stack.instances()[0].effectId == QStringLiteral("transition.fadeOut"),
            "Moving an effect failed.");
    require(!stack.move(0, 3), "Moving past the end must fail.");
    require(stack.setEnabled(1, false), "Disabling failed.");
    require(stack.isTimeDependent(), "A fade makes the stack time-dependent.");
    // JSON round trip, including unknown ids from newer versions.
    stack.append(EffectInstance{QStringLiteral("future.effect"), {1.0F}, true});
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    require(loaded == stack, "The stack did not survive JSON.");
    bool complete = false;
    const EffectChain chain = stack.chain({0, 100}, &complete);
    require(complete, "A small stack must fit.");
    // fadeOut far from the end adds nothing; blur disabled; B&W one pass.
    require(chain.size() == 1 && chain.passes()[0].kernel == EffectKernel::Monochrome,
            "Disabled, unknown and inactive effects must not build passes.");

    // No pass limit: 100 blurs (200 passes) all arrive.
    EffectStack many;
    for (int index = 0; index < 100; ++index) {
        many.append(QStringLiteral("blur.gaussian"));
    }
    const EffectChain unlimited = many.chain({}, &complete);
    require(complete && unlimited.size() == 200, "A long stack lost effects.");
    std::printf("stack: %d passes, nothing dropped\n", unlimited.size());

    // Wide blur: pre-blur plus strided passes, taps per side bounded.
    EffectChain wide;
    require(wide.appendGaussian(900.0F) && wide.size() == 4, "Wide blur must be strided.");
    for (const EffectPass& pass : wide.passes()) {
        require(pass.parameters[1] / pass.parameters[2] <= EffectChain::MaximumTapsPerSide,
                "A blur pass has too many taps.");
    }
    const float step = wide.passes()[2].parameters[2];
    const float total = wide.passes()[0].parameters[0] * wide.passes()[0].parameters[0] +
                        wide.passes()[2].parameters[0] * wide.passes()[2].parameters[0];
    require(step > 1.0F && std::abs(std::sqrt(total) - 300.0F) < 1e-2F,
            "The strided blur must add up to sigma = radius / 3.");
    std::printf("blur 900 px: pre-blur sigma %.0f, strided step %.0f\n",
                wide.passes()[0].parameters[0], step);
}

void testTransitions() {
    EffectStack stack;
    stack.append(EffectInstance{QStringLiteral("transition.fadeIn"), {4.0F, 0.0F, 0.0F, 0.0F}, true});
    stack.append(EffectInstance{QStringLiteral("transition.fadeOut"), {4.0F, 1.0F, 1.0F, 1.0F}, true});
    const QImage grey = solid(0.5F, 0.5F, 0.5F);
    const float start = pixel(stack.chain({0, 20}).applyReference(grey), 3, 3)[0];
    const float half = pixel(stack.chain({2, 20}).applyReference(grey), 3, 3)[0];
    const float middle = pixel(stack.chain({10, 20}).applyReference(grey), 3, 3)[0];
    const float end = pixel(stack.chain({19, 20}).applyReference(grey), 3, 3)[0];
    std::printf("fades: start %.3f, frame 2 %.3f, middle %.3f, last %.3f\n", start, half, middle, end);
    require(near(start, 0.0F), "Fade-in must start black.");
    require(near(half, 0.25F), "Fade-in is linear over its duration.");
    require(near(middle, 0.5F), "Between the fades the picture is untouched.");
    require(near(end, 1.0F), "Fade-out must end at its colour (white).");

    // After its duration a fade leaves the rest of a stack alone.
    ColorCorrection grade;
    grade.exposureStops = 0.7F;
    EffectStack graded;
    graded.append(grade.toInstance());
    graded.append(QStringLiteral("stylize.vignette"));
    EffectStack faded = graded;
    faded.append(EffectInstance{QStringLiteral("transition.fadeIn"), {2.0F, 0.0F, 0.0F, 0.0F}, true});
    const QImage plain = graded.chain({2, 3}).applyReference(grey);
    const QImage afterFade = faded.chain({2, 3}).applyReference(grey);
    std::printf("after fade: %.4f vs %.4f\n", pixel(afterFade, 8, 8)[0], pixel(plain, 8, 8)[0]);
    require(pixel(plain, 8, 8)[0] > 0.5F && near(pixel(afterFade, 8, 8)[0], pixel(plain, 8, 8)[0]),
            "A finished fade still changes the picture.");
}

void testReferenceKernels() {
    // Exposure, unclamped above 1.
    ColorCorrection grade;
    grade.exposureStops = 2.0F;
    EffectStack stack;
    stack.append(grade.toInstance());
    const QImage bright = stack.chain({}).applyReference(solid(0.5F, 0.25F, 0.1F));
    require(near(pixel(bright, 0, 0)[0], 2.0F) && near(pixel(bright, 0, 0)[1], 1.0F),
            "Exposure is wrong or clamped.");
    require(ColorCorrection::fromValues(grade.values()) == grade, "Grade values round trip.");
    require(ColorCorrection{}.isIdentity() && ColorCorrection{}.ops().isEmpty(),
            "The default grade must be identity.");

    // Blur keeps a flat field flat (clamp-to-edge) and spreads an edge.
    EffectStack blur;
    blur.append(QStringLiteral("blur.gaussian"));
    const QImage flat = blur.chain({}).applyReference(solid(0.3F, 0.3F, 0.3F));
    require(near(pixel(flat, 0, 0)[0], 0.3F, 1e-4F) && near(pixel(flat, 8, 8)[0], 0.3F, 1e-4F),
            "Blur changes a flat field.");
    QImage edge = solid(0.0F, 0.0F, 0.0F, 32, 4);
    for (int y = 0; y < 4; ++y) {
        auto* p = reinterpret_cast<float*>(edge.scanLine(y));
        for (int x = 16; x < 32; ++x) {
            p[x * 4] = 1.0F;
        }
    }
    const QImage soft = blur.chain({}).applyReference(edge);
    require(pixel(soft, 15, 2)[0] > 0.05F && pixel(soft, 16, 2)[0] < 0.95F, "Blur has no effect.");

    // Overlay at full opacity replaces the colour.
    EffectStack overlay;
    overlay.append(EffectInstance{QStringLiteral("overlay.color"), {0.0F, 1.0F, 0.0F, 1.0F, 0.0F}, true});
    const QImage green = overlay.chain({}).applyReference(solid(1.0F, 0.0F, 0.0F));
    require(near(pixel(green, 1, 1)[0], 0.0F) && near(pixel(green, 1, 1)[1], 1.0F),
            "Overlay (normal, opacity 1) did not replace the colour.");

    // Glow: below the threshold nothing changes; an HDR highlight spreads
    // light around itself without any clipping at 1.0.
    EffectStack glow;
    require(glow.append(QStringLiteral("stylize.glow")), "Glow is missing from the catalog.");
    const QImage dim = glow.chain({}).applyReference(solid(0.2F, 0.2F, 0.2F));
    require(near(pixel(dim, 5, 5)[0], 0.2F, 1e-5F), "Glow changes pixels below the threshold.");
    require(glow.chain({}).passes().front().kernel == EffectKernel::GlowExtract,
            "Glow must start by holding the original picture.");
    QImage hot = solid(0.0F, 0.0F, 0.0F, 64, 64);
    for (int y = 30; y < 34; ++y) {
        auto* p = reinterpret_cast<float*>(hot.scanLine(y));
        for (int x = 30; x < 34; ++x) {
            p[x * 4] = 50.0F; // a red HDR highlight
        }
    }
    const QImage glowing = glow.chain({}).applyReference(hot);
    require(pixel(glowing, 32, 32)[0] > 50.0F, "Glow must add light to the highlight, unclamped.");
    require(pixel(glowing, 32, 42)[0] > 0.01F && near(pixel(glowing, 32, 42)[1], 0.0F),
            "Glow must spread red light around the highlight.");
    // Twice the intensity, twice the added light (linear, no clamp).
    std::vector<float> values = glow.instances().front().values;
    values[3] = 2.0F;
    EffectStack doubled = glow;
    doubled.setValues(0, values);
    const QImage twice = doubled.chain({}).applyReference(hot);
    require(near(pixel(twice, 32, 42)[0], 2.0F * pixel(glowing, 32, 42)[0], 1e-4F),
            "Glow intensity must scale the light linearly.");
    // Inverted-alpha mask on an opaque picture: no glow at all.
    values[7] = 2.0F; // mask: inverted alpha
    values[8] = 1.0F; // full influence
    doubled.setValues(0, values);
    const QImage masked = doubled.chain({}).applyReference(hot);
    require(near(pixel(masked, 32, 42)[0], 0.0F) && near(pixel(masked, 32, 32)[0], 50.0F, 1e-3F),
            "A fully masked glow must leave the picture unchanged.");
    // Intensity 0: no passes at all.
    values[3] = 0.0F;
    doubled.setValues(0, values);
    require(doubled.chain({}).isEmpty(), "Glow with intensity 0 must cost nothing.");
    std::printf("reference kernels: ok\n");
}

void testAudioMix() {
    AudioMix mix;
    std::array<float, 2> gains = mix.trackGains(5);
    require(near(gains[0], 1.0F) && near(gains[1], 1.0F), "Default strips must be unity.");
    AudioTrackMix left;
    left.pan = -1.0F;
    mix.setTrack(5, left);
    gains = mix.trackGains(5);
    require(near(gains[0], std::sqrt(2.0F)) && near(gains[1], 0.0F), "Hard left pan is wrong.");
    AudioTrackMix quiet;
    quiet.gain.edit(0, -6.0F);
    quiet.solo = true;
    mix.setTrack(6, quiet);
    require(near(mix.trackGains(5)[0], 0.0F), "Solo must silence the other tracks.");
    require(near(mix.trackGains(6)[0], std::pow(10.0F, -6.0F / 20.0F)), "Fader gain is wrong.");
    mix.setMasterGainDb(AudioMix::MinimumGainDb);
    require(near(mix.trackGains(6)[0], 0.0F), "The master at -inf must be silent.");
    AudioTrackMix muted;
    muted.mute = true;
    muted.solo = true;
    mix.setTrack(7, muted);
    require(near(mix.trackGains(7)[1], 0.0F), "Mute wins over solo.");
    require(AudioMix::fromJson(mix.toJson()) == mix, "The audio mix did not survive JSON.");
    std::printf("audio mix: ok\n");
}

void testProcessing() {
    TimelineProcessing processing;
    require(processing.effects.isEmpty(), "Defaults add no effects.");
    ColorCorrection grade;
    grade.saturation = 0.5F;
    // The grade is an ordinary instance: here after the vignette.
    processing.effects.append(QStringLiteral("stylize.vignette"));
    processing.effects.append(grade.toInstance());
    processing.audioMix.setMasterGainDb(-3.0F);
    require(processing.effects.instances()[1].effectId == ColorCorrection::effectId(),
            "The grade must stay where it was placed.");
    const QByteArray json = QJsonDocument(processing.toJson()).toJson();
    const TimelineProcessing loaded =
        TimelineProcessing::fromJson(QJsonDocument::fromJson(json).object());
    require(loaded == processing, "The timeline processing did not survive JSON.");
    // New projects have a limiter; one saved without must sound as it did.
    TimelineProcessing old;
    old.audioMix.setLimiterCeiling(std::nullopt);
    require(TimelineProcessing::fromJson({}) == old,
            "Old projects must open with neutral processing.");
    // Projects of the previous version: separate grade -> first instance.
    QJsonArray oldGrade;
    for (const float value : grade.values()) {
        oldGrade.append(static_cast<double>(value));
    }
    const TimelineProcessing migrated = TimelineProcessing::fromJson(
        {{QStringLiteral("grade"), oldGrade}, {QStringLiteral("gradeEnabled"), false}});
    require(migrated.effects.size() == 1 && !migrated.effects.instances()[0].enabled &&
                ColorCorrection::fromValues(migrated.effects.instances()[0].values) == grade,
            "The old grade must become the first stack instance.");
    std::printf("processing: ok\n");
}

// The Color page grade: its own stage per clip, on top of the effects and
// below the fades; neutral or off = no pass at all.
void testClipGrade() {
    require(ColorGrade{}.chain().isEmpty(), "A neutral grade must add no pass.");
    ColorGrade grade;
    grade.stages.front().correction.offset = {0.1F, 0.1F, 0.1F};
    grade.stages.front().correction.saturation = 0.5F;
    require(grade.isActive() && grade.chain().size() == 1, "An active grade is one pass.");
    ColorGrade off = grade;
    off.enabled = false;
    require(off.chain().isEmpty(), "A disabled grade must add no pass.");
    // Same math as the Effects page node.
    EffectStack node;
    node.append(grade.stages.front().correction.toInstance());
    require(grade.chain() == node.chain({}), "The grade must use the color.correction kernel.");
    require(ColorGrade::fromJson(grade.toJson()) == grade &&
                ColorGrade::fromJson(off.toJson()) == off,
            "The grade did not survive JSON.");
    // Lift: rgb * (1 - lift) + lift, separate from the CDL offset.
    ColorGrade lifted;
    lifted.stages.front().correction.lift = {0.2F, 0.0F, 0.0F};
    const QImage liftedImage = lifted.chain().applyReference(solid(0.0F, 0.5F, 1.0F));
    require(near(pixel(liftedImage, 0, 0)[0], 0.2F) && near(pixel(liftedImage, 0, 0)[1], 0.5F),
            "Lift must raise black and keep the other channels.");
    require(near(pixel(lifted.chain().applyReference(solid(1.0F, 1.0F, 1.0F)), 0, 0)[0], 1.0F),
            "Lift must keep white.");
    // Projects before the lift stored 13 values: the lift is neutral.
    std::vector<float> oldValues = grade.stages.front().correction.values();
    oldValues.resize(13);
    require(ColorCorrection::fromValues(oldValues) == grade.stages.front().correction,
            "13 stored values must read with a neutral lift.");
    // Wheel and master edit the same three values without drift.
    const std::array<float, 3> balanced{1.2F, 0.9F, 1.05F};
    const std::array<float, 3> back =
        ToneBalance::join(ToneBalance::split(balanced, 0.5F), 0.5F);
    require(near(back[0], balanced[0]) && near(back[1], balanced[1]) && near(back[2], balanced[2]),
            "Wheel and master must round-trip the channel values.");
    const ToneBalance::Split red = ToneBalance::split({1.5F, 1.0F, 1.0F}, 0.5F);
    require(red.y > 0.0F && near(red.x, 0.0F) && near(red.master, 3.5F / 3.0F),
            "Red must lie at the top of the wheel, the master is the mean.");

    TimelineModel model;
    const int clip = model.addClip("a.mov", 1, 0, 20);
    TimelineFrameLayers layers = model.layersAt(10);
    require(TimelineComposer::compose(layers, 10, 20, {}, QSize(16, 16)).isEmpty(),
            "A clip without effects and grade needs no pass.");
    auto effects = std::make_shared<EffectStack>();
    ColorCorrection brighter;
    brighter.exposureStops = 1.0F;
    effects->append(brighter.toInstance());
    model.setClipEffects(clip, effects);
    model.setClipGrade(clip, std::make_shared<const ColorGrade>(grade));
    model.setClipFades(clip, 4, 0);
    const FrameComposition start =
        TimelineComposer::compose(model.layersAt(0), 0, 20, {}, QSize(16, 16));
    require(start.primary.effects.size() == 1 && start.primary.grade == grade.chain() &&
                !start.primary.fades.isEmpty(),
            "The clip stages must stay apart.");
    // Effects -> grade -> fade: the fade's black is not lifted by the grade.
    const QImage grey = solid(0.25F, 0.25F, 0.25F);
    require(near(pixel(start.composeReference(grey), 3, 3)[0], 0.0F),
            "The grade must run before the fades.");
    const FrameComposition middle =
        TimelineComposer::compose(model.layersAt(10), 10, 20, {}, QSize(16, 16));
    // 0.25 * 2 (exposure) + 0.1 (offset); grey stays grey under saturation.
    require(near(pixel(middle.composeReference(grey), 3, 3)[0], 0.6F),
            "The grade must run on top of the effects.");
    model.selectClip(clip);
    const int right = model.splitSelectedAt(12);
    require(model.clipById(right)->grade == model.clipById(clip)->grade,
            "A split keeps the grade on both halves.");
    std::printf("clip grade: ok\n");
}

// Soft clip, the viewer's before/after, saved looks and the scope data.
void testGradeTools() {
    // Soft clip 0.5 at level 1: the knee is 0.5; below it nothing changes,
    // above it the values bend towards 1 and never reach it.
    ColorGrade rolled;
    rolled.stages.front().correction.softClip = 0.5F;
    const auto through = [&](float value) {
        return pixel(rolled.chain().applyReference(solid(value, value, value)), 0, 0)[0];
    };
    require(near(through(0.3F), 0.3F) && near(through(-0.2F), -0.2F),
            "Values below the knee must stay.");
    require(through(0.8F) < 0.8F && through(0.8F) > 0.7F, "Values above the knee must bend.");
    require(through(2.0F) < 1.0F && through(50.0F) <= 1.0F && through(50.0F) > 0.999F,
            "Highlights must approach the clip level, never pass it.");
    require(near(through(0.5001F) - through(0.5F), 0.0001F, 1e-5F),
            "The roll-off must start with slope 1 (no kink at the knee).");
    std::vector<float> sixteen = rolled.stages.front().correction.values();
    sixteen.resize(16);
    require(ColorCorrection::fromValues(sixteen).softClip == 0.0F &&
                ColorCorrection::fromValues(sixteen).clipLevel == 1.0F,
            "16 stored values (before the soft clip) must read without roll-off.");

    // Before / after: only the viewer's stage changes.
    ColorGrade brighter;
    brighter.stages.front().correction.exposureStops = 1.0F;
    GradeCompare compare;
    require(compare.stage(brighter.chain()) == brighter.chain(), "Graded keeps the stage.");
    compare.mode = GradeCompare::Mode::Original;
    require(compare.stage(brighter.chain()).isEmpty(), "Original skips the grade.");
    compare.mode = GradeCompare::Mode::Split;
    require(compare.stage(EffectChain()).isEmpty(), "No grade, no split passes.");
    compare.split = 0.25F;
    const QImage split = compare.stage(brighter.chain()).applyReference(solid(0.25F, 0.25F, 0.25F, 100, 4));
    require(near(pixel(split, 10, 1)[0], 0.5F) && near(pixel(split, 80, 1)[0], 0.25F),
            "Split: graded left of the border, original right of it.");
    require(pixel(split, 24, 1)[0] > 0.55F && pixel(split, 25, 1)[0] > 0.3F,
            "The border must be marked on both sides.");

    // Looks: one file, sorted names, replace by name, remove.
    const QString path = QDir::tempPath() + QStringLiteral("/yosu-looks-test.json");
    QFile::remove(path);
    GradeLooks looks;
    looks.insert(QStringLiteral("warm"), brighter);
    looks.insert(QStringLiteral("Bleach"), rolled);
    looks.insert(QStringLiteral("warm"), rolled);
    require(looks.save(path), "Looks could not be saved.");
    const GradeLooks loaded = GradeLooks::load(path);
    require(loaded.names() == QStringList({QStringLiteral("Bleach"), QStringLiteral("warm")}),
            "Looks must be sorted and unique by name.");
    require(loaded.find(QStringLiteral("warm")) &&
                *loaded.find(QStringLiteral("warm")) == rolled,
            "A look with the same name must be replaced.");
    GradeLooks fewer = loaded;
    fewer.remove(QStringLiteral("Bleach"));
    require(fewer.names() == QStringList({QStringLiteral("warm")}), "A look was not removed.");
    require(GradeLooks::load(path + QStringLiteral(".missing")).isEmpty(),
            "A missing file means no looks.");
    QFile::remove(path);

    std::printf("grade tools: ok\n");
}

void testDissolveAndClipEffects() {
    TimelineModel model;
    const int a = model.addClip("a.mov", 1, 0, 10);
    const int b = model.addClip("b.mov", 1, 10, 6);
    require(model.maximumTransition(a) == 0, "No dissolve without an outgoing neighbour.");
    require(model.maximumTransition(b) == 12, "Longest dissolve: both sides covered.");
    require(model.setClipTransition(b, TransitionKind::CrossDissolve, 4), "Dissolve rejected.");
    const TransitionWindow window = model.transitionWindow(*model.clipById(b));
    require(window.start == 8 && window.frames == 4, "The dissolve must be centred on the cut.");
    // Frames 8..11: B share 1/5 .. 4/5; outside the window a hard picture.
    const float expected[] = {0.2F, 0.4F, 0.6F, 0.8F};
    for (int frame = 8; frame < 12; ++frame) {
        const TimelineFrameLayers layers = model.layersAt(frame);
        require(layers.primary && layers.secondary, "A dissolve frame needs two layers.");
        const float incoming =
            layers.primary->id == b ? 1.0F - layers.secondaryWeight : layers.secondaryWeight;
        require(near(incoming, expected[frame - 8]), "Wrong dissolve share.");
        require((frame < 10) == (layers.primary->id == a), "The primary is the clip at the frame.");
    }
    require(!model.layersAt(7).secondary && !model.layersAt(12).secondary,
            "Frames outside the window have one layer.");
    // Clamped to the clips: 100 frames still fit only 12.
    model.setClipTransition(b, TransitionKind::CrossDissolve, 100);
    require(model.transitionWindow(*model.clipById(b)).frames == 12,
            "The window must be clamped to both clips.");

    // Clip effects: clip-relative time (a fade-in starts at the clip start),
    // shared by both halves of a split.
    auto stack = std::make_shared<EffectStack>();
    stack->append(EffectInstance{QStringLiteral("transition.fadeIn"), {4.0F, 0.0F, 0.0F, 0.0F}});
    model.setClipEffects(b, stack);
    model.setClipTransition(b, TransitionKind::CrossDissolve, 0);
    const FrameComposition first =
        TimelineComposer::compose(model.layersAt(10), 10, 16, {}, QSize(16, 9));
    const FrameComposition later =
        TimelineComposer::compose(model.layersAt(14), 14, 16, {}, QSize(16, 9));
    require(!first.primary.isEmpty() && later.primary.isEmpty() && !first.usesCanvas(),
            "Clip effects must use the clip's own time.");
    require(TimelineComposer::clipContext(*model.clipById(b), 3).frame == 0,
            "Frames before the clip hold its first effect state.");
    model.selectClip(b);
    const int right = model.splitSelectedAt(13);
    require(model.clipById(right)->effects == model.clipById(b)->effects &&
                model.clipById(right)->transitionFrames == 0,
            "A split keeps the effects and makes a hard cut.");

    // Reference composition: two flat layers 25 % / 75 %.
    QImage red(4, 4, QImage::Format_RGBA32FPx4);
    red.fill(QColor::fromRgbF(1, 0, 0, 1));
    QImage blue(2, 4, QImage::Format_RGBA32FPx4);
    blue.fill(QColor::fromRgbF(0, 0, 1, 1));
    FrameComposition composition;
    composition.canvas = QSize(4, 4);
    composition.hasSecondary = true;
    composition.secondaryWeight = 0.75F;
    const QImage mixed = composition.composeReference(red, blue);
    const QColor centre = mixed.pixelColor(1, 1);
    const QColor side = mixed.pixelColor(0, 1); // blue is letterboxed: transparent here
    require(near(static_cast<float>(centre.redF()), 0.25F) &&
                near(static_cast<float>(centre.blueF()), 0.75F),
            "The dissolve mix is wrong.");
    require(near(static_cast<float>(side.alphaF()), 0.25F) && near(static_cast<float>(side.redF()), 1.0F),
            "Outside a fitted layer the mix must see transparency.");
    std::printf("dissolve, clip effects, composition reference: ok\n");
}

// Fades and transitions from the Effects library: conflict, handle and
// length rules (TimelineEffectRules) and the transition kinds of the mix.
void testTransitionRules() {
    using Verdict = TimelineEffectDrop::Verdict;
    const TimelineEffect fadeIn{TimelineEffect::Kind::FadeIn};
    const TimelineEffect fadeOut{TimelineEffect::Kind::FadeOut};
    const TimelineEffect push{TimelineEffect::Kind::Transition, TransitionKind::Push};
    for (const TransitionKind kind : transitionKinds) {
        const TimelineEffect effect{TimelineEffect::Kind::Transition, kind};
        require(TimelineEffect::fromId(effect.id()) && TimelineEffect::fromId(effect.id())->transition == kind,
                "A transition id must round-trip.");
    }
    require(TimelineEffect::fromId(QStringLiteral("fadeOut"))->kind == TimelineEffect::Kind::FadeOut &&
                !TimelineEffect::fromId(QStringLiteral("nope")),
            "Fade ids must round-trip, unknown ids are rejected.");

    TimelineModel model;
    const int a = model.addClip("a.png", 1, 0, 30);
    const int b = model.addClip("b.png", 1, 30, 30);
    const int lone = model.addClip("c.png", 1, 100, 10);
    const int sound = model.addClip("s.wav", fxtest::FirstAudioTrack, 0, 30);

    // A transition needs a neighbour; a sound fades but takes no transition.
    require(TimelineEffectRules::evaluate(model, push, lone, ClipEdge::Start, 24).verdict ==
                Verdict::Blocked,
            "A transition at an edge without a neighbour must be blocked.");
    require(TimelineEffectRules::evaluate(model, fadeIn, sound, ClipEdge::Start, 24).allowed() &&
                !TimelineEffectRules::evaluate(model, push, sound, ClipEdge::End, 24).allowed(),
            "A sound fades, transitions apply to video clips only.");

    // Dropped at the end of A or the start of B: the same cut, stored on B.
    TimelineEffectDrop drop = TimelineEffectRules::evaluate(model, push, a, ClipEdge::End, 24);
    require(drop.verdict == Verdict::Allowed && drop.clipId == b && drop.outgoingClipId == a &&
                drop.edgeFrame == 30 && drop.frames == 24,
            "A transition at the cut A|B must be allowed and stored on B.");
    model.setClipTransition(b, TransitionKind::Push, drop.frames);
    const TimelineFrameLayers before = model.layersAt(25);
    const TimelineFrameLayers after = model.layersAt(33);
    require(before.transition == TransitionKind::Push && before.secondaryIncoming &&
                before.primary->id == a && after.primary->id == b && !after.secondaryIncoming,
            "The layers must carry the kind and which side is incoming.");

    // Conflicts at the same edge, both ways round.
    drop = TimelineEffectRules::evaluate(model, fadeOut, a, ClipEdge::End, 24);
    require(drop.verdict == Verdict::Blocked &&
                drop.message.contains(QStringLiteral("Fade Out can't be combined")),
            "Fade Out at an edge with a transition must be blocked with a clear message.");
    require(!TimelineEffectRules::evaluate(model, fadeIn, b, ClipEdge::Start, 24).allowed(),
            "Fade In at an edge with a transition must be blocked.");
    require(TimelineEffectRules::fadeRoom(model, *model.clipById(a), ClipEdge::End) == 0,
            "No fade room at an edge with a transition.");
    model.setClipTransition(b, TransitionKind::Push, 0);
    model.setClipFades(a, 0, 10);
    require(TimelineEffectRules::evaluate(model, push, b, ClipEdge::Start, 24).verdict ==
                Verdict::Blocked,
            "A transition onto a fade out must be blocked.");

    // Minimum length: fades and transition parts never exceed the clip.
    model.setClipFades(a, 25, 0);
    drop = TimelineEffectRules::evaluate(model, fadeOut, a, ClipEdge::End, 24);
    require(drop.verdict == Verdict::Warning && drop.frames == 5,
            "A fade must be shortened to the room left by the other fade.");
    model.setClipFades(a, 30, 0);
    require(!TimelineEffectRules::evaluate(model, fadeOut, a, ClipEdge::End, 24).allowed(),
            "A clip without room left must block another fade.");
    model.setClipFades(a, 26, 0);
    drop = TimelineEffectRules::evaluate(model, push, b, ClipEdge::Start, 24);
    require(drop.verdict == Verdict::Warning && drop.frames == 9,
            "A transition must be shortened to the clips' room (4 frames left in A).");
    model.setClipFades(a, 0, 0);

    // Handles: video with no media before the in-point warns (held frames).
    TimelineModel video;
    video.setFrameRate(FrameRate(24, 1));
    const int first = video.addClip("a.mov", 1, 0, 48);
    const int second = video.addClip("b.mov", 1, 48, 48);
    video.setClipSource(first, FrameRate(24, 1), 48);  // no media after the out-point
    video.setClipSource(second, FrameRate(24, 1), 96);
    drop = TimelineEffectRules::evaluate(video, push, second, ClipEdge::Start, 24);
    require(drop.verdict == Verdict::Warning && drop.message.contains(QStringLiteral("held")),
            "Too little media beyond the cut must warn.");
    require(TimelineEffectRules::handleFrames(video, *video.clipById(first), ClipEdge::End) == 0 &&
                TimelineEffectRules::handleFrames(model, *model.clipById(a), ClipEdge::End) < 0,
            "Handles: none after a full clip, unbounded for stills.");

    // Transition kinds of the mix (CPU reference = GPU math): red outgoing,
    // blue incoming, 8 px wide, half way.
    QImage red(8, 2, QImage::Format_RGBA32FPx4);
    red.fill(QColor::fromRgbF(1, 0, 0, 1));
    QImage blue(8, 2, QImage::Format_RGBA32FPx4);
    blue.fill(QColor::fromRgbF(0, 0, 1, 1));
    const auto mixed = [&](TransitionKind kind, float progress) {
        FrameComposition composition;
        composition.transition = kind;
        composition.secondaryIncoming = true;
        composition.secondaryWeight = progress;
        return FrameComposition::mixReference(red, blue, composition.mixParameters());
    };
    const auto isColour = [](const QImage& image, int x, float r, float g, float b) {
        const QColor colour = image.pixelColor(x, 0);
        return near(static_cast<float>(colour.redF()), r) &&
               near(static_cast<float>(colour.greenF()), g) &&
               near(static_cast<float>(colour.blueF()), b);
    };
    require(isColour(mixed(TransitionKind::DipToBlack, 0.5F), 3, 0, 0, 0) &&
                isColour(mixed(TransitionKind::DipToWhite, 0.5F), 3, 1, 1, 1) &&
                isColour(mixed(TransitionKind::DipToBlack, 0.25F), 3, 0.5F, 0, 0),
            "Dips must pass through black / white.");
    const QImage wipe = mixed(TransitionKind::Wipe, 0.5F);
    require(isColour(wipe, 3, 0, 0, 1) && isColour(wipe, 4, 1, 0, 0),
            "A wipe shows the incoming clip left of the edge.");
    const QImage slide = mixed(TransitionKind::Slide, 0.25F);
    require(isColour(slide, 5, 1, 0, 0) && isColour(slide, 6, 0, 0, 1),
            "A slide brings the incoming clip in from the right.");
    // Push: a two-colour outgoing picture shows it moving out to the left.
    QImage halves = red.copy();
    for (int x = 4; x < 8; ++x) {
        halves.setPixelColor(x, 0, QColor::fromRgbF(0, 1, 0, 1));
        halves.setPixelColor(x, 1, QColor::fromRgbF(0, 1, 0, 1));
    }
    FrameComposition pushing;
    pushing.transition = TransitionKind::Push;
    pushing.secondaryIncoming = true;
    pushing.secondaryWeight = 0.5F;
    const QImage pushed = FrameComposition::mixReference(halves, blue, pushing.mixParameters());
    require(isColour(pushed, 0, 0, 1, 0) && isColour(pushed, 3, 0, 1, 0) &&
                isColour(pushed, 4, 0, 0, 1),
            "A push moves the outgoing clip out and the incoming clip in.");
    // Which layer is incoming matters for the directional kinds.
    pushing.secondaryIncoming = false; // primary (halves) incoming, progress 1 - 0.5
    pushing.transition = TransitionKind::Wipe;
    pushing.secondaryWeight = 0.75F;   // incoming share 0.25: 2 px of the primary
    const QImage reversed = FrameComposition::mixReference(halves, blue, pushing.mixParameters());
    require(isColour(reversed, 1, 1, 0, 0) && isColour(reversed, 2, 0, 0, 1),
            "The incoming side must follow secondaryIncoming.");
    std::printf("transition rules and kinds: ok\n");
}

// The viewer keeps a picture's own format with effects and transitions:
// a portrait still stays portrait, the partner is fitted into it.
void testViewerKeepsAspect() {
    TimelineModel model;
    const int portrait = model.addClip("portrait.png", 1, 0, 24);
    const int wide = model.addClip("wide.png", 1, 24, 24);
    model.setClipTransition(wide, TransitionKind::CrossDissolve, 12);
    auto stack = std::make_shared<EffectStack>();
    stack->append(QStringLiteral("stylize.vignette"));
    model.setClipEffects(portrait, stack);
    QImage tall(30, 60, QImage::Format_RGBA32FPx4);
    tall.fill(QColor::fromRgbF(1, 0, 0, 1));
    QImage landscape(64, 36, QImage::Format_RGBA32FPx4);
    landscape.fill(QColor::fromRgbF(0, 0, 1, 1));

    // Clip effect only: the picture keeps its size.
    const FrameComposition effectOnly =
        TimelineComposer::composeForViewer(model.layersAt(5), 5, 48, {}, tall.size());
    require(effectOnly.composeReference(tall).size() == tall.size(),
            "A clip effect must not change the picture's format.");
    // In the transition (frame 20: the portrait is the primary): its format
    // stays, the wide partner is fitted (letterboxed) into it.
    const TimelineFrameLayers layers = model.layersAt(20);
    require(layers.primary && layers.primary->id == portrait && layers.secondary,
            "Frame 20 must be inside the transition.");
    FrameComposition composition =
        TimelineComposer::composeForViewer(layers, 20, 48, {}, tall.size());
    const QImage mixed = composition.composeReference(tall, landscape);
    require(mixed.size() == tall.size(), "A transition must keep the picture's format in the viewer.");
    const QRect partner = PictureWindow::onCanvas({landscape.size()}, tall.size(), MediaFit::Fit);
    const QColor top = mixed.pixelColor(15, 2);
    const QColor middle = mixed.pixelColor(15, 30);
    require(partner.height() < tall.height() && top.blueF() < 0.01 && middle.blueF() > 0.1,
            "The partner must be fitted into the picture with its own aspect ratio.");
    // Without the partner frame (not decoded yet) the format is the same.
    composition.hasSecondary = false;
    require(composition.composeReference(tall).size() == tall.size(),
            "The format must not jump while the partner frame is missing.");
    std::printf("viewer keeps the picture's format: ok\n");
}

// A node added off the path, with its id.
int addNode(EffectStack& stack, const QString& id, std::vector<float> values = {}) {
    const EffectDefinition* definition = EffectCatalog::instance().find(id);
    require(definition, "Unknown effect in a test.");
    EffectInstance instance;
    instance.effectId = id;
    instance.values = definition->normalizedValues(values);
    const int index = stack.addUnconnected(std::move(instance));
    return stack.instances()[static_cast<std::size_t>(index)].nodeId;
}

void testMergeAndMasks() {
    // Merge: Media In (red) as background, a green overlay of it as
    // foreground, limited by a rectangle mask in the middle.
    EffectStack stack;
    const int green = addNode(stack, QStringLiteral("overlay.color"), {0.0F, 1.0F, 0.0F, 1.0F, 0.0F});
    const int merge = addNode(stack, QStringLiteral("composite.merge"));
    const int rect = addNode(stack, QStringLiteral("mask.rectangle"),
                             {0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 0.0F, 0.0F, 1.0F});
    require(stack.connect(EffectStack::MediaIn, green) &&
                stack.connect(EffectStack::MediaIn, merge, EffectPorts::Main) &&
                stack.connect(merge, EffectStack::MediaOut),
            "Merge wiring failed.");
    int openNode = -1;
    require(!stack.isConnected() && stack.chain({}).isBlank() &&
                stack.outputState(&openNode) == EffectStack::OutputState::InputOpen && openNode == merge,
            "A merge without foreground: unconnected, transparent, the merge is named.");
    require(stack.connect(green, merge, EffectPorts::Second) && stack.isConnected(),
            "A merge with both layers must render.");
    const QImage red = solid(1.0F, 0.0F, 0.0F, 32, 32);
    const QImage full = stack.chain({}).applyReference(red);
    require(near(pixel(full, 3, 3)[1], 1.0F) && near(pixel(full, 3, 3)[0], 0.0F),
            "Merge Over must put the opaque foreground on top.");
    require(stack.connect(rect, merge, EffectPorts::Mask), "Mask wiring failed.");
    require(stack.isRendered(stack.indexOfNode(rect)), "The mask node must be rendered.");
    const QImage masked = stack.chain({}).applyReference(red);
    require(near(pixel(masked, 16, 16)[1], 1.0F) && near(pixel(masked, 2, 2)[0], 1.0F) &&
                near(pixel(masked, 2, 2)[1], 0.0F),
            "A masked merge must keep the background outside the mask.");
    require(!stack.connect(merge, green, EffectPorts::Main), "A loop through a merge must be refused.");

    // Blend modes, unclamped: B = 0.5, A = 2.0 (exposure +2 stops).
    EffectStack modes;
    ColorCorrection brighter;
    brighter.exposureStops = 2.0F;
    EffectInstance grade = brighter.toInstance();
    const int bright = modes.instances()[static_cast<std::size_t>(modes.addUnconnected(grade))].nodeId;
    const int blend = addNode(modes, QStringLiteral("composite.merge"));
    modes.connect(EffectStack::MediaIn, bright);
    modes.connect(EffectStack::MediaIn, blend, EffectPorts::Main);
    modes.connect(bright, blend, EffectPorts::Second);
    modes.connect(blend, EffectStack::MediaOut);
    const QImage half = solid(0.5F, 0.5F, 0.5F);
    const auto modeResult = [&](MergeMode mode) {
        modes.setValues(modes.indexOfNode(blend), {static_cast<float>(mode), 1.0F});
        return pixel(modes.chain({}).applyReference(half), 4, 4)[0];
    };
    require(near(modeResult(MergeMode::Add), 2.5F), "Add must not clip.");
    require(near(modeResult(MergeMode::Multiply), 1.0F), "Multiply is wrong.");
    require(near(modeResult(MergeMode::Screen), 1.5F), "Screen is wrong.");
    require(near(modeResult(MergeMode::Subtract), -1.5F), "Subtract (B - A) must stay negative.");
    require(near(modeResult(MergeMode::Difference), 1.5F), "Difference is wrong.");
    require(near(modeResult(MergeMode::Darken), 0.5F) && near(modeResult(MergeMode::Lighten), 2.0F),
            "Darken / Lighten are wrong.");
    require(near(modeResult(MergeMode::Under), 0.5F), "Under must keep the opaque background.");
    modes.setValues(modes.indexOfNode(blend), {static_cast<float>(MergeMode::Add), 0.25F});
    require(near(pixel(modes.chain({}).applyReference(half), 4, 4)[0], 1.0F),
            "Merge mix must blend towards the background.");

    // A mask on an ordinary effect: black & white only inside an ellipse;
    // the mask input can also be inverted by an Invert Mask node.
    EffectStack local;
    local.append(QStringLiteral("color.blackWhite"));
    const int mono = local.instances().front().nodeId;
    const int ellipse = addNode(local, QStringLiteral("mask.ellipse"),
                                {0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 2.0F, 0.0F, 1.0F});
    require(local.bestPort(ellipse, mono) == EffectPorts::Mask,
            "A mask stream must snap into the mask port.");
    require(local.connect(ellipse, mono, EffectPorts::Mask), "Effect mask wiring failed.");
    const QImage colour = solid(1.0F, 0.0F, 0.0F, 32, 32);
    const QImage inside = local.chain({}).applyReference(colour);
    require(!near(pixel(inside, 16, 16)[1], 0.0F) && near(pixel(inside, 1, 1)[0], 1.0F) &&
                near(pixel(inside, 1, 1)[1], 0.0F),
            "A masked effect must only act inside the mask.");
    const int invert = addNode(local, QStringLiteral("mask.invert"));
    require(local.connect(ellipse, invert) && local.connect(invert, mono, EffectPorts::Mask),
            "Invert Mask wiring failed.");
    const QImage outside = local.chain({}).applyReference(colour);
    require(near(pixel(outside, 16, 16)[0], 1.0F) && near(pixel(outside, 16, 16)[1], 0.0F) &&
                !near(pixel(outside, 1, 1)[1], 0.0F),
            "An inverted mask must swap inside and outside.");
    require(local.connect(ellipse, mono, EffectPorts::Mask) &&
                local.setEnabled(local.indexOfNode(ellipse), false),
            "Rewiring the ellipse failed.");
    const QImage unmasked = local.chain({}).applyReference(colour);
    require(near(pixel(unmasked, 1, 1)[1], pixel(unmasked, 16, 16)[1]) &&
                !near(pixel(unmasked, 1, 1)[1], 0.0F),
            "A bypassed mask generator must leave the effect unmasked.");

    // Spline mask: inside the default ring 1, far outside 0, feathered edge.
    EffectStack spline;
    spline.append(QStringLiteral("mask.spline"));
    const QImage ring = spline.chain({}).applyReference(solid(0.0F, 0.0F, 0.0F, 64, 64));
    require(near(pixel(ring, 32, 32)[3], 1.0F) && near(pixel(ring, 1, 1)[3], 0.0F),
            "The spline mask must cover its inside only.");
    std::vector<float> hard = spline.instances().front().values;
    hard[1] = 0.0F; // no feather
    const auto partial = [&](float antialias) {
        hard[hard.size() - 2] = antialias; // before the offset
        spline.setValues(0, hard);
        const QImage edge = spline.chain({}).applyReference(solid(0.0F, 0.0F, 0.0F, 64, 64));
        int count = 0;
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const float m = pixel(edge, x, y)[3];
                count += near(m, 0.0F) || near(m, 1.0F) ? 0 : 1;
            }
        }
        return count;
    };
    require(partial(0.0F) == 0, "Without feather and antialiasing the spline edge must be hard.");
    require(partial(1.0F) > 40, "Antialiasing (the default) softens the edge over one pixel.");

    // Auto-connection picks the port by stream and free slot.
    EffectStack ports;
    const int a = addNode(ports, QStringLiteral("blur.gaussian"));
    const int b = addNode(ports, QStringLiteral("composite.merge"));
    const int m = addNode(ports, QStringLiteral("mask.rectangle"));
    require(ports.bestPort(a, b) == EffectPorts::Main, "An image goes into the free main port.");
    ports.connect(a, b, EffectPorts::Main);
    require(ports.bestPort(EffectStack::MediaIn, b) == EffectPorts::Second,
            "A second image goes into the foreground.");
    ports.connect(EffectStack::MediaIn, b, EffectPorts::Second);
    require(ports.bestPort(m, b) == EffectPorts::Mask, "A mask goes into the mask port.");
    require(ports.bestPort(b, a) < 0 && ports.bestPort(m, m) < 0,
            "Auto-connection must refuse loops and self links.");
    require(ports.bestPort(EffectStack::MediaIn, m) < 0, "A generator has no inputs.");

    // Project round trip keeps every port.
    ports.connect(m, b, EffectPorts::Mask);
    const EffectStack loaded = EffectStack::fromJson(ports.toJson());
    require(loaded == ports && loaded.sourceOf(b, EffectPorts::Mask) == m &&
                loaded.sourceOf(b, EffectPorts::Second) == EffectStack::MediaIn,
            "Merge and mask wires must survive the project file.");
    std::printf("merge, masks, auto-connection: ok\n");
}

} // namespace

// Node graph: Media In -> nodes -> Media Out, free wiring, only the path
// into Media Out renders, unconnected modules cost nothing.
void testGraph() {
    EffectStack stack;
    require(stack.isConnected() && stack.chain({}).size() == 0,
            "An empty graph passes Media In straight to Media Out.");
    stack.append(QStringLiteral("color.blackWhite"));
    const int mono = stack.instances()[0].nodeId;
    require(mono > 0 && stack.sourceOf(EffectStack::MediaOut) == mono &&
                stack.sourceOf(mono) == EffectStack::MediaIn,
            "append() must wire the node between Media In and Media Out.");

    // A dropped module is not connected and does not render.
    EffectInstance blurNode{QStringLiteral("blur.gaussian"),
                            EffectCatalog::instance().find(QStringLiteral("blur.gaussian"))
                                ->defaultValues(),
                            true};
    const int blurIndex = stack.addUnconnected(blurNode);
    const int blur = stack.instances()[static_cast<std::size_t>(blurIndex)].nodeId;
    require(!stack.isRendered(blurIndex) && stack.chain({}).size() == 1,
            "An unconnected module must not render.");

    // Wire it in: Media In -> mono -> blur -> Media Out.
    require(stack.connect(mono, blur) && stack.connect(blur, EffectStack::MediaOut),
            "Connecting ports failed.");
    require(stack.isRendered(blurIndex) && stack.chain({}).size() == 3 &&
                stack.chain({}).passes()[0].kernel == EffectKernel::Monochrome,
            "The wired path must render in wire order.");
    // Cycles and bad endpoints are refused.
    require(!stack.connect(blur, mono), "A loop must be refused.");
    require(!stack.connect(blur, blur), "A node must not feed itself.");
    require(!stack.connect(99, blur) && !stack.connect(EffectStack::MediaIn, 99),
            "Unknown endpoints must be refused.");
    // An output may feed several inputs; an input takes one wire.
    EffectStack branch = stack;
    const int extra = branch.instances()[static_cast<std::size_t>(
        branch.addUnconnected(blurNode))].nodeId;
    require(branch.connect(mono, extra) && branch.sourceOf(blur) == mono &&
                branch.sourceOf(extra) == mono && branch.chain({}).size() == 3,
            "Fan-out must keep the rendered path and leave the branch unrendered.");
    require(branch.connect(EffectStack::MediaIn, blur) && branch.sourceOf(blur) == EffectStack::MediaIn &&
                branch.chain({}).size() == 2,
            "Reconnecting an input must replace its wire.");

    // Deleting the wire into Media Out: a transparent picture, never the
    // unprocessed clip.
    EffectStack open = stack;
    require(open.disconnect(EffectStack::MediaOut) && !open.isConnected() &&
                open.chain({}).isBlank() && !open.chain({}).usesSource() && !open.isTimeDependent() &&
                open.outputState() == EffectStack::OutputState::MediaOutOpen,
            "Without a path into Media Out the clip must show nothing (transparent).");
    {
        // The CPU reference of the open graph: every pixel transparent, the
        // red clip does not slip through.
        QImage red(4, 3, QImage::Format_RGBA32FPx4);
        red.fill(QColor(255, 0, 0));
        const QImage shown = open.chain({}).applyReference(red);
        bool transparent = shown.size() == red.size();
        for (int y = 0; y < shown.height() && transparent; ++y) {
            const auto* row = reinterpret_cast<const float*>(shown.constScanLine(y));
            for (int x = 0; x < shown.width() * 4; ++x) {
                transparent = transparent && row[x] == 0.0F;
            }
        }
        require(transparent, "An open graph renders transparent on the CPU as well.");
    }
    require(!open.disconnect(EffectStack::MediaOut), "Disconnecting twice must fail.");
    // Deleting a wire in the middle breaks the path as well.
    EffectStack cut = stack;
    require(cut.disconnect(blur) && !cut.isConnected(), "A cut wire must break the path.");

    // Removing a node bridges: what it fed is fed by its input.
    EffectStack bridged = stack;
    require(bridged.remove(bridged.indexOfNode(mono)) && bridged.isConnected() &&
                bridged.sourceOf(blur) == EffectStack::MediaIn && bridged.chain({}).size() == 2,
            "Removing a node must bridge its wires.");

    // Moving along the path swaps two nodes (and their places).
    EffectStack swapped = stack;
    swapped.setPosition(0, 10, 20);
    swapped.setPosition(1, 200, 20);
    const int moved = swapped.moveAlongPath(swapped.indexOfNode(blur), -1);
    require(moved >= 0 && swapped.chain({}).passes()[2].kernel == EffectKernel::Monochrome &&
                swapped.instances()[static_cast<std::size_t>(moved)].x == 10.0F,
            "moveAlongPath must reorder the path.");

    // insert() keeps its serial meaning on a chain.
    EffectStack chain;
    chain.append(QStringLiteral("blur.gaussian"));
    chain.append(QStringLiteral("color.blackWhite"));
    chain.insert(0, ColorCorrection().toInstance());
    require(chain.renderPath() == std::vector<int>({0, 1, 2}) && chain.isConnected(),
            "insert(0) must put the node first on the path.");

    // JSON keeps wires, positions and pools; old arrays load as a chain.
    stack.setPosition(0, 12.5F, -4.0F);
    stack.setMediaInPosition(-200, 0);
    stack.setMediaOutPosition(600, 30);
    EffectStack withModule = stack;
    withModule.addUnconnected(blurNode);
    const EffectStack loaded = EffectStack::fromJson(withModule.toJson());
    require(loaded == withModule && loaded.chain({}).size() == 3,
            "The graph did not survive JSON.");
    QJsonArray legacy;
    legacy.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("blur.gaussian")},
                              {QStringLiteral("enabled"), true},
                              {QStringLiteral("values"), QJsonArray{}}});
    legacy.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("color.blackWhite")},
                              {QStringLiteral("enabled"), true},
                              {QStringLiteral("values"), QJsonArray{}}});
    const EffectStack old = EffectStack::fromJson(legacy);
    require(old.isConnected() && old.renderPath() == std::vector<int>({0, 1}),
            "An old effect array must load as a connected chain.");
    // A corrupt cycle in a file must not hang or render.
    QJsonArray loop = withModule.toJson();
    QJsonObject first = loop[0].toObject();
    first.insert(QStringLiteral("input"), blur);
    loop[0] = first;
    const EffectStack looped = EffectStack::fromJson(loop);
    require(!looped.isConnected() && looped.chain({}).isBlank(),
            "A cycle from a file must render nothing.");
    std::printf("graph: wiring, fan-out, open graph transparent, bridging, JSON ok\n");
}

// Node Viewer core (NodeView): what a node shows (its own picture, the
// clip a tracker analyses, a scene, nothing for a curve), the graph with
// Media Out on the node (the same passes as the rendered graph at that
// node), its info lines and the composition (no grade, no fades).
void testNodeView() {
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int blur = add("blur.gaussian");
    const int ellipse = add("mask.ellipse");
    const int merge = add("composite.merge");
    const int math = add("mask.math");
    const int tracker = add("transform.tracker");
    const int camera = add("scene3d.cameraTracker");
    const int mesh = add("scene3d.mesh");
    require(stack.connect(EffectStack::MediaIn, blur) && stack.connect(ellipse, blur, EffectPorts::Mask) &&
                stack.connect(blur, EffectStack::MediaOut),
            "Media In -> Blur (Ellipse mask) -> Media Out");
    EffectContext context;
    context.frame = 3;
    context.sourceFrame = 3;
    context.totalFrames = 10;

    const NodeView ofBlur = viewNode(stack, blur);
    require(ofBlur.content == NodeView::Content::Picture && ofBlur.pictureOf == blur &&
                ofBlur.graph.sourceOf(EffectStack::MediaOut) == blur &&
                ofBlur.graph.chain(context) == stack.chain(context),
            "A picture node shows its own output: the graph with Media Out on it.");
    const NodeView ofEllipse = viewNode(stack, ellipse);
    require(ofEllipse.content == NodeView::Content::Picture && ofEllipse.graph.sourceOf(EffectStack::MediaOut) == ellipse &&
                !(ofEllipse.graph.chain(context) == stack.chain(context)) &&
                stack.sourceOf(EffectStack::MediaOut) == blur,
            "A mask node shows its mask; the clip graph itself is untouched.");
    const NodeView ofIn = viewNode(stack, EffectStack::MediaIn);
    require(ofIn.content == NodeView::Content::Picture && ofIn.graph.sourceOf(EffectStack::MediaOut) == EffectStack::MediaIn,
            "Media In shows the clip as decoded.");
    const NodeView ofTracker = viewNode(stack, tracker);
    const NodeView ofCamera = viewNode(stack, camera);
    require(ofTracker.content == NodeView::Content::Picture && ofTracker.pictureOf == EffectStack::MediaIn &&
                ofCamera.content == NodeView::Content::Picture && ofCamera.pictureOf == EffectStack::MediaIn &&
                ofCamera.note.contains(QLatin1String("camera track")),
            "Trackers show the clip they analyse (their overlay goes on it).");
    require(viewNode(stack, math).content == NodeView::Content::Nothing && !viewNode(stack, math).note.isEmpty(),
            "A curve node has no picture, only a note.");
    require(viewNode(stack, mesh).content == NodeView::Content::Scene && stack.sceneOfNode(context, mesh) &&
                !stack.sceneOfNode(context, blur),
            "A 3D node shows its scene.");
    require(viewNode(stack, 12345).content == NodeView::Content::Nothing && nodeInfo(stack, 12345, context).empty(),
            "An unknown node shows nothing.");

    const auto lineOf = [](const std::vector<NodeInfoLine>& lines, const QString& label) {
        for (const NodeInfoLine& line : lines) {
            if (line.label == label) {
                return line.value;
            }
        }
        return QString();
    };
    const std::vector<NodeInfoLine> blurInfo = nodeInfo(stack, blur, context);
    require(lineOf(blurInfo, QStringLiteral("Rendered")).startsWith(QLatin1String("yes")) &&
                lineOf(blurInfo, QStringLiteral("Input Mask")) == endpointName(stack, ellipse) &&
                lineOf(blurInfo, QStringLiteral("Picture")) == QLatin1String("complete") &&
                lineOf(blurInfo, QStringLiteral("State")) == QLatin1String("on"),
            "Info: rendered, inputs by name, picture complete, state.");
    // A Merge without its Foreground: the picture is transparent and says why.
    const std::vector<NodeInfoLine> mergeInfo = nodeInfo(stack, merge, context);
    require(lineOf(mergeInfo, QStringLiteral("Rendered")).startsWith(QLatin1String("no")) &&
                lineOf(mergeInfo, QStringLiteral("Picture")).startsWith(QLatin1String("transparent")),
            "Info: an open required input makes the node's picture transparent.");
    require(lineOf(nodeInfo(stack, camera, context), QStringLiteral("Analysis")).startsWith(QLatin1String("not analyzed")),
            "Info: a tracker without analysis says so.");
    // A solved Camera Tracker (3D): range, error and this frame's status.
    {
        auto analysis = std::make_shared<CameraTrackAnalysis>();
        for (std::int64_t f = 0; f < 6; ++f) {
            CameraTrackFrame frame;
            frame.frame = f;
            frame.flags = f == 3 ? CameraTrackFlags::Dark : CameraTrackFlags::Solved;
            frame.error = 0.4F;
            frame.tracks = 80;
            analysis->solve.frames.push_back(frame);
        }
        analysis->solve.lens.focalMm = 35.0;
        stack.setCameraTrack(stack.indexOfNode(camera), analysis);
        const std::vector<NodeInfoLine> solved = nodeInfo(stack, camera, context);
        EffectContext other = context;
        other.sourceFrame = 2;
        require(lineOf(solved, QStringLiteral("This frame")) == QLatin1String("gap: too dark") &&
                    lineOf(nodeInfo(stack, camera, other), QStringLiteral("This frame")).startsWith(QLatin1String("solved")) &&
                    lineOf(solved, QStringLiteral("Analysis")).startsWith(QLatin1String("5 of 6")),
                "Info: the solve and this frame's status (gap or solved).");
    }
    // The composition: the clip with the viewed graph and nothing after it.
    TimelineClip clip;
    clip.id = 1;
    clip.startFrame = 0;
    clip.durationFrames = 10;
    clip.effects = std::make_shared<const EffectStack>(stack);
    clip.fadeInFrames = 4;
    ColorGrade grade;
    grade.stages.front().correction.exposureStops = 1.0F;
    clip.grade = std::make_shared<const ColorGrade>(grade);
    const FrameComposition composition = TimelineComposer::composeNodeView(clip, ofEllipse.graph, 3, QSize(64, 36), false);
    EffectContext clipContext = TimelineComposer::clipContext(clip, 3);
    clipContext.pictureAspect = 64.0F / 36.0F;
    require(composition.primary.effects == ofEllipse.graph.chain(clipContext) && composition.primary.grade.isEmpty() &&
                composition.primary.fades.isEmpty() && !composition.hasSecondary,
            "The Node Viewer composes the node's picture without grade, fades or partner.");
    std::printf("node view: pictures, trackers, scene, curve, info, composition ok\n");
}



int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testCatalog();
    testStack();
    testTransitions();
    testReferenceKernels();
    testAudioMix();
    testProcessing();
    testClipGrade();
    testGradeTools();
    testDissolveAndClipEffects();
    testTransitionRules();
    testViewerKeepsAspect();
    testGraph();
    testMergeAndMasks();
    testNodeView();
    std::printf("effect_catalog_tests passed\n");
    return 0;
}
