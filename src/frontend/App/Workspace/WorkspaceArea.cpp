#include "WorkspaceArea.h"

#include <QStackedWidget>
#include <QVBoxLayout>

WorkspaceArea::WorkspaceArea(QWidget* parent)
    : QWidget(parent), stack_(new QStackedWidget(this)) {
    setObjectName(QStringLiteral("workspaceArea"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(stack_);
}

void WorkspaceArea::setPageWidget(WorkspacePage page, QWidget* widget) {
    if (QWidget* old = widgets_.value(page)) {
        stack_->removeWidget(old);
        old->deleteLater();
    }
    widget->setObjectName(widget->objectName().isEmpty()
                              ? QStringLiteral("%1Page").arg(workspacePageId(page))
                              : widget->objectName());
    widgets_.insert(page, widget);
    stack_->addWidget(widget);
    if (page == currentPage_) {
        stack_->setCurrentWidget(widget);
    }
}

void WorkspaceArea::showPage(WorkspacePage page) {
    currentPage_ = page;
    if (QWidget* widget = widgets_.value(page)) {
        stack_->setCurrentWidget(widget);
    }
}
