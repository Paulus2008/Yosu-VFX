#include "CinemaMode.h"

#include <QApplication>
#include <QDockWidget>
#include <QEvent>
#include <QMainWindow>
#include <QMenuBar>
#include <QSplitter>
#include <QStatusBar>
#include <QToolBar>
#include <QWindow>

#include <utility>

CinemaMode::CinemaMode(QMainWindow* window) : QObject(window), window_(window) {}

void CinemaMode::hide(QWidget* widget) {
    if (widget && widget->isVisible()) {
        hidden_.append(widget);
        widget->hide();
    }
}

void CinemaMode::begin(QWidget* viewer, std::function<void()> ended) {
    if (on_) {
        return;
    }
    on_ = true;
    ended_ = std::move(ended);
    state_ = window_->saveState();
    for (QDockWidget* dock : window_->findChildren<QDockWidget*>()) {
        if (!dock->isFloating()) {
            hide(dock);
        }
    }
    for (QToolBar* bar : window_->findChildren<QToolBar*>()) {
        hide(bar);
    }
    hide(window_->menuBar());
    hide(window_->statusBar());
    // Beside the picture and around it.
    for (QWidget* inner = viewer; inner && inner != window_->centralWidget(); inner = inner->parentWidget()) {
        for (QObject* child : inner->parentWidget()->children()) {
            auto* const beside = qobject_cast<QWidget*>(child);
            if (beside && beside != inner && !beside->isWindow() && !qobject_cast<QSplitterHandle*>(child)) {
                hide(beside);
            }
        }
    }
    qApp->installEventFilter(this);
}

void CinemaMode::end() {
    if (!on_) {
        return;
    }
    on_ = false;
    qApp->removeEventFilter(this);
    for (const QPointer<QWidget>& widget : std::exchange(hidden_, {})) {
        if (widget) {
            widget->show();
        }
    }
    window_->restoreState(state_);
    if (const std::function<void()> ended = std::exchange(ended_, {})) {
        ended();
    }
}

bool CinemaMode::eventFilter(QObject* watched, QEvent* event) {
    const QEvent::Type type = event->type();
    if (type != QEvent::KeyPress && type != QEvent::ShortcutOverride && type != QEvent::MouseButtonPress) {
        return false;
    }
    // The picture is a window of its own in this one; dialogs keep their keys.
    const auto* const widget = qobject_cast<QWidget*>(watched);
    const auto* const window = qobject_cast<QWindow*>(watched);
    const QWindow* const own = window_->windowHandle();
    const bool here = widget ? widget->window() == window_ : window && (window == own || window->parent() == own || own == nullptr);
    if (!here) {
        return false;
    }
    if (type == QEvent::ShortcutOverride) { // the key itself follows
        event->accept();
        return true;
    }
    end();
    return true;
}
