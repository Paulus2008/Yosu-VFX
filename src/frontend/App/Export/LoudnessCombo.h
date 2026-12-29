#pragma once

#include "backend/Export/Audio/LoudnessNormalizer.h"

#include <QComboBox>
#include <QVariant>

#include <optional>

// The choice of a target loudness, the same in both export dialogs.
inline QComboBox* newLoudnessCombo(QWidget* parent) {
    auto* combo = new QComboBox(parent);
    combo->addItem(QObject::tr("Off (as mixed)"));
    for (const LoudnessTarget& target : loudnessTargets()) {
        combo->addItem(QObject::tr(target.label), target.lufs);
    }
    combo->setToolTip(QObject::tr("Measures the whole mix first (ITU-R BS.1770-4) and brings it to this loudness.\n"
                                  "The true-peak limiter keeps it below -1 dBTP."));
    return combo;
}
inline std::optional<float> chosenLoudness(const QComboBox& combo) {
    const QVariant value = combo.currentData();
    return value.isValid() ? std::optional<float>(value.toFloat()) : std::nullopt;
}
inline void chooseLoudness(QComboBox& combo, std::optional<float> lufs) {
    combo.setCurrentIndex(lufs ? std::max(0, combo.findData(*lufs)) : 0);
}
