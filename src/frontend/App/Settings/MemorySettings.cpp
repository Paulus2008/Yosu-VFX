#include "MemorySettings.h"

#include <QSettings>

#include <algorithm>

MemorySettings MemorySettings::load(const QSettings& settings) {
    MemorySettings result;
    const auto number = [&settings](const QString& key, int fallback, int low, int high) {
        bool valid = false;
        const int value = settings.value(key).toInt(&valid);
        return valid ? std::clamp(value, low, high) : fallback;
    };
    result.hostPercent = number(QStringLiteral("memory/hostPercent"), result.hostPercent, 10, 90);
    result.scratchGigabytes = number(QStringLiteral("memory/scratchGigabytes"), result.scratchGigabytes, 1, 4096);
    result.exportGigabytes = number(QStringLiteral("memory/exportGigabytes"), result.exportGigabytes, 1, 256);
    result.partMinutes = number(QStringLiteral("memory/partMinutes"), result.partMinutes, 1, 60);
    result.mostTries = number(QStringLiteral("memory/mostTries"), result.mostTries, 1, 99);
    result.spill = settings.value(QStringLiteral("memory/spill"), result.spill).toBool();
    result.scratchDirectory = settings.value(QStringLiteral("memory/scratchDirectory")).toString();
    return result;
}

void MemorySettings::save(QSettings& settings) const {
    settings.setValue(QStringLiteral("memory/hostPercent"), hostPercent);
    settings.setValue(QStringLiteral("memory/scratchGigabytes"), scratchGigabytes);
    settings.setValue(QStringLiteral("memory/exportGigabytes"), exportGigabytes);
    settings.setValue(QStringLiteral("memory/partMinutes"), partMinutes);
    settings.setValue(QStringLiteral("memory/mostTries"), mostTries);
    settings.setValue(QStringLiteral("memory/spill"), spill);
    settings.setValue(QStringLiteral("memory/scratchDirectory"), scratchDirectory);
}

MemoryTierManager::Settings MemorySettings::tiers() const {
    MemoryTierManager::Settings result;
    result.hostShare = hostPercent / 100.0;
    result.spill = spill;
    result.scratchDirectory = scratchDirectory;
    result.scratchBytes = static_cast<std::uint64_t>(scratchGigabytes) << 30;
    return result;
}
