#include "LookMenu.h"

#include "backend/Effects/Grading/GradeLooks.h"

#include <QAction>
#include <QClipboard>
#include <QGuiApplication>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>

#include <optional>
#include <utility>

namespace {

const QString GradeMimeType = QStringLiteral("application/x-yosu-color-grade");

// The grade on the clipboard: our own type, or the same JSON as text.
std::optional<ColorGrade> clipboardGrade() {
    const QMimeData* data = QGuiApplication::clipboard()->mimeData();
    if (!data) {
        return std::nullopt;
    }
    const QByteArray bytes =
        data->hasFormat(GradeMimeType) ? data->data(GradeMimeType) : data->text().toUtf8();
    const QJsonObject object = QJsonDocument::fromJson(bytes).object();
    if (!ColorGrade::isGrade(object)) {
        return std::nullopt;
    }
    return ColorGrade::fromJson(object);
}

} // namespace

LookMenu::LookMenu(CurrentGrade current, CurrentGrade shown, ApplyGrade apply, QWidget* parent, QString looksPath)
    : QToolButton(parent),
      current_(std::move(current)),
      shown_(std::move(shown)),
      apply_(std::move(apply)),
      looksPath_(looksPath.isEmpty() ? GradeLooks::defaultPath() : std::move(looksPath)) {
    setObjectName(QStringLiteral("colorLooks"));
    setText(tr("Look"));
    setToolTip(tr("Copy and paste the grade, save and apply looks"));
    setPopupMode(QToolButton::InstantPopup);
    setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("colorLooksMenu"));
    setMenu(menu);
    connect(menu, &QMenu::aboutToShow, this, [this] { rebuildMenu(); });
}

void LookMenu::copyGrade() {
    const QByteArray json = QJsonDocument(current_().toJson()).toJson(QJsonDocument::Compact);
    auto* data = new QMimeData;
    data->setData(GradeMimeType, json);
    data->setText(QString::fromUtf8(json));
    QGuiApplication::clipboard()->setMimeData(data);
}

bool LookMenu::pasteGrade() {
    const std::optional<ColorGrade> grade = clipboardGrade();
    if (!grade) {
        return false;
    }
    apply_(*grade);
    return true;
}

bool LookMenu::saveLook(const QString& name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }
    GradeLooks looks = GradeLooks::load(looksPath_);
    looks.insert(trimmed, shown_());
    return looks.save(looksPath_);
}

bool LookMenu::applyLook(const QString& name) {
    const GradeLooks looks = GradeLooks::load(looksPath_);
    const ColorGrade* grade = looks.find(name);
    if (!grade) {
        return false;
    }
    apply_(*grade);
    return true;
}

void LookMenu::removeLook(const QString& name) {
    GradeLooks looks = GradeLooks::load(looksPath_);
    looks.remove(name);
    looks.save(looksPath_);
}

bool LookMenu::clipboardHasGrade() {
    return clipboardGrade().has_value();
}

void LookMenu::askAndSaveLook() {
    bool accepted = false;
    const QString name = QInputDialog::getText(this, tr("Save Look"), tr("Name of the look:"),
                                               QLineEdit::Normal, QString(), &accepted);
    if (accepted) {
        saveLook(name);
    }
}

void LookMenu::rebuildMenu() {
    QMenu* menu = this->menu();
    menu->clear();
    QAction* copy = menu->addAction(tr("Copy Grade"), this, [this] { copyGrade(); });
    copy->setObjectName(QStringLiteral("colorCopyGrade"));
    QAction* paste = menu->addAction(tr("Paste Grade"), this, [this] { pasteGrade(); });
    paste->setObjectName(QStringLiteral("colorPasteGrade"));
    paste->setEnabled(clipboardHasGrade());
    menu->addSeparator();
    QAction* save = menu->addAction(tr("Save Look…"), this, [this] { askAndSaveLook(); });
    save->setObjectName(QStringLiteral("colorSaveLook"));

    const QStringList names = GradeLooks::load(looksPath_).names();
    if (names.isEmpty()) {
        menu->addAction(tr("No saved looks"))->setEnabled(false);
        return;
    }
    menu->addSection(tr("Apply Look"));
    for (const QString& name : names) {
        menu->addAction(name, this, [this, name] { applyLook(name); });
    }
    QMenu* remove = menu->addMenu(tr("Delete Look"));
    for (const QString& name : names) {
        remove->addAction(name, this, [this, name] { removeLook(name); });
    }
}
