#include "SideRail.h"

#include <QButtonGroup>
#include <QIcon>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

SideRail::SideRail(QWidget* parent)
    : QWidget(parent), buttons_(new QButtonGroup(this)), layout_(new QVBoxLayout(this)) {
    setAttribute(Qt::WA_StyledBackground);
    // Property selector: the rail has no Q_OBJECT, so a class selector would not match.
    setProperty("sideRail", true);
    setStyleSheet(QStringLiteral(
        "QWidget[sideRail=\"true\"] { background-color: #25272b; border-right: 1px solid #3a3d43; }"));
    layout_->setContentsMargins(3, 4, 3, 4);
    layout_->setSpacing(4);
    layout_->addStretch(1);
    buttons_->setExclusive(true);
    connect(buttons_, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == current_) {
            return;
        }
        current_ = id;
        if (handler_) {
            handler_(id);
        }
    });
}

void SideRail::addEntry(int id, const QString& icon, const QString& name,
                        const QString& objectName) {
    auto* button = new QToolButton(this);
    button->setObjectName(objectName);
    button->setIcon(QIcon(icon));
    button->setIconSize(QSize(22, 22));
    button->setText(name);
    button->setToolTip(name);
    button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    button->setAutoRaise(true);
    button->setCheckable(true);
    // All entries as wide as the widest name.
    button->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    QFont font = button->font();
    font.setPointSizeF(font.pointSizeF() * 0.85);
    button->setFont(font);
    buttons_->addButton(button, id);
    layout_->insertWidget(layout_->count() - 1, button); // above the stretch
    if (current_ < 0) {
        current_ = id;
        button->setChecked(true);
    }
}

void SideRail::setHandler(Handler handler) {
    handler_ = std::move(handler);
}

void SideRail::setCurrent(int id) {
    if (QAbstractButton* button = buttons_->button(id)) {
        current_ = id;
        button->setChecked(true);
    }
}
