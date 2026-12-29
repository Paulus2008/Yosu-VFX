#pragma once

#include "backend/Effects/Stack/ParameterLinks.h"

#include <QDialog>

#include <utility>
#include <vector>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;

// Edits what drives one parameter: an expression (value, frame, time, width,
// height) and / or the function of a Math node. OK is only possible with a
// valid expression; "Remove" (and an empty link) lets the parameter go.
class ParameterLinkDialog final : public QDialog {
public:
    using MathNodes = std::vector<std::pair<int, QString>>; // id, name

    ParameterLinkDialog(const QString& parameter, const ParameterLink& link, const MathNodes& nodes,
                        QWidget* parent = nullptr);

    ParameterLink link() const;

private:
    void validate();

    ParameterLink link_;
    bool removed_ = false;
    QLineEdit* expression_ = nullptr;
    QComboBox* node_ = nullptr;
    QLabel* status_ = nullptr;
    QDialogButtonBox* buttons_ = nullptr;
};
