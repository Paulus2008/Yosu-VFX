#include "EffectLibrary.h"

#include "backend/Effects/Kernels/GlowBuilder.h"
#include "backend/Effects/Kernels/LensFlare.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QCoreApplication>

#include <cmath>
#include <iterator>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

} // namespace

void addStylizeEffects(EffectCatalog& catalog) {
    // Multiplicative grain (black stays black). "Animated" reseeds every frame.
    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("stylize.filmGrain"), tr("Film Grain"), EffectCategory::Stylize,
        std::vector<EffectParameter>{
            number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 0.15F),
            number(QStringLiteral("size"), tr("Grain size"), 1.0F, 8.0F, 1.0F, tr("px")),
            choice(QStringLiteral("animated"), tr("Pattern"),
                   {tr("Animated"), tr("Static")})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const float seed = v[2] < 0.5F ? static_cast<float>(context.frame % 65536) : 0.0F;
            return v[0] == 0.0F || chain->append({EffectKernel::Grain, {v[0], v[1], seed}});
        },
        true));

    // VFX glow in the unbounded working space: highlights above the threshold
    // are spread and added back, so HDR values (> 1.0) glow in proportion
    // instead of being clipped first (GlowBuilder). A Math node on Falloff
    // shapes the spread (f(t), t = 1 at the light, 0 at the radius), the
    // threshold knee or both.
    const QString type = QStringLiteral("type");
    auto glow = std::make_unique<DefinedEffect>(
        QStringLiteral("stylize.glow"), tr("Glow"), EffectCategory::Stylize,
        std::vector<EffectParameter>{
            number(QStringLiteral("threshold"), tr("Threshold"), 0.0F, 20.0F, 0.8F),
            number(QStringLiteral("softness"), tr("Threshold softness"), 0.0F, 1.0F, 0.5F),
            number(QStringLiteral("radius"), tr("Radius"), 0.0F,
                   static_cast<float>(EffectChain::MaximumRadius), 25.0F, tr("px")),
            number(QStringLiteral("intensity"), tr("Intensity"), 0.0F, 10.0F, 1.0F),
            color(QStringLiteral("tint"), tr("Tint"), {1.0F, 1.0F, 1.0F}, 4.0F),
            choice(QStringLiteral("mask"), tr("Mask"),
                   {tr("None"), tr("Alpha"), tr("Inverted alpha")}),
            number(QStringLiteral("maskInfluence"), tr("Mask influence"), 0.0F, 1.0F, 1.0F),
            choice(QStringLiteral("output"), tr("Output"), {tr("Composite"), tr("Glow only")}),
            addedLater(choice(type, tr("Spread"), {tr("Single Gaussian"), tr("Multi-level")}, 1), 0.0F),
            visibleIf(number(QStringLiteral("falloff"), tr("Falloff"), 0.1F, 10.0F, 2.0F), type, {1}),
            choice(QStringLiteral("measure"), tr("Threshold on"),
                   {tr("Brightest channel"), tr("Luminance (Rec. 709)"), tr("Luminance (ACEScg)")}),
            number(QStringLiteral("aspect"), tr("Aspect (anamorphic)"), 0.125F, 8.0F, 1.0F),
            number(QStringLiteral("aberration"), tr("Chromatic Aberration"), 0.0F, 0.1F, 0.0F),
            visibleIf(addedLater(choice(QStringLiteral("border"), tr("Outside the Picture"),
                                        {tr("Edge pixels"), tr("Black")}, 1),
                                 0.0F),
                      type, {0}),
            choice(QStringLiteral("maskStage"), tr("Mask Stage"),
                   {tr("After (limits the result)"), tr("Before (masks the light)")}),
            choice(QStringLiteral("curveTarget"), tr("Math Curve shapes"),
                   {tr("Falloff"), tr("Threshold knee"), tr("Both")})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            GlowSettings glow;
            glow.threshold = v[0];
            glow.knee = v[1];
            glow.radius = v[2];
            glow.intensity = v[3];
            glow.tint = {v[4], v[5], v[6]};
            glow.maskMode = static_cast<int>(v[7]);
            glow.maskInfluence = v[8];
            glow.glowOnly = v[9] > 0.5F;
            glow.spread = static_cast<GlowSettings::Spread>(static_cast<int>(v[10]));
            glow.falloff = v[11];
            glow.measure = static_cast<GlowSettings::Measure>(static_cast<int>(v[12]));
            glow.aspect = v[13];
            glow.aberration = v[14];
            glow.borderBlack = v[15] > 0.5F;
            if (v[17] != 1.0F) {
                glow.falloffCurve = context.falloff;
            }
            if (v[17] != 0.0F) {
                glow.kneeCurve = context.falloff;
            }
            return GlowBuilder::append(chain, glow, context.mask.get());
        });
    glow->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                    {EffectPorts::Second, tr("Falloff"), EffectStream::Curve, false},
                    {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                   EffectStream::Image);
    glow->setPremask(16);
    catalog.add(std::move(glow));

    // Lens flares: of the brightest spots of the picture, of a tracked point or of the
    // lights of a 3D scene.
    const QString source = QStringLiteral("source");
    const QString lensTitle = tr("Lens");
    std::vector<EffectParameter> parameters = inSection(tr("Light"), {
        choice(source, tr("Light Source"), {tr("Hotspots of the picture"), tr("Position / Tracker"), tr("Lights of the 3D scene")}),
        visibleIf(stepped(number(QStringLiteral("threshold"), tr("Threshold"), 0.0F, 100.0F, 1.0F), 0.05F, 0.0F, 10.0F), source, {0}),
        visibleIf(number(QStringLiteral("softness"), tr("Threshold softness"), 0.0F, 1.0F, 0.5F), source, {0}),
        visibleIf(stepped(number(QStringLiteral("hotspots"), tr("Most Hotspots"), 1.0F, static_cast<float>(FlareProgram::MostLights), 4.0F), 1.0F), source, {0}),
        visibleIf(number(QStringLiteral("x"), tr("Position X"), -1.0F, 2.0F, 0.7F), source, {1}),
        visibleIf(number(QStringLiteral("y"), tr("Position Y"), -1.0F, 2.0F, 0.3F), source, {1}),
        visibleIf(color(QStringLiteral("colour"), tr("Light Color"), {1.0F, 0.9F, 0.8F}, 10.0F), source, {1}),
        stepped(number(QStringLiteral("intensity"), tr("Intensity"), 0.0F, 20.0F, 1.0F), 0.05F, 0.0F, 4.0F)});
    const auto add = [&parameters](std::vector<EffectParameter> section) {
        parameters.insert(parameters.end(), std::make_move_iterator(section.begin()), std::make_move_iterator(section.end()));
    };
    add(inSection(lensTitle, {
        choice(QStringLiteral("lens"), tr("Lens"), {tr("Coated prime"), tr("Zoom (many glasses)"), tr("Anamorphic"), tr("Vintage, uncoated")}, 2),
        number(QStringLiteral("ghosts"), tr("Ghosts"), 0.0F, 4.0F, 1.0F),
        number(QStringLiteral("ghostSize"), tr("Ghost Size"), 0.0F, 4.0F, 1.0F),
        number(QStringLiteral("dispersion"), tr("Chromatic Dispersion"), 0.0F, 5.0F, 1.0F),
        stepped(number(QStringLiteral("blades"), tr("Iris Blades"), 5.0F, 9.0F, 8.0F), 1.0F),
        number(QStringLiteral("bladeTurn"), tr("Iris Rotation"), -180.0F, 180.0F, 12.0F, tr("°")),
        number(QStringLiteral("roundness"), tr("Iris Roundness"), 0.0F, 1.0F, 0.2F)}));
    add(inSection(tr("Streak"), {
        number(QStringLiteral("streak"), tr("Anamorphic Streak"), 0.0F, 4.0F, 1.0F),
        choice(QStringLiteral("streakLook"), tr("Streak Color"), {tr("Blue"), tr("Gold"), tr("Own color")}),
        visibleIf(color(QStringLiteral("streakTint"), tr("Own Color"), {1.0F, 0.2F, 0.35F}), QStringLiteral("streakLook"), {2}),
        number(QStringLiteral("streakLength"), tr("Length"), 0.05F, 4.0F, 1.1F),
        stepped(number(QStringLiteral("streakThickness"), tr("Thickness"), 0.0005F, 0.1F, 0.004F), 0.0005F, 0.0005F, 0.02F),
        number(QStringLiteral("streakTurn"), tr("Rotation"), -90.0F, 90.0F, 0.0F, tr("°"))}));
    add(inSection(tr("Glow, Star & Halo"), {
        number(QStringLiteral("glow"), tr("Glow"), 0.0F, 4.0F, 1.0F),
        number(QStringLiteral("star"), tr("Starburst"), 0.0F, 4.0F, 0.5F),
        number(QStringLiteral("starSize"), tr("Starburst Size"), 0.01F, 2.0F, 0.35F),
        number(QStringLiteral("halo"), tr("Halo Ring"), 0.0F, 4.0F, 0.3F),
        number(QStringLiteral("haloSize"), tr("Halo Size"), 0.05F, 1.5F, 0.4F)}));
    add(inSection(tr("Lens Dirt"), {
        number(QStringLiteral("dirt"), tr("Lens Dirt"), 0.0F, 4.0F, 0.0F),
        number(QStringLiteral("dirtScale"), tr("Dirt Size"), 0.1F, 5.0F, 1.0F),
        choice(QStringLiteral("output"), tr("Output"), {tr("Composite"), tr("Flare only")})}));
    auto flare = std::make_unique<DefinedEffect>(
        QStringLiteral("stylize.lensflare"), tr("Lens Flare"), EffectCategory::Stylize, std::move(parameters),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            enum { Source, Threshold, Softness, Hotspots, X, Y, Colour, Intensity = Colour + 3, Lens, Ghosts, GhostSize, Dispersion, Blades,
                   BladeTurn, Roundness, Streak, StreakLook, StreakTint, StreakLength = StreakTint + 3, StreakThickness, StreakTurn, Glow,
                   Star, StarSize, Halo, HaloSize, Dirt, DirtScale, Output };
            const auto at = [&v](int index) { return v[static_cast<std::size_t>(index)]; };
            const auto whole = [&at](int index) { return static_cast<int>(std::lround(at(index))); };
            FlareSettings flare;
            flare.detected = 0;
            if (whole(Source) == 0) {
                flare.detected = whole(Hotspots);
                flare.threshold = at(Threshold);
                flare.softness = at(Softness);
            } else if (whole(Source) == 2) {
                flare.given = context.lights;
            } else {
                // The tracker moves the light as it moves a picture: in heights from the middle.
                const double aspect = context.pictureAspect > 0.0F ? context.pictureAspect : 16.0 / 9.0;
                std::optional<std::pair<double, double>> place{{(at(X) - 0.5) * aspect, at(Y) - 0.5}};
                if (context.motion) {
                    place = context.motion->map(place->first, place->second);
                }
                if (place) {
                    flare.given.push_back({{static_cast<float>(place->first / aspect + 0.5), static_cast<float>(place->second + 0.5)},
                                           {at(Colour), at(Colour + 1), at(Colour + 2)}});
                }
            }
            flare.intensity = at(Intensity);
            flare.lens = static_cast<FlareSettings::Lens>(whole(Lens));
            flare.ghosts = at(Ghosts);
            flare.ghostSize = at(GhostSize);
            flare.dispersion = at(Dispersion);
            flare.blades = whole(Blades);
            flare.bladeTurn = at(BladeTurn);
            flare.roundness = at(Roundness);
            flare.streak = at(Streak);
            flare.streakTint = whole(StreakLook) == 0   ? std::array<float, 3>{0.18F, 0.42F, 1.0F}
                               : whole(StreakLook) == 1 ? std::array<float, 3>{1.0F, 0.62F, 0.18F}
                                                        : std::array<float, 3>{at(StreakTint), at(StreakTint + 1), at(StreakTint + 2)};
            flare.streakLength = at(StreakLength);
            flare.streakThickness = at(StreakThickness);
            flare.streakTurn = at(StreakTurn);
            flare.glow = at(Glow);
            flare.star = at(Star);
            flare.starSize = at(StarSize);
            flare.halo = at(Halo);
            flare.haloSize = at(HaloSize);
            flare.dirt = at(Dirt);
            flare.dirtScale = at(DirtScale);
            flare.dirtPicture = context.plateWired;
            flare.flareOnly = whole(Output) == 1;
            return LensFlare::append(chain, flare);
        });
    EffectPort dirt{EffectPorts::Second, tr("Lens Dirt"), EffectStream::Image, false};
    dirt.derived = true;
    flare->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                     dirt,
                     {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                     {EffectPorts::Motion, tr("Track"), EffectStream::Transform, false},
                     {EffectPorts::CameraDock, tr("Light & Camera"), EffectStream::Scene, false}},
                    EffectStream::Image);
    flare->setNote(tr("Finds the brightest spots of the picture (scene-linear, above the threshold) or takes a tracked point or the lights of a 3D "
                      "scene, and adds what a lens makes of them: ghosts along the axis, streaks, diffraction spikes, a halo and lit dust."));
    catalog.add(std::move(flare));

    // What a simple lens does towards the edges of its picture. Enlarged by the same
    // amount, so the blue picture still reaches the edge.
    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("stylize.aberration"), tr("Chromatic Aberration"), EffectCategory::Stylize,
        std::vector<EffectParameter>{stepped(number(QStringLiteral("amount"), tr("Amount"), 0.0F, 0.05F, 0.003F), 0.0005F, 0.0F, 0.02F)},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            const double zoom = 1.0 + 1.05 * v[0];
            return v[0] == 0.0F || (chain->appendTransform(MotionMatrix::scaling(zoom, zoom), static_cast<int>(TransformEdge::Clamp), 1) &&
                                    chain->append({EffectKernel::GlowAberration, {v[0]}}));
        }));

    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("stylize.vignette"), tr("Vignette"), EffectCategory::Stylize,
        std::vector<EffectParameter>{
            number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 0.5F),
            number(QStringLiteral("start"), tr("Start"), 0.0F, 1.5F, 0.6F),
            number(QStringLiteral("softness"), tr("Softness"), 0.01F, 1.5F, 0.6F)},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return v[0] == 0.0F || chain->append({EffectKernel::Vignette, {v[0], v[1], v[2]}});
        }));
}

} // namespace EffectLibrary
