#include "EffectLibrary.h"

#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Defocus/DefocusParameters.h"
#include "backend/Effects/Defocus/DefocusProgram.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

DefocusProgram::Settings settingsOf(const std::vector<float>& v, const QString& depth) {
    using namespace DefocusValues;
    DefocusProgram::Settings s;
    s.depth = static_cast<DefocusProgram::Depth>(static_cast<int>(v[Convention]));
    s.channel = ChannelRouting::Copy::Pick::parse(depth).channel;
    s.nearest = v[Near];
    s.farthest = v[Far];
    s.focus = v[FocalPlane];
    s.zone = v[DepthOfField];
    s.maximum = v[MaximumBlur];
    s.infinity = v[Size] * v[MaximumBlur];
    s.blades = v[Shape] > 0.5F ? static_cast<int>(std::lround(v[Blades])) : 0;
    s.curvature = v[Curvature];
    s.rotation = v[Rotation];
    s.squeeze = v[Squeeze];
    s.catsEye = v[CatsEye];
    s.gain = v[Gain];
    s.threshold = v[Threshold];
    return s;
}

} // namespace

void addDefocusEffects(EffectCatalog& catalog) {
    // ZDefocus: depth of field from a depth layer, of the Depth input or, while
    // that is open, of the picture itself (GraphCompiler, ChannelRole::Depth).
    EffectParameter layer = text(QStringLiteral("depth"), tr("Depth"), QStringLiteral("depth.Z"));
    layer.panel = true;
    const QString convention = QStringLiteral("convention");
    const QString shape = QStringLiteral("shape");
    std::vector<EffectParameter> parameters{layer};
    const auto add = [&parameters](const QString& section, std::vector<EffectParameter> group) {
        for (EffectParameter& parameter : inSection(section, std::move(group))) {
            parameters.push_back(std::move(parameter));
        }
    };
    add(tr("Depth"),
        {choice(convention, tr("Depth Is"), {tr("Distance (Z)"), tr("Inverse Distance (1/Z)"), tr("Normalized 0…1")}),
         visibleIf(stepped(number(QStringLiteral("near"), tr("Near"), 0.0F, 100000.0F, 0.1F), 0.1F, 0.0F, 100.0F), convention, {2}),
         visibleIf(stepped(number(QStringLiteral("far"), tr("Far"), 0.0F, 100000.0F, 100.0F), 1.0F, 0.0F, 1000.0F), convention, {2})});
    add(tr("Focus"),
        {stepped(number(QStringLiteral("focalPlane"), tr("Focal Plane Distance"), 0.0F, 100000.0F, 5.0F), 0.1F, 0.0F, 50.0F),
         stepped(number(QStringLiteral("depthOfField"), tr("Depth of Field"), 0.0F, 100000.0F, 0.0F), 0.05F, 0.0F, 10.0F),
         number(QStringLiteral("size"), tr("Size"), 0.0F, 4.0F, 0.5F),
         stepped(number(QStringLiteral("maximumBlur"), tr("Max Blur Radius"), 0.0F, DefocusProgram::MaximumRadius, 60.0F, tr("px")), 1.0F, 0.0F, 200.0F)});
    add(tr("Bokeh"),
        {choice(shape, tr("Aperture"), {tr("Circle"), tr("Bladed Iris")}),
         visibleIf(stepped(number(QStringLiteral("blades"), tr("Blades"), 5.0F, 9.0F, 6.0F), 1.0F), shape, {1}),
         visibleIf(number(QStringLiteral("curvature"), tr("Blade Curvature"), 0.0F, 1.0F, 0.2F), shape, {1}),
         visibleIf(number(QStringLiteral("rotation"), tr("Rotation"), -180.0F, 180.0F, 0.0F, tr("°")), shape, {1}),
         number(QStringLiteral("squeeze"), tr("Anamorphic Squeeze"), 1.0F, 2.0F, 1.0F),
         number(QStringLiteral("catsEye"), tr("Cat's Eye"), 0.0F, 1.0F, 0.0F),
         stepped(number(QStringLiteral("gain"), tr("Specular Gain"), 0.0F, 10.0F, 0.0F), 0.1F, 0.0F, 4.0F),
         stepped(number(QStringLiteral("threshold"), tr("Specular Threshold"), 0.0F, 100.0F, 1.0F), 0.05F, 0.0F, 4.0F)});

    auto effect = std::make_unique<DefinedEffect>(
        DefocusValues::Id, tr("ZDefocus"), EffectCategory::BlurSharpen, std::move(parameters),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            // Current: the depth. Held: the picture.
            const DefocusProgram::Settings settings = settingsOf(v, context.text);
            if (!(settings.infinity > 0.0F) || !(settings.maximum > 0.0F)) {
                return chain->append({EffectKernel::Shuffle, {4.0F, 5.0F, 6.0F, 7.0F}});
            }
            const int radii = chain->slotCount();
            const int picture = radii + 1;
            bool ok = chain->append({EffectKernel::DefocusCoc, DefocusProgram::coc(settings)}) &&
                      chain->append({EffectKernel::DefocusPack, {}});
            chain->store(radii);
            chain->recall();
            chain->store(picture);
            chain->load(radii);
            ok = ok && chain->append({EffectKernel::DefocusLevels, DefocusProgram::levels(settings)}) &&
                 chain->append({EffectKernel::Push, {}});
            chain->load(radii);
            ok = ok && chain->append({EffectKernel::Push, {}});
            chain->load(picture);
            return ok && chain->append({EffectKernel::DefocusGather, DefocusProgram::gather(settings)});
        },
        true); // follows the depth of a film
    effect->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                      {EffectPorts::Second, tr("Depth"), EffectStream::Image, false, false, std::nullopt, -1, true},
                      {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                     EffectStream::Image);
    effect->setChannelRole(ChannelRole::Depth);
    catalog.add(std::move(effect));
}

} // namespace EffectLibrary
