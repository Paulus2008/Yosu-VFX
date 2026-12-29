#include "ViewerTools.h"

#include <QAction>
#include <QActionGroup>
#include <QHBoxLayout>
#include <QToolButton>

namespace {

using Target = ViewerTools::Target;
using Tool = ViewerTools::Tool;

} // namespace

ViewerTools::ViewerTools(QObject* parent) : QObject(parent), group_(new QActionGroup(this)) {
    const auto add = [this](Tool tool, const char* name, const QString& text, const QString& tip) {
        auto* action = new QAction(text, this);
        action->setObjectName(QLatin1String(name));
        action->setToolTip(tip);
        action->setCheckable(true);
        action->setData(static_cast<int>(tool));
        group_->addAction(action);
    };
    add(Tool::Edit, "viewerToolEdit", tr("Edit"), tr("Select and move what the node holds"));
    add(Tool::PickFocus, "viewerToolFocus", tr("Pick Focus"),
        tr("Click into the picture: the depth there becomes the Focal Plane Distance"));
    add(Tool::PickObject, "viewerToolObject", tr("Pick Object"),
        tr("Click an object to take it into the matte alone; Shift + click adds it or takes it out"));
    add(Tool::Paint, "viewerToolPaint", tr("Paint"), tr("Paint with the brush color"));
    add(Tool::Erase, "viewerToolErase", tr("Erase"), tr("Back to the picture as it comes in"));
    add(Tool::Clone, "viewerToolClone", tr("Clone"),
        tr("Paint with another place of the picture: Ctrl + click says where from"));
    add(Tool::Reveal, "viewerToolReveal", tr("Reveal"), tr("Paint with the same place of another frame or of Bg2"));
    group_->actions().constFirst()->setChecked(true);
    ripple_ = new QAction(tr("Ripple Edit"), this);
    ripple_->setObjectName(QStringLiteral("viewerRippleEdit"));
    ripple_->setCheckable(true);
    ripple_->setToolTip(tr("What is moved at this frame moves by the same amount at every key of the shape"));
    connect(group_, &QActionGroup::triggered, this, &ViewerTools::changed);
    connect(ripple_, &QAction::toggled, this, &ViewerTools::changed);
}

void ViewerTools::setTarget(Target target) {
    if (target == target_) {
        return;
    }
    target_ = target;
    setTool(target == Target::Strokes ? Tool::Paint : target == Target::Objects ? Tool::PickObject : Tool::Edit);
    showButtons();
}

Tool ViewerTools::tool() const { return static_cast<Tool>(group_->checkedAction()->data().toInt()); }

void ViewerTools::setTool(Tool tool) {
    const QList<QAction*> actions = group_->actions();
    for (QAction* action : actions) {
        if (action->data().toInt() == static_cast<int>(tool)) {
            action->setChecked(true);
        }
    }
}

bool ViewerTools::ripple() const { return ripple_->isChecked(); }

QWidget* ViewerTools::makeBar(QWidget* parent) {
    auto* bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("viewerTools"));
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    const auto add = [&](QAction* action, Target target) {
        auto* button = new QToolButton(bar);
        button->setDefaultAction(action);
        row->addWidget(button);
        buttons_.push_back({button, target});
    };
    const QList<QAction*> actions = group_->actions();
    for (QAction* action : actions) {
        const Tool tool = static_cast<Tool>(action->data().toInt());
        if (tool == Tool::Edit) {
            add(action, Target::Focus);
            add(action, Target::Objects);
        }
        add(action, tool == Tool::PickFocus ? Target::Focus : tool == Tool::PickObject ? Target::Objects : Target::Strokes);
    }
    add(ripple_, Target::Shapes);
    bars_.emplace_back(bar);
    showButtons();
    return bar;
}

void ViewerTools::showButtons() {
    for (const Button& entry : buttons_) {
        if (entry.button) {
            entry.button->setVisible(entry.target == target_);
        }
    }
    for (const QPointer<QWidget>& bar : bars_) {
        if (bar) {
            bar->setVisible(target_ != Target::None);
        }
    }
}
