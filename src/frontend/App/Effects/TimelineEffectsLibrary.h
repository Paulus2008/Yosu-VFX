#pragma once

#include <QWidget>

#include <functional>

class QListWidget;
class QStackedWidget;
class SideRail;

// Effects page of the left panel: a side menu (vector icons) chooses the
// subcategory (Transition, Template, Title, Composition), each with its own
// clean list. Transition holds the fades and transitions; they are dragged
// onto the edges of timeline clips (TimelineEffectMimeType,
// TimelineEffectRules). Template and Title hold the StackTemplates, the former
// under a heading per group: dragged onto a video track one becomes a composition
// clip with its stack, dragged into the node graph its nodes are added there
// (TimelineTemplateMimeType). Composition holds the
// "Composition" tool: dragged onto a video track it becomes a composition
// clip (TimelineCompositionMimeType, an empty node graph into Media Out over a
// transparent picture); a double click or Enter opens the compositing
// workspace (CompositionWindow, ToolComposition) for the clip at the
// playhead.
class TimelineEffectsLibrary final : public QWidget {
public:
    enum class Category { Transition, Template, Title, Composition };
    using OpenHandler = std::function<void(const QString& toolId)>;

    explicit TimelineEffectsLibrary(QWidget* parent = nullptr);

    void showCategory(Category category);
    Category category() const noexcept { return category_; }
    // Entries of `category`, without headings.
    int entryCount(Category category) const;
    // The list of `category` (a drag source).
    QListWidget* listOf(Category category) const;
    // Called when a tool of the Composition category is opened.
    void setOpenHandler(OpenHandler handler);
    // Opens the tool `toolId` as if it was double-clicked (tests, menus).
    void openTool(const QString& toolId);

    static constexpr const char* ToolComposition = "tool.composition";

private:
    SideRail* rail_ = nullptr;
    QStackedWidget* lists_ = nullptr;
    Category category_ = Category::Transition;
    OpenHandler openHandler_;
};
