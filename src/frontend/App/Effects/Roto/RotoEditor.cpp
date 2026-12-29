#include "RotoEditor.h"

#include "App/Effects/EffectsPanel.h"
#include "App/Viewer/BezierOverlay.h"
#include "App/Viewer/PaintOverlay.h"
#include "App/Viewer/ViewerTools.h"
#include "RotoPanel.h"

namespace {

RotoStroke::Tool brushOf(ViewerTools::Tool tool) {
    switch (tool) {
    case ViewerTools::Tool::Erase: return RotoStroke::Tool::Erase;
    case ViewerTools::Tool::Clone: return RotoStroke::Tool::Clone;
    case ViewerTools::Tool::Reveal: return RotoStroke::Tool::Reveal;
    default: return RotoStroke::Tool::Paint;
    }
}

} // namespace

RotoEditor::RotoEditor(EffectsPanel& panel, ViewerTools& tools) : panel_(panel), tools_(tools) {}

std::shared_ptr<ViewerOverlay> RotoEditor::overlayFor(int index) {
    const EffectInstance& node = panel_.stack().instances()[static_cast<std::size_t>(index)];
    const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
    const RotoContent content = effect && node.enabled ? effect->rotoContent() : RotoContent::None;
    if (node_ != node.nodeId || content == RotoContent::None) {
        reset();
        node_ = node.nodeId;
    }
    return content == RotoContent::Shapes ? shapes(index) : content == RotoContent::Strokes ? strokes(index) : nullptr;
}

void RotoEditor::reset() {
    bezier_.reset();
    paint_.reset();
    brushTool_.reset();
    node_ = 0;
}

std::shared_ptr<ViewerOverlay> RotoEditor::shapes(int index) {
    BezierPath path = panel_.rotoDocument(index)->shown(panel_.time(), panel_.rotoMotion(index));
    if (bezier_) {
        bezier_->setPath(std::move(path));
    } else {
        bezier_ = std::make_shared<BezierOverlay>(std::move(path));
        bezier_->setEditHandler([this](const ShapeEdit& edit) {
            panel_.editRoto(panel_.selectedIndex(), [&](RotoDocument& document, const RotoMotion& motion) {
                document.apply(edit, panel_.time(), motion, tools_.ripple() ? RotoShape::Edit::Ripple : RotoShape::Edit::Key);
            });
        });
        bezier_->setSelectionHandler([this](int shape, int point) { panel_.roto()->select(shape, point); });
    }
    bezier_->select(panel_.roto()->item(), panel_.roto()->point());
    return bezier_;
}

std::shared_ptr<ViewerOverlay> RotoEditor::strokes(int index) {
    if (!paint_) {
        const auto edit = [this](auto&& change) {
            panel_.editRoto(panel_.selectedIndex(), [&](RotoDocument& document, const RotoMotion& motion) { change(document, motion); });
        };
        PaintOverlay::Handlers handlers;
        handlers.painted = [this](const RotoStroke& stroke) { panel_.roto()->addStroke(stroke); };
        handlers.selected = [this](int stroke) { panel_.roto()->select(stroke); };
        handlers.moved = [edit](int stroke, const QPointF& delta) {
            edit([&](RotoDocument& document, const RotoMotion& motion) {
                document.moveShown(static_cast<std::size_t>(stroke), static_cast<float>(delta.x()), static_cast<float>(delta.y()), motion);
            });
        };
        handlers.sourceMoved = [edit](int stroke, const QPointF& source) {
            edit([&](RotoDocument& document, const RotoMotion& motion) {
                document.setShownSource(static_cast<std::size_t>(stroke), {static_cast<float>(source.x()), static_cast<float>(source.y())}, motion);
            });
        };
        paint_ = std::make_shared<PaintOverlay>(std::move(handlers));
    }
    if (tools_.paints() && brushTool_ != brushOf(tools_.tool())) { // another tool was chosen
        brushTool_ = brushOf(tools_.tool());
        panel_.roto()->setBrushTool(*brushTool_);
    }
    const std::shared_ptr<const RotoDocument> document = panel_.rotoDocument(index);
    const RotoMotion motion = panel_.rotoMotion(index);
    std::vector<RotoStroke> shown;
    for (std::size_t i = 0; i < document->strokes.size(); ++i) {
        shown.push_back(document->shownStroke(i, motion));
        const auto layer = static_cast<std::size_t>(shown.back().layer);
        shown.back().visible = shown.back().isShownAt(panel_.time()) && layer < document->layers.size() && document->layers[layer].visible;
    }
    paint_->setStrokes(std::move(shown), panel_.roto()->item());
    RotoStroke brush = panel_.roto()->brush();
    brush.tool = brushTool_.value_or(brush.tool);
    paint_->setBrush(brush, tools_.paints());
    return paint_;
}
