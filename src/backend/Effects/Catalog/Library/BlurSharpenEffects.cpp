#include "EffectLibrary.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

} // namespace

void addBlurSharpenEffects(EffectCatalog& catalog) {
    // Separable Gaussian: radius ~ 3 sigma; wide radii strided (EffectChain).
    // Mask Stage: the mask limits the result (outside it the input stays), or
    // it cuts the picture first: only the masked part is blurred, spreads
    // past the mask edge and lies over the input.
    auto blur = std::make_unique<DefinedEffect>(
        QStringLiteral("blur.gaussian"), tr("Gaussian Blur"), EffectCategory::BlurSharpen,
        std::vector<EffectParameter>{
            number(QStringLiteral("radius"), tr("Radius"), 0.0F,
                   static_cast<float>(EffectChain::MaximumRadius), 4.0F, tr("px")),
            choice(QStringLiteral("maskStage"), tr("Mask Stage"),
                   {tr("After (limits the result)"), tr("Before (blurs the masked part)")}),
            choice(QStringLiteral("border"), tr("Outside the Picture"),
                   {tr("Edge pixels"), tr("Transparent")})},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const bool border = v[2] > 0.5F;
            if (!context.mask) {
                return chain->appendGaussian(v[0], border);
            }
            chain->append({EffectKernel::Push, {}}); // the input, below the blurred part
            chain->append({EffectKernel::Push, {}});
            chain->appendChain(*context.mask);
            return chain->append({EffectKernel::MaskApply, {}}) && chain->appendGaussian(v[0], border) &&
                   chain->append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}});
        });
    blur->setPremask(1);
    catalog.add(std::move(blur));

    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("blur.sharpen"), tr("Sharpen"), EffectCategory::BlurSharpen,
        std::vector<EffectParameter>{
            number(QStringLiteral("amount"), tr("Amount"), 0.0F, 5.0F, 1.0F),
            number(QStringLiteral("distance"), tr("Distance"), 1.0F, 8.0F, 1.0F, tr("px"))},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return v[0] == 0.0F || chain->append({EffectKernel::Sharpen, {v[0], v[1]}});
        }));
}

} // namespace EffectLibrary
