#pragma once

#include <QDialog>

class ControlSurfaces;
class QCheckBox;
class QComboBox;
class QLabel;

// Chooses the control surfaces: the MIDI connection of a Mackie Control and the
// Tangent Hub. A change counts at once.
class ControlSurfaceDialog final : public QDialog {
public:
    explicit ControlSurfaceDialog(ControlSurfaces& surfaces, QWidget* parent = nullptr);

private:
    void change();
    void refresh();

    ControlSurfaces& surfaces_;
    QComboBox* input_ = nullptr;
    QComboBox* output_ = nullptr;
    QCheckBox* tangent_ = nullptr;
    QLabel* state_ = nullptr;
};
