#pragma once

#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Effects/Stack/NodeView.h"

#include <QWidget>

#include <functional>
#include <memory>

class ImageViewer;
class QFrame;
class QLabel;
class QToolButton;
class QPushButton;
class QStackedWidget;
class SceneViewport;
struct SceneRecipe;

// The second viewport of the Effects page (the Node Viewer): a node dragged
// out of the graph (EffectNodeGraph::NodeMimeType) or picked with "View in
// Node Viewer" is shown here: its picture (ImageViewer), or its scene (3D
// view), the node's tool UI on top (the owner sets the overlay on
// viewer()), and its state as info lines (nodeInfo). The first viewport
// keeps the render output (Simplified / Final). The widget only shows what
// it is given; the owner (MainWindow) decides what (viewNode) and composes
// the frames.
class NodeViewerPanel final : public QWidget {
public:
    explicit NodeViewerPanel(QWidget* parent = nullptr);

    // Called with the endpoint dropped onto the panel, or EffectStack::
    // Unconnected when the user clears it.
    void setNodeHandler(std::function<void(int)> handler);

    ImageViewer* viewer() const noexcept { return viewer_; }
    SceneViewport* scene() const noexcept { return scene_; }

    // What is shown: the title (node name), the content and the note
    // (NodeView), and the info lines. showPicture: the owner puts frames
    // into viewer(); showScene: the recipe in the 3D view.
    void showEmpty();
    void showPicture(const QString& title, const QString& note);
    void showScene(const QString& title, const QString& note, std::shared_ptr<const SceneRecipe> recipe, ScenePictures pictures);
    void showNothing(const QString& title, const QString& note);
    void setInfo(const std::vector<NodeInfoLine>& lines);
    // The info lines are optional (Info in the header, x on the lines):
    // the owner keeps the choice (handler) and restores it.
    void setInfoVisible(bool visible);
    bool infoVisible() const;
    void setInfoHandler(std::function<void(bool)> handler);

    // Tests.
    QString title() const;
    QString note() const;
    QString infoText() const;
    bool showsPicture() const;
    bool showsScene() const;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void setPage(QWidget* page);

    std::function<void(int)> nodeHandler_;
    std::function<void(bool)> infoHandler_;
    std::vector<NodeInfoLine> infoLines_;
    QString infoHtml_;
    bool infoVisible_ = true;
    QFrame* infoBox_ = nullptr;
    QToolButton* infoToggle_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* note_ = nullptr;
    QLabel* info_ = nullptr;
    QLabel* placeholder_ = nullptr;
    QWidget* placeholderPage_ = nullptr;
    QPushButton* clear_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    ImageViewer* viewer_ = nullptr;
    SceneViewport* scene_ = nullptr;
};
