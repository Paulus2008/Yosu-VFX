#pragma once

#include <QTabWidget>

#include <vector>

class QToolButton;

// Tabs whose pages can stand in windows of their own, on another screen for
// example. The button in the corner takes the page that is shown out; closing
// its window brings it back to its place. The last page stays.
class PopoutTabs final : public QTabWidget {
public:
    explicit PopoutTabs(QWidget* parent = nullptr);
    ~PopoutTabs() override;

    // Takes ownership.
    void addPage(QWidget* page, const QString& title);
    void popOut(QWidget* page);
    void bringBack(QWidget* page);
    bool isPoppedOut(const QWidget* page) const;

private:
    class Window;
    struct Page {
        QWidget* widget = nullptr;
        QString title;
        Window* window = nullptr; // null: in the tabs
    };
    void updateButton();

    std::vector<Page> pages_; // in the order of the tabs
    QToolButton* button_ = nullptr;
};
