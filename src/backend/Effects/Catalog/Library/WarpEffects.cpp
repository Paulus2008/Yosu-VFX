#include "EffectLibrary.h"
#include "SampleFilterChoice.h"

#include "backend/Effects/Warp/WarpGrid.h"
#include "backend/Effects/Warp/WarpParameters.h"
#include "backend/Effects/Warp/WarpProgram.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Most of the format an undistorted picture keeps beyond each side.
constexpr double MaximumOverscan = 0.5;

LensProgram::Lens lensOf(const std::vector<float>& v, const EffectContext& context) {
    using namespace LensValues;
    LensProgram::Lens lens;
    lens.model = {v[K1], v[K2], v[K3], v[P1], v[P2]};
    lens.centreX = v[CenterX];
    lens.centreY = v[CenterY];
    lens.squeeze = v[Squeeze];
    if (!context.pictureSize.isEmpty()) {
        lens.aspect = static_cast<double>(context.pictureSize.width()) / context.pictureSize.height();
    }
    return lens;
}

} // namespace

void addWarpEffects(EffectCatalog& catalog) {
    // LensDistort: out of the lens for tracking and compositing, back into it
    // at the end, or either way as an STMap for other programs.
    auto lens = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.lensdistort"), tr("Lens Distort"), EffectCategory::Transform,
        std::vector<EffectParameter>{
            choice(QStringLiteral("mode"), tr("Mode"), {tr("Undistort"), tr("Redistort"), tr("Generate STMap")}),
            stepped(number(QStringLiteral("k1"), tr("K1"), -2.0F, 2.0F, 0.0F), 0.005F, -0.5F, 0.5F),
            stepped(number(QStringLiteral("k2"), tr("K2"), -2.0F, 2.0F, 0.0F), 0.005F, -0.5F, 0.5F),
            stepped(number(QStringLiteral("k3"), tr("K3"), -2.0F, 2.0F, 0.0F), 0.005F, -0.5F, 0.5F),
            stepped(number(QStringLiteral("p1"), tr("P1"), -0.5F, 0.5F, 0.0F), 0.001F, -0.05F, 0.05F),
            stepped(number(QStringLiteral("p2"), tr("P2"), -0.5F, 0.5F, 0.0F), 0.001F, -0.05F, 0.05F),
            number(QStringLiteral("centerX"), tr("Center X"), -1.0F, 2.0F, 0.5F),
            number(QStringLiteral("centerY"), tr("Center Y"), -1.0F, 2.0F, 0.5F),
            number(QStringLiteral("squeeze"), tr("Squeeze"), 0.25F, 4.0F, 1.0F),
            visibleIf(toggle(QStringLiteral("overscan"), tr("Keep Overscan"), true), QStringLiteral("mode"), {0}),
            visibleIf(sampleFilterChoice(QStringLiteral("filter")), QStringLiteral("mode"), {0, 1}),
            visibleIf(choice(QStringLiteral("map"), tr("Map Of"), {tr("Undistort"), tr("Redistort")}), QStringLiteral("mode"), {2})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            using namespace LensValues;
            using LensProgram::Output;
            const LensProgram::Lens model = lensOf(v, context);
            const int mode = static_cast<int>(v[LensValues::Mode]);
            const bool map = mode == 2;
            if (!map && !model.model.isActive()) {
                return true;
            }
            const bool redistort = map ? v[Map] > 0.5F : mode == 1;
            return chain->append({EffectKernel::LensDistort,
                                  LensProgram::build(model,
                                                     map ? (redistort ? Output::RedistortMap : Output::UndistortMap)
                                                         : (redistort ? Output::Redistort : Output::Undistort),
                                                     sampleFilterOf(v[Filter]))});
        });
    lens->setOverscan([](const std::vector<float>& v, const EffectContext& context) {
        using namespace LensValues;
        if (v[LensValues::Mode] > 0.5F || v[Overscan] < 0.5F) {
            return 0.0F;
        }
        // In steps: a keyed lens does not change the size of the picture every frame.
        const double needed = lensOf(v, context).overscan(MaximumOverscan);
        return static_cast<float>(std::min(MaximumOverscan, std::ceil(needed * 16.0 - 1e-3) / 16.0));
    });
    catalog.add(std::move(lens));

    // Displace: glass, water, hot air. The map says how far, or is the relief of what
    // the light goes through.
    auto displace = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.displace"), tr("Displace"), EffectCategory::Transform,
        std::vector<EffectParameter>{
            choice(QStringLiteral("map"), tr("Map Is"), {tr("Height (refraction)"), tr("Offsets (vectors)")}),
            choice(QStringLiteral("channelX"), tr("Channel X"), {tr("Red"), tr("Green"), tr("Blue"), tr("Alpha"), tr("Luminance")}, 4),
            choice(QStringLiteral("channelY"), tr("Channel Y"), {tr("Red"), tr("Green"), tr("Blue"), tr("Alpha"), tr("Luminance")}, 4),
            stepped(number(QStringLiteral("scaleX"), tr("Refraction Scale X"), -100000.0F, 100000.0F, 100.0F, tr("px")), 1.0F, -500.0F, 500.0F),
            stepped(number(QStringLiteral("scaleY"), tr("Refraction Scale Y"), -100000.0F, 100000.0F, 100.0F, tr("px")), 1.0F, -500.0F, 500.0F),
            visibleIf(number(QStringLiteral("middle"), tr("Value for No Shift"), -10.0F, 10.0F, 0.0F), QStringLiteral("map"), {1}),
            number(QStringLiteral("smooth"), tr("Smooth Map"), 0.0F, 100.0F, 2.0F, tr("px")),
            stepped(number(QStringLiteral("limit"), tr("Largest Shift"), 0.0F, 2000.0F, 200.0F, tr("px")), 1.0F, 0.0F, 500.0F),
            choice(QStringLiteral("edge"), tr("Edge"), {tr("Transparent"), tr("Clamp"), tr("Mirror"), tr("Wrap")}, 1),
            sampleFilterChoice(QStringLiteral("filter"))},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            using namespace DisplaceProgram;
            if (!context.plateWired || (v[3] == 0.0F && v[4] == 0.0F) || v[7] <= 0.0F) {
                chain->recall();
                return chain->append({EffectKernel::Shuffle, {4.0F, 5.0F, 6.0F, 7.0F}}); // the picture as it is
            }
            const bool slopes = v[0] < 0.5F;
            std::vector<float> p(Floats);
            p[ChannelX] = v[1];
            p[ChannelY] = v[2];
            p[Slopes] = slopes ? 1.0F : 0.0F;
            p[Middle] = slopes ? 0.0F : v[5];
            // A relief is as steep in a smaller picture, but over fewer pixels.
            const float steps = slopes ? 10.0F * context.pixelScale : 1.0F;
            p[ScaleX] = v[3] * steps;
            p[ScaleY] = v[4] * steps;
            p[Limit] = v[7];
            p[Edge] = v[8];
            p[Filter] = sampleFilterOf(v[9]);
            return chain->appendGaussian(v[6]) && chain->append({EffectKernel::Displace, std::move(p)});
        });
    displace->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                        {EffectPorts::Second, tr("Map"), EffectStream::Image, false},
                        {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                       EffectStream::Image);
    displace->setNote(tr("Bends the picture by a second one. Height: light is refracted at the slopes of the map, as by glass, water or hot air "
                         "(noise, or the fire of a simulation). Offsets: every value is a shift, X to the right and Y up."));
    catalog.add(std::move(displace));

    // GridWarp: the picture pulled from the source grid to the destination grid
    // (EffectInstance::grid, edited in the viewer).
    auto warp = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.gridwarp"), tr("Grid Warp"), EffectCategory::Transform,
        std::vector<EffectParameter>{
            stepped(number(QStringLiteral("columns"), tr("Columns"), 3.0F, 32.0F, 4.0F), 1.0F),
            stepped(number(QStringLiteral("rows"), tr("Rows"), 3.0F, 32.0F, 4.0F), 1.0F),
            number(QStringLiteral("amount"), tr("Warp Amount"), 0.0F, 1.0F, 1.0F),
            number(QStringLiteral("mix"), tr("Mix"), 0.0F, 1.0F, 1.0F),
            sampleFilterChoice(QStringLiteral("filter"), 2),
            choice(QStringLiteral("outside"), tr("Beyond the Grid"), {tr("Transparent"), tr("Picture")})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            using namespace GridValues;
            if (!context.grid) {
                return true; // regular: nothing moves
            }
            const int columns = static_cast<int>(std::lround(v[Columns]));
            const int rows = static_cast<int>(std::lround(v[Rows]));
            std::shared_ptr<const WarpGrid> grid = context.grid;
            if (grid->columns() != columns || grid->rows() != rows) {
                auto resized = std::make_shared<WarpGrid>(*grid);
                resized->resize(columns, rows);
                grid = std::move(resized);
            }
            std::vector<float> parameters = GridProgram::build(grid->source(), grid->destination(context.sourceFrame),
                                                               {v[Amount], v[Mix], sampleFilterOf(v[Filter]), v[Outside] > 0.5F});
            return parameters.empty() || chain->append({EffectKernel::GridWarp, std::move(parameters)});
        });
    warp->setUsesGrid(true);
    catalog.add(std::move(warp));
}

} // namespace EffectLibrary
