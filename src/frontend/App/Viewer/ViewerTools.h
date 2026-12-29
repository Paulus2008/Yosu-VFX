#pragma once

#include <QObject>
#include <QPointer>

#include <functional>
#include <vector>

class QAction;
class QActionGroup;
class QToolButton;

// The tools of the viewer toolbars. They belong to the selected node: focus
// picker for a ZDefocus, object picker for a Cryptomatte, Ripple Edit for a Roto, brushes for a RotoPaint. All
// viewports show the same ones.
class ViewerTools final : public QObject {
    Q_OBJECT
public:
    enum class Target { None, Focus, Objects, Shapes, Strokes };
    enum class Tool { Edit, PickFocus, PickObject, Paint, Erase, Clone, Reveal };

    explicit ViewerTools(QObject* parent = nullptr);

    // The kind of node that is edited. Another kind starts with its own tool.
    void setTarget(Target target);
    Tool tool() const;
    void setTool(Tool tool);
    bool paints() const { return target_ == Target::Strokes && tool() != Tool::Edit; }
    // Roto: edits move every key of a shape by the same amount.
    bool ripple() const;
    QAction* rippleAction() const noexcept { return ripple_; }
    // A bar with the tools of the target; hidden while it has none.
    QWidget* makeBar(QWidget* parent);

signals:
    void changed();

private:
    struct Button {
        QPointer<QToolButton> button;
        Target target;
    };
    void showButtons();

    QActionGroup* group_ = nullptr;
    QAction* ripple_ = nullptr;
    std::vector<Button> buttons_;
    std::vector<QPointer<QWidget>> bars_;
    Target target_ = Target::None;
};
