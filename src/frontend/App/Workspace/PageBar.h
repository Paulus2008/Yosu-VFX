#pragma once

#include "WorkspacePage.h"

#include <QWidget>

#include <functional>

class QButtonGroup;
class QToolButton;

// Bottom page bar: one icon button per WorkspacePage plus a small transport
// (play / stop / record), so playback works on pages without the timeline.
class PageBar final : public QWidget {
public:
    using PageHandler = std::function<void(WorkspacePage)>;
    using ActionHandler = std::function<void()>;

    explicit PageBar(QWidget* parent = nullptr);

    void setPageHandler(PageHandler handler);
    void setTransportHandlers(ActionHandler playPause, ActionHandler stop, ActionHandler record);
    // Selects a page without calling the page handler.
    void setCurrentPage(WorkspacePage page);
    WorkspacePage currentPage() const noexcept { return currentPage_; }
    void setPlaying(bool playing);
    void setRecording(bool recording);

private:
    QButtonGroup* pages_ = nullptr;
    QToolButton* playButton_ = nullptr;
    QToolButton* recordButton_ = nullptr;
    WorkspacePage currentPage_ = WorkspacePage::Edit;
    PageHandler pageHandler_;
    ActionHandler playPauseHandler_;
    ActionHandler stopHandler_;
    ActionHandler recordHandler_;
};
