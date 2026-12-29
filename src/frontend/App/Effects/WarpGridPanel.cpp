#include "WarpGridPanel.h"

#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>

WarpGridPanel::WarpGridPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("warpGridPanel"));
    edited_ = new QComboBox(this);
    edited_->setObjectName(QStringLiteral("warpGridEdited"));
    edited_->addItems({tr("Destination grid"), tr("Source grid")});
    edited_->setToolTip(tr("The source grid lies on the picture as it is; the destination grid is where it is pulled to."));
    const auto button = [this](const char* name, const QString& text, const QString& tip, std::function<void()> Handlers::*member) {
        auto* result = new QPushButton(text, this);
        result->setObjectName(QLatin1String(name));
        result->setToolTip(tip);
        connect(result, &QPushButton::clicked, this, [this, member] {
            if (handlers_.*member) {
                (handlers_.*member)();
            }
        });
        return result;
    };
    key_ = button("warpGridKey", tr("Set Key"), tr("Set or delete a key of the destination grid at this frame"), &Handlers::toggleKey);
    auto* smooth = button("warpGridSmooth", tr("Smooth"), tr("Turn the handles so that the curves run smoothly through all points"),
                          &Handlers::smooth);
    auto* reset = button("warpGridReset", tr("Reset"), tr("Put the edited grid back: the destination onto the source, the source to a regular grid"),
                         &Handlers::reset);
    auto* help = new QLabel(tr("Viewer: drag points and handles, Shift + click selects several points."), this);
    help->setWordWrap(true);
    help->setStyleSheet(QStringLiteral("color: #9aa3ad;"));

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(4, 4, 4, 4);
    grid->addWidget(edited_, 0, 0, 1, 3);
    grid->addWidget(key_, 1, 0);
    grid->addWidget(smooth, 1, 1);
    grid->addWidget(reset, 1, 2);
    grid->addWidget(help, 2, 0, 1, 3);
    connect(edited_, &QComboBox::currentIndexChanged, this, [this] {
        if (handlers_.editedChanged) {
            handlers_.editedChanged();
        }
    });
}

WarpGridPanel::Edited WarpGridPanel::edited() const {
    return edited_->currentIndex() == 1 ? Edited::Source : Edited::Destination;
}

void WarpGridPanel::setKeys(bool here, bool any) {
    key_->setText(here ? tr("◆ Delete Key") : any ? tr("◇ Set Key") : tr("Set Key"));
}
