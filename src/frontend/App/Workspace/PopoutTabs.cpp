#include "PopoutTabs.h"

#include <QCloseEvent>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

class PopoutTabs::Window final : public QWidget {
public:
    // A window that belongs to the program: it stays above it and closes with it.
    Window(PopoutTabs* tabs, QWidget* page, const QString& title) : QWidget(tabs, Qt::Window), tabs_(tabs), page_(page) {
        setWindowTitle(title);
        setObjectName(QStringLiteral("popoutWindow"));
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(page);
        page->show();
    }

protected:
    void closeEvent(QCloseEvent* event) override {
        event->ignore(); // it goes away with the page
        tabs_->bringBack(page_);
    }

private:
    PopoutTabs* tabs_;
    QWidget* page_;
};

PopoutTabs::PopoutTabs(QWidget* parent) : QTabWidget(parent), button_(new QToolButton(this)) {
    button_->setObjectName(QStringLiteral("popoutButton"));
    button_->setText(QString::fromUtf8("\xE2\x9D\x90"));
    button_->setToolTip(tr("Show this page in a window of its own; closing the window brings it back"));
    setCornerWidget(button_, Qt::TopRightCorner);
    connect(button_, &QToolButton::clicked, this, [this] { popOut(currentWidget()); });
}

PopoutTabs::~PopoutTabs() = default;

void PopoutTabs::addPage(QWidget* page, const QString& title) {
    pages_.push_back({page, title, nullptr});
    addTab(page, title);
    updateButton();
}

bool PopoutTabs::isPoppedOut(const QWidget* page) const {
    return std::any_of(pages_.begin(), pages_.end(), [page](const Page& each) { return each.widget == page && each.window; });
}

void PopoutTabs::popOut(QWidget* page) {
    const auto found = std::find_if(pages_.begin(), pages_.end(), [page](const Page& each) { return each.widget == page; });
    if (found == pages_.end() || found->window || count() < 2) {
        return;
    }
    const QSize size = page->size();
    removeTab(indexOf(page));
    found->window = new Window(this, page, found->title);
    found->window->resize(size.expandedTo(page->sizeHint()));
    found->window->show();
    updateButton();
}

void PopoutTabs::bringBack(QWidget* page) {
    const auto found = std::find_if(pages_.begin(), pages_.end(), [page](const Page& each) { return each.widget == page; });
    if (found == pages_.end() || !found->window) {
        return;
    }
    const auto place = std::count_if(pages_.begin(), found, [](const Page& each) { return !each.window; });
    insertTab(static_cast<int>(place), page, found->title);
    setCurrentWidget(page);
    found->window->hide();
    found->window->deleteLater(); // may be in its close event
    found->window = nullptr;
    updateButton();
}

void PopoutTabs::updateButton() {
    button_->setEnabled(count() > 1);
}
