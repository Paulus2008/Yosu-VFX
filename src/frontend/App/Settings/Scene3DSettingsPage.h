#pragma once

#include "Scene3DSettings.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;

// Settings page "3D": import convention (up axis, handedness, unit), the
// default camera, viewer overlays and render precision / cache size.
// Data in (setSettings), data out (settings); no knowledge of the window.
class Scene3DSettingsPage final : public QWidget {
public:
    explicit Scene3DSettingsPage(const Scene3DSettings& settings, QWidget* parent = nullptr);

    Scene3DSettings settings() const;
    void setSettings(const Scene3DSettings& settings);
    void restoreDefaults();

private:
    QComboBox* upAxis_ = nullptr;
    QComboBox* handedness_ = nullptr;
    QComboBox* unit_ = nullptr;
    QCheckBox* overrideConvention_ = nullptr;
    QCheckBox* computeNormals_ = nullptr;
    QDoubleSpinBox* focalLength_ = nullptr;
    QDoubleSpinBox* filmbackWidth_ = nullptr;
    QDoubleSpinBox* filmbackHeight_ = nullptr;
    QDoubleSpinBox* nearClip_ = nullptr;
    QDoubleSpinBox* farClip_ = nullptr;
    QCheckBox* overlays_ = nullptr;
    QCheckBox* grid_ = nullptr;
    QCheckBox* axes_ = nullptr;
    QComboBox* precision_ = nullptr;
    Scene3DSettings controls() const;

    Scene3DSettings base_;  // keeps the values the page does not show
    Scene3DSettings shown_; // controls() of base_: rounded to what fits a field
};
