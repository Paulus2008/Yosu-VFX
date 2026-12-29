#include "PageBar.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QIcon>
#include <QToolButton>

#include <utility>

namespace {

QToolButton* iconButton(QWidget* parent, const QString& icon, const QString& text) {
    auto* button = new QToolButton(parent);
    button->setIcon(QIcon(icon));
    button->setIconSize(QSize(20, 20));
    button->setText(text);
    button->setToolTip(text);
    button->setAutoRaise(true);
    return button;
}

} // namespace

PageBar::PageBar(QWidget* parent)
    : QWidget(parent), pages_(new QButtonGroup(this)) {
    setObjectName(QStringLiteral("pageBar"));
    setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 2, 8, 2);
    layout->setSpacing(4);

    // Transport on the left, pages centred (like the page bar of an editor).
    playButton_ = iconButton(this, QStringLiteral(":/workspace/play.svg"), tr("Play / Pause"));
    playButton_->setObjectName(QStringLiteral("pageBarPlay"));
    playButton_->setCheckable(true);
    QToolButton* stopButton =
        iconButton(this, QStringLiteral(":/workspace/stop.svg"), tr("Stop"));
    stopButton->setObjectName(QStringLiteral("pageBarStop"));
    connect(playButton_, &QToolButton::clicked, this, [this] {
        if (playPauseHandler_) {
            playPauseHandler_();
        }
    });
    connect(stopButton, &QToolButton::clicked, this, [this] {
        if (stopHandler_) {
            stopHandler_();
        }
    });
    recordButton_ = iconButton(this, QStringLiteral(":/workspace/record.svg"), tr("Record onto the armed track (Shift+R)"));
    recordButton_->setObjectName(QStringLiteral("pageBarRecord"));
    recordButton_->setCheckable(true);
    connect(recordButton_, &QToolButton::clicked, this, [this] {
        recordButton_->setChecked(!recordButton_->isChecked()); // shows what is, not what was clicked
        if (recordHandler_) {
            recordHandler_();
        }
    });
    layout->addWidget(playButton_);
    layout->addWidget(stopButton);
    layout->addWidget(recordButton_);
    layout->addStretch(1);

    pages_->setExclusive(true);
    for (const WorkspacePage page : workspacePages) {
        QToolButton* button = iconButton(this, workspacePageIcon(page), workspacePageName(page));
        button->setObjectName(QStringLiteral("page_%1").arg(workspacePageId(page)));
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setCheckable(true);
        button->setChecked(page == currentPage_);
        pages_->addButton(button, static_cast<int>(page));
        layout->addWidget(button);
    }
    connect(pages_, &QButtonGroup::idClicked, this, [this](int id) {
        const auto page = static_cast<WorkspacePage>(id);
        if (page == currentPage_) {
            return;
        }
        currentPage_ = page;
        if (pageHandler_) {
            pageHandler_(page);
        }
    });
    layout->addStretch(1);
    // Balances the transport so the pages stay centred.
    layout->addSpacing(playButton_->sizeHint().width() + stopButton->sizeHint().width() + recordButton_->sizeHint().width() +
                       2 * layout->spacing());
}

void PageBar::setPageHandler(PageHandler handler) {
    pageHandler_ = std::move(handler);
}

void PageBar::setTransportHandlers(ActionHandler playPause, ActionHandler stop, ActionHandler record) {
    playPauseHandler_ = std::move(playPause);
    stopHandler_ = std::move(stop);
    recordHandler_ = std::move(record);
}

void PageBar::setCurrentPage(WorkspacePage page) {
    currentPage_ = page;
    if (QAbstractButton* button = pages_->button(static_cast<int>(page))) {
        button->setChecked(true);
    }
}

void PageBar::setPlaying(bool playing) {
    playButton_->setChecked(playing);
}

void PageBar::setRecording(bool recording) {
    recordButton_->setChecked(recording);
}
