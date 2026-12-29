#include "LeftPanel.h"

#include "SideRail.h"

#include <QHBoxLayout>
#include <QStackedWidget>

#include <utility>

LeftPanel::LeftPanel(QWidget* parent)
    : QWidget(parent), rail_(new SideRail(this)), pages_(new QStackedWidget(this)) {
    setObjectName(QStringLiteral("leftPanel"));
    rail_->setObjectName(QStringLiteral("leftPanelRail"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(rail_);
    layout->addWidget(pages_, 1);
    rail_->setHandler([this](int id) { showPage(static_cast<Page>(id)); });
}

void LeftPanel::addPage(Page page, const QString& icon, const QString& name, QWidget* content) {
    const bool first = pages_->count() == 0;
    content->setProperty("leftPanelPage", static_cast<int>(page));
    pages_->addWidget(content);
    names_.append({page, name});
    const QString id = page == Page::Media ? QStringLiteral("media") : QStringLiteral("effects");
    rail_->addEntry(static_cast<int>(page), icon, name, QStringLiteral("leftPanel_%1").arg(id));
    if (first) {
        current_ = page;
    }
}

void LeftPanel::showPage(Page page) {
    for (int index = 0; index < pages_->count(); ++index) {
        QWidget* content = pages_->widget(index);
        if (content->property("leftPanelPage").toInt() == static_cast<int>(page)) {
            pages_->setCurrentWidget(content);
            current_ = page;
            rail_->setCurrent(static_cast<int>(page));
            if (handler_) {
                handler_(page, pageName(page));
            }
            return;
        }
    }
}

QString LeftPanel::pageName(Page page) const {
    for (const auto& [id, name] : names_) {
        if (id == page) {
            return name;
        }
    }
    return {};
}

void LeftPanel::setPageHandler(PageHandler handler) {
    handler_ = std::move(handler);
}
