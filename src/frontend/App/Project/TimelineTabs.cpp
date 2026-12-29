#include "TimelineTabs.h"

#include <QHBoxLayout>
#include <QInputDialog>
#include <QMenu>
#include <QSignalBlocker>
#include <QTabBar>
#include <QToolButton>

TimelineTabs::TimelineTabs(Handlers handlers, QWidget* parent)
    : QWidget(parent), handlers_(std::move(handlers)), tabs_(new QTabBar(this)) {
    setObjectName(QStringLiteral("timelineTabs"));
    tabs_->setObjectName(QStringLiteral("timelineTabBar"));
    tabs_->setDrawBase(false);
    tabs_->setExpanding(false);
    tabs_->setMovable(true);
    tabs_->setElideMode(Qt::ElideNone);
    tabs_->setUsesScrollButtons(true);
    tabs_->setFocusPolicy(Qt::NoFocus); // the keys stay with the timeline
    tabs_->setContextMenuPolicy(Qt::CustomContextMenu);
    tabs_->setToolTip(tr("Timelines of the project. Double-click: rename; right-click: duplicate or delete."));
    auto* add = new QToolButton(this);
    add->setObjectName(QStringLiteral("timelineAdd"));
    add->setText(QStringLiteral("+"));
    add->setToolTip(tr("New timeline"));
    add->setFocusPolicy(Qt::NoFocus);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(tabs_, 1);
    layout->addWidget(add);

    connect(tabs_, &QTabBar::currentChanged, this, [this](int index) { handlers_.open(index); });
    connect(tabs_, &QTabBar::tabMoved, this, [this](int from, int to) { handlers_.move(from, to); });
    connect(tabs_, &QTabBar::tabBarDoubleClicked, this, [this](int index) {
        if (index >= 0) {
            askName(index);
        }
    });
    connect(tabs_, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) { openMenu(position); });
    connect(add, &QToolButton::clicked, this, [this] { handlers_.add(); });
}

void TimelineTabs::show(const QStringList& names, int open) {
    const QSignalBlocker blocker(tabs_);
    while (tabs_->count() > names.size()) {
        tabs_->removeTab(tabs_->count() - 1);
    }
    for (int index = 0; index < names.size(); ++index) {
        // A name may contain '&', which would mark a key.
        const QString text = QString(names[index]).replace(QLatin1Char('&'), QStringLiteral("&&"));
        if (index >= tabs_->count()) {
            tabs_->addTab(text);
        } else if (tabs_->tabText(index) != text) {
            tabs_->setTabText(index, text);
        }
    }
    tabs_->setCurrentIndex(open);
}

void TimelineTabs::openMenu(const QPoint& position) {
    const int index = tabs_->tabAt(position);
    QMenu menu(this);
    menu.addAction(tr("New Timeline"), this, [this] { handlers_.add(); });
    if (index >= 0) {
        menu.addAction(tr("Duplicate"), this, [this, index] { handlers_.duplicate(index); });
        menu.addAction(tr("Rename..."), this, [this, index] { askName(index); });
        menu.addSeparator();
        menu.addAction(tr("Delete..."), this, [this, index] { handlers_.remove(index); })->setEnabled(tabs_->count() > 1);
    }
    menu.exec(tabs_->mapToGlobal(position));
}

void TimelineTabs::askName(int index) {
    bool accepted = false;
    const QString name = QInputDialog::getText(this, tr("Rename Timeline"), tr("Name:"), QLineEdit::Normal,
                                               tabs_->tabText(index).replace(QStringLiteral("&&"), QStringLiteral("&")), &accepted);
    if (accepted) {
        handlers_.rename(index, name);
    }
}
