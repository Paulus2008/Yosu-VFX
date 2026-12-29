#pragma once

#include <QWidget>

#include <functional>

class QStackedWidget;
class SideRail;

// Content of the left dock: a SideRail menu with one page per entry
// (Media bin, Effects). Choosing an entry shows its page; the owner learns
// the page name (e.g. for the dock title).
class LeftPanel final : public QWidget {
public:
    enum class Page { Media, Effects };
    using PageHandler = std::function<void(Page, const QString& name)>;

    explicit LeftPanel(QWidget* parent = nullptr);

    void addPage(Page page, const QString& icon, const QString& name, QWidget* content);
    void showPage(Page page);
    Page currentPage() const noexcept { return current_; }
    QString pageName(Page page) const;
    void setPageHandler(PageHandler handler);

private:
    SideRail* rail_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    QList<QPair<Page, QString>> names_;
    Page current_ = Page::Media;
    PageHandler handler_;
};
