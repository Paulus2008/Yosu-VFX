#include "EffectLibrary.h"

#include "backend/Effects/Roto/RotoParameters.h"

#include <QCoreApplication>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

} // namespace

void addPaintEffects(EffectCatalog& catalog) {
    // RotoPaint: strokes onto the input (EffectInstance::roto, painted in the
    // viewer). EffectStack makes the passes: strokes may take their picture from
    // other frames of the input or of Bg2.
    auto effect = std::make_unique<DefinedEffect>(
        RotoValues::Paint, tr("RotoPaint"), EffectCategory::Composite, std::vector<EffectParameter>{},
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; }, true);
    effect->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                      {EffectPorts::Second, tr("Bg2"), EffectStream::Image, false},
                      {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                      {EffectPorts::Motion, tr("Tracker"), EffectStream::Transform, false}},
                     EffectStream::Image);
    effect->setRotoContent(RotoContent::Strokes);
    catalog.add(std::move(effect));
}

} // namespace EffectLibrary
