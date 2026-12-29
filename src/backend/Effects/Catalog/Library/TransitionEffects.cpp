#include "EffectLibrary.h"

#include <QCoreApplication>

#include <algorithm>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Timeline-level fades: an Overlay pass in normal mode whose opacity follows
// the frame. Frame 0 of a fade-in (and the last frame of a fade-out) is the
// full colour.
bool fade(const std::vector<float>& v, float opacity, EffectChain* chain) {
    opacity = std::clamp(opacity, 0.0F, 1.0F);
    return opacity <= 0.0F || chain->append({EffectKernel::Overlay, {v[1], v[2], v[3], opacity, 0.0F}});
}

} // namespace

void addTransitionEffects(EffectCatalog& catalog) {
    const auto parameters = [] {
        return std::vector<EffectParameter>{
            number(QStringLiteral("duration"), tr("Duration"), 1.0F, 600.0F, 24.0F, tr("frames")),
            color(QStringLiteral("color"), tr("Color"), {0.0F, 0.0F, 0.0F})};
    };
    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("transition.fadeIn"), tr("Fade In"), EffectCategory::Transition,
        parameters(),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const float duration = std::max(v[0], 1.0F);
            return fade(v, 1.0F - static_cast<float>(context.frame) / duration, chain);
        },
        true));
    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("transition.fadeOut"), tr("Fade Out"), EffectCategory::Transition,
        parameters(),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const float duration = std::max(v[0], 1.0F);
            const float framesLeft = static_cast<float>(context.totalFrames - 1 - context.frame);
            return context.totalFrames <= 0 || fade(v, 1.0F - framesLeft / duration, chain);
        },
        true));
}

} // namespace EffectLibrary
