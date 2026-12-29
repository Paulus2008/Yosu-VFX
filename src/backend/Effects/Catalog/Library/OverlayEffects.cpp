#include "EffectLibrary.h"

#include <QCoreApplication>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

} // namespace

void addOverlayEffects(EffectCatalog& catalog) {
    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("overlay.color"), tr("Color Overlay"), EffectCategory::Overlay,
        std::vector<EffectParameter>{
            color(QStringLiteral("color"), tr("Color"), {1.0F, 0.55F, 0.2F}),
            number(QStringLiteral("opacity"), tr("Opacity"), 0.0F, 1.0F, 0.25F),
            choice(QStringLiteral("mode"), tr("Blend mode"),
                   {tr("Normal"), tr("Multiply"), tr("Screen"), tr("Add")})},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return v[3] == 0.0F ||
                   chain->append({EffectKernel::Overlay, {v[0], v[1], v[2], v[3], v[4]}});
        }));
}

} // namespace EffectLibrary
