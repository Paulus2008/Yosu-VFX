#pragma once

#include <QStringList>
#include <QWidget>

#include <functional>

class QTabBar;

// The timelines of the project as tabs above the timeline. It only shows and
// asks: the TimelineBook has them, the handlers change it. The arguments are
// places in the row.
class TimelineTabs final : public QWidget {
public:
    struct Handlers {
        std::function<void(int)> open;
        std::function<void()> add;
        std::function<void(int)> duplicate;
        std::function<void(int, const QString&)> rename;
        std::function<void(int)> remove;
        std::function<void(int from, int to)> move;
    };

    explicit TimelineTabs(Handlers handlers, QWidget* parent = nullptr);

    void show(const QStringList& names, int open);

private:
    void openMenu(const QPoint& position);
    void askName(int index);

    Handlers handlers_;
    QTabBar* tabs_ = nullptr;
};
