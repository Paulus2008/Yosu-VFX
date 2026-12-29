#pragma once

#include "backend/OpenFx/OfxLibrary.h"

#include <QDialog>

class QLabel;
class QPushButton;
class QTreeWidget;

// The OpenFX plugins of this computer: which there are, and why one cannot be used.
class OfxPluginsDialog final : public QDialog {
public:
    // `library` lives longer.
    explicit OfxPluginsDialog(OfxLibrary& library, QWidget* parent = nullptr);
    ~OfxPluginsDialog() override;

private:
    void refresh();

    OfxLibrary& library_;
    QTreeWidget* list_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* again_ = nullptr;
};
