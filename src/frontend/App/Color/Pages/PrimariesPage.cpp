#include "PrimariesPage.h"

#include "App/Color/Controls/ToneBalance.h"
#include "App/Color/Controls/ToneWheelColumn.h"
#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QGroupBox>
#include <QHBoxLayout>

namespace {

using ToneBalance::NarrowRange;
using ToneBalance::WideRange;

// Range, neutral value and unit of a "color.correction" parameter: the
// catalog is the one source of the limits (the Effects page node uses it too).
GradeRange rangeOf(const QString& id, int decimals) {
    GradeRange range;
    range.decimals = decimals;
    const EffectDefinition* definition = EffectCatalog::instance().find(ColorCorrection::effectId());
    for (const EffectParameter& parameter : definition ? definition->parameters() : std::vector<EffectParameter>()) {
        if (parameter.id == id) {
            range.minimum = parameter.minimum;
            range.maximum = parameter.maximum;
            range.neutral = parameter.kind == EffectParameter::Kind::Color ? parameter.defaultColor[0] : parameter.defaultValue;
            range.unit = parameter.unit;
        }
    }
    return range;
}

} // namespace

PrimariesPage::PrimariesPage(QWidget* parent) : StagePage(parent) {
    auto* zones = new QHBoxLayout(this);
    zones->setContentsMargins(0, 0, 0, 0);
    zones->setSpacing(10);
    zones->addWidget(createValues(), 3);
    zones->addWidget(createWheels(), 8);
}

QWidget* PrimariesPage::createValues() {
    auto* box = new QGroupBox(tr("Primaries"), this);
    box->setObjectName(QStringLiteral("colorPrimaries"));
    auto* column = new QVBoxLayout(box);
    column->setContentsMargins(8, 12, 8, 8);
    column->setSpacing(6);
    const auto row = [this, column](const QString& id, const QString& label, int decimals, float ColorCorrection::*member) {
        return addRow(column, id, label, rangeOf(id, decimals),
                      [member](const GradeStage& stage) { return static_cast<double>(stage.correction.*member); },
                      [member](GradeStage& stage, double value) { stage.correction.*member = static_cast<float>(value); });
    };
    row(QStringLiteral("exposure"), tr("Exposure"), 2, &ColorCorrection::exposureStops);
    row(QStringLiteral("contrast"), tr("Contrast"), 3, &ColorCorrection::contrast);
    // Directly under Contrast: the two belong together.
    row(QStringLiteral("pivot"), tr("Contrast Pivot"), 3, &ColorCorrection::pivot);
    row(QStringLiteral("saturation"), tr("Saturation"), 3, &ColorCorrection::saturation);
    // Highlight roll-off, last in the primaries: how much of the range below the
    // clip level bends, and the level the highlights never pass.
    row(QStringLiteral("softClip"), tr("Soft Clip"), 2, &ColorCorrection::softClip)
        ->setToolTip(tr("Highlight roll-off: 0 = off; higher values start the bend lower"));
    row(QStringLiteral("clipLevel"), tr("Clip Level"), 2, &ColorCorrection::clipLevel)
        ->setToolTip(tr("Highlights approach this level and never pass it"));
    alignRows();
    column->addStretch(1);
    return box;
}

QWidget* PrimariesPage::createWheels() {
    auto* zone = new QWidget(this);
    auto* layout = new QHBoxLayout(zone);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    const auto group = [&](const QString& title, const QString& name, int stretch) {
        auto* box = new QGroupBox(title, zone);
        box->setObjectName(name);
        auto* inside = new QHBoxLayout(box);
        inside->setContentsMargins(8, 12, 8, 8);
        inside->setSpacing(12);
        layout->addWidget(box, stretch);
        return inside;
    };
    // Lift -> Gamma -> Gain, dark to bright, as equal columns.
    QHBoxLayout* tones = group(tr("Lift · Gamma · Gain"), QStringLiteral("colorWheels"), 3);
    addWheel(tones, QStringLiteral("lift"), tr("Lift"), NarrowRange, &ColorCorrection::lift);
    addWheel(tones, QStringLiteral("power"), tr("Gamma"), WideRange, &ColorCorrection::power);
    addWheel(tones, QStringLiteral("slope"), tr("Gain"), WideRange, &ColorCorrection::slope);
    // Offset apart: it moves the whole range, not one tone.
    addWheel(group(tr("Offset"), QStringLiteral("colorOffset"), 1), QStringLiteral("offset"), tr("Offset"), NarrowRange,
             &ColorCorrection::offset);
    return zone;
}

void PrimariesPage::addWheel(QHBoxLayout* into, const QString& id, const QString& title, float range, Member member) {
    auto* wheel = new ToneWheelColumn(title, rangeOf(id, 3), range, into->parentWidget());
    wheel->setObjectName(QStringLiteral("parameter_%1").arg(id));
    wheel->setChangedHandler([this, member](const ToneWheelColumn::Value& value) {
        change([&](GradeStage& stage) { stage.correction.*member = value; });
    });
    into->addWidget(wheel, 1);
    wheels_.emplace_back(wheel, member);
}

void PrimariesPage::showStage() {
    showRows();
    for (const auto& [wheel, member] : wheels_) {
        wheel->setValue(stage().correction.*member);
    }
}
