#pragma once

#include "MemorySettings.h"
#include "Scene3DSettings.h"
#include "TimelineSettings.h"

#include <QDialog>
#include <QSize>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTabWidget;
class ShortcutManager;
class MemorySettingsPage;
class Scene3DSettingsPage;
class ShortcutSettingsPage;

// Settings page for the timeline format: resolution, working bit depth and
// OpenColorIO color management.
class TimelineSettingsPage final : public QWidget {
public:
    explicit TimelineSettingsPage(const TimelineSettings& settings,
                                  QWidget* parent = nullptr);

    TimelineSettings settings() const;
    void setSettings(const TimelineSettings& settings);
    void restoreDefaults();

private:
    void selectResolution(const QSize& size);
    TimelineSettings controls() const;
    void updateResolutionInfo();
    void updateBitDepthInfo();
    void updateTimecode(); // the start as the chosen rate counts it
    void populateViews(const QString& preferredView);
    void updateColorPreview();

    QComboBox* presetCombo_ = nullptr;
    QLabel* resolutionInfo_ = nullptr;
    QComboBox* bitDepthCombo_ = nullptr;
    QLabel* bitDepthInfo_ = nullptr;
    QComboBox* inputColorSpace_ = nullptr;
    QComboBox* workingColorSpace_ = nullptr;
    QComboBox* display_ = nullptr;
    QComboBox* view_ = nullptr;
    QComboBox* signalLimit_ = nullptr;
    QLabel* colorInfo_ = nullptr;
    QComboBox* frameRateCombo_ = nullptr;
    QComboBox* conversionCombo_ = nullptr;
    QLineEdit* startTimecode_ = nullptr;
    QCheckBox* dropFrame_ = nullptr;
    QComboBox* effectsCanvas_ = nullptr;
    bool updating_ = false;
    // Colour names left alone stay what the project says: "the default of the
    // config", or one this config does not have.
    TimelineSettings base_;
    TimelineSettings shown_; // controls() of base_
};

class SavingSettingsPage;

class SettingsDialog final : public QDialog {
public:
    SettingsDialog(ShortcutManager* shortcutManager,
                   const TimelineSettings& timelineSettings,
                   QWidget* parent = nullptr);

    TimelineSettings timelineSettings() const;
    // The "3D" page (Scene3DSettings); set before exec(), read after accept.
    void setScene3DSettings(const Scene3DSettings& settings);
    Scene3DSettings scene3DSettings() const;
    void showScene3DPage();

    // The "Memory" page, in the same way.
    void setMemorySettings(const MemorySettings& settings);
    MemorySettings memorySettings() const { return acceptedMemorySettings_; }
    // The "Saving" page: minutes until the autosave, 0 = off.
    void setAutosaveMinutes(int minutes);
    int autosaveMinutes() const;
    void showTimelinePage();
    void showShortcutPage();

private:
    void restoreDefaults();
    void save();

    enum Page { Timeline, Shortcuts, Scene3D, Memory, Saving };

    QTabWidget* tabs_ = nullptr;
    TimelineSettingsPage* timelinePage_ = nullptr;
    ShortcutSettingsPage* shortcutPage_ = nullptr;
    Scene3DSettingsPage* scene3dPage_ = nullptr;
    MemorySettingsPage* memoryPage_ = nullptr;
    SavingSettingsPage* savingPage_ = nullptr;
    MemorySettings acceptedMemorySettings_;
    Scene3DSettings acceptedScene3DSettings_;
    TimelineSettings acceptedTimelineSettings_;
};

// Human readable one-line summary, e.g. "1920 × 1080 · 10 bit · ACEScg".
QString timelineSettingsSummary(const TimelineSettings& settings);
