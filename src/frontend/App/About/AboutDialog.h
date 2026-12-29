#pragma once

#include <QDialog>

// Help > About & Licenses: name and version, the notices for every library in the package
// with the texts behind their links, and the terms of use.
class AboutDialog final : public QDialog {
    Q_OBJECT

public:
    explicit AboutDialog(QWidget* parent = nullptr);
};
