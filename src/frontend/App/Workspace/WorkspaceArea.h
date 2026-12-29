#pragma once

#include "WorkspacePage.h"

#include <QMap>
#include <QWidget>

class QStackedWidget;

// The bottom area: holds the widget of every page and shows one at a time.
class WorkspaceArea final : public QWidget {
public:
    explicit WorkspaceArea(QWidget* parent = nullptr);

    // Takes ownership of `widget`.
    void setPageWidget(WorkspacePage page, QWidget* widget);
    void showPage(WorkspacePage page);
    WorkspacePage currentPage() const noexcept { return currentPage_; }

private:
    QStackedWidget* stack_ = nullptr;
    QMap<WorkspacePage, QWidget*> widgets_;
    WorkspacePage currentPage_ = WorkspacePage::Edit;
};
