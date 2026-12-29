#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Roto/RotoDocument.h"

#include <QWidget>

#include <functional>

class QComboBox;
class QLabel;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class ShapeProperties;
class StrokeProperties;

// Under the parameters of a Roto or RotoPaint node: its layers with their
// shapes or strokes (check boxes: seen, bound to the tracker) and what can be
// set on the selected one. With no stroke selected the values are the brush
// the next one is painted with. Changes are reported as edits of the document
// the owner holds; points are moved in the viewer.
class RotoPanel final : public QWidget {
public:
    using Edit = std::function<void(RotoDocument&, const RotoMotion&)>;
    struct Handlers {
        std::function<void(const Edit&)> edit;
        std::function<void()> selected; // another shape, point or stroke
    };

    explicit RotoPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }

    void setDocument(RotoContent content, const RotoDocument& document, std::int64_t frame);
    void setRange(std::int64_t first, std::int64_t count);
    // The selected shape or stroke; -1: none (strokes only).
    int item() const noexcept { return item_; }
    int point() const noexcept { return point_; }
    void select(int item, int point = 0);

    const RotoStroke& brush() const;
    void setBrushTool(RotoStroke::Tool tool);
    // A stroke painted in the viewer, onto the selected layer.
    void addStroke(RotoStroke stroke);

private:
    int count() const;
    bool strokes() const { return content_ == RotoContent::Strokes; }
    void rebuild();
    void refresh();
    void itemChanged(QTreeWidgetItem* entry, int column);
    void addShape(BezierShape shape);
    void removeSelected();
    void edit(const Edit& edit);
    // The same, and nothing jumps at this frame when it binds something.
    void editBound(const std::function<void(RotoDocument&)>& change);

    Handlers handlers_;
    RotoContent content_ = RotoContent::Shapes;
    RotoDocument document_;
    std::int64_t frame_ = 0;
    int layer_ = 0;
    bool onLayer_ = false; // the layer itself is selected in the tree
    int item_ = 0;
    int point_ = 0;
    QTreeWidget* tree_ = nullptr;
    QToolButton* addShape_ = nullptr;
    QToolButton* addPath_ = nullptr;
    QToolButton* remove_ = nullptr;
    QComboBox* layerOf_ = nullptr;
    QLabel* subject_ = nullptr;
    ShapeProperties* shape_ = nullptr;
    StrokeProperties* stroke_ = nullptr;
    QLabel* help_ = nullptr;
};
