#pragma once

#include "backend/Memory/MemoryTierManager.h"

#include <QString>

class QSettings;

// How much memory the caches may take. Belongs to the computer, not to a
// project: kept in QSettings under "memory/".
struct MemorySettings {
    int hostPercent = 60; // of the RAM other programs leave free
    bool spill = true;    // caches continue on the scratch drive
    QString scratchDirectory; // empty = the temporary directory
    int scratchGigabytes = 64;
    int exportGigabytes = 3; // RAM of the caches while a video is exported, at most
    int partMinutes = 2;     // an export in parts saves one so often
    int mostTries = 5;       // after a failure, then the user is told

    bool operator==(const MemorySettings& o) const {
        return hostPercent == o.hostPercent && spill == o.spill && scratchDirectory == o.scratchDirectory &&
               scratchGigabytes == o.scratchGigabytes && exportGigabytes == o.exportGigabytes && partMinutes == o.partMinutes &&
               mostTries == o.mostTries;
    }
    bool operator!=(const MemorySettings& o) const { return !(*this == o); }

    // Missing or invalid values keep the defaults.
    static MemorySettings load(const QSettings& settings);
    void save(QSettings& settings) const;

    MemoryTierManager::Settings tiers() const;
};
