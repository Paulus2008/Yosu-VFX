#pragma once

#include "MemorySettings.h"

#include <QWidget>

class QCheckBox;
class QLineEdit;
class QSpinBox;

// Settings page "Memory": RAM share of the caches and the scratch drive.
class MemorySettingsPage final : public QWidget {
public:
    explicit MemorySettingsPage(QWidget* parent = nullptr);

    MemorySettings settings() const;
    void setSettings(const MemorySettings& settings);
    void restoreDefaults() { setSettings({}); }

private:
    void chooseDirectory();

    QSpinBox* hostPercent_ = nullptr;
    QCheckBox* spill_ = nullptr;
    QLineEdit* directory_ = nullptr;
    QSpinBox* gigabytes_ = nullptr;
    QSpinBox* exportGigabytes_ = nullptr;
    QSpinBox* partMinutes_ = nullptr;
    QSpinBox* mostTries_ = nullptr;
};
