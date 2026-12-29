#pragma once

#include "backend/ImageIO/Cryptomatte.h"

#include <QWidget>

#include <functional>

class QComboBox;
class QLineEdit;
class QListWidget;
class QToolButton;

// Under the parameters of a Cryptomatte node: the set of the file and the chosen
// objects, kept as the text of the node.
class CryptomattePanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const QString& selection)>;

    explicit CryptomattePanel(QWidget* parent = nullptr);

    // `layers`: of the footage.
    void setNode(const QString& selection, const QStringList& layers);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }

private:
    void changed();
    void showObjects();

    Cryptomatte::Selection selection_;
    QComboBox* set_ = nullptr;
    QListWidget* objects_ = nullptr;
    QLineEdit* name_ = nullptr;
    QToolButton* remove_ = nullptr;
    QToolButton* clear_ = nullptr;
    ChangedHandler changedHandler_;
};
