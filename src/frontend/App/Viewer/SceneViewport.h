#pragma once

#include "FieldBrush.h"

#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Model/Camera3D.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/Gizmo.h"
#include "backend/Scene3D/Render/OrbitCamera.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Scene3D/Render/ViewportOverlay.h"

#include <QImage>
#include <QPoint>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

class QTimer;
struct SceneEvaluation;
struct SceneRecipe;
struct SceneRecipeNode;
class VulkanSceneRenderer;

// The viewer's simplified 3D view ("Simplified View"): the scene that
// arrives at Media Out (EffectStack::sceneAtOutput), seen through a free
// orbit camera, for working in space without paying the final render on
// every change.
//
// It reuses the 3D strand as it is: the recipe is evaluated through the
// shared SceneHost (same asset cache as the renders), the meshes are
// rasterised by VulkanSceneRenderer (shading by render type, grid and
// axes overlay) with the live pictures they wear (setDisplay()); the edges of
// cards, the scene cameras (frustums) and the lights are drawn on top. Nothing here feeds the 2D chain or
// the export. Renders only when the recipe, the camera or the size change.
//
// Cost per frame (the camera moves): no scene copy, no hierarchy walk. The
// view scene (the scene plus the orbit camera) and its world matrices are
// built once per evaluation; a frame sets the camera row, refills the
// reused SceneFrameData and submits it (VulkanSceneRenderer::beginPreview).
// While the GPU renders, the outlines and the gizmo are projected into a
// QPicture; then finishPreview() converts the picture (half -> 8-bit table,
// image reused). All Simplified Views share one renderer (pipelines, GPU
// mesh cache). While the mouse moves the view renders at half resolution;
// once it rests (160 ms, settle()) a sharp frame at the device pixel ratio
// is owed and drawn, also after a monitor change. Shading follows the
// render type (setShading): Primitive (view light only, one sample) or
// Final (render options, scene lights, multisampling; a scene without
// lights gets the headlight). P shows the PerfProbe timings.
//
// Gizmos: a click selects the object under the mouse (its graph node: a
// Mesh, Text, Camera, Light or Convert to 3D node), another one the Transform 3D
// or Merge 3D around it, and so on (Scene3D::placements); the node selected in
// the graph is selected here too. W / E / R switch translate / rotate / scale,
// Esc clears the selection. Dragging a
// handle edits that node's transform values through the edit handler
// (the parameter editor's keyframe rules), so the graph stays the truth.
// The drag itself is shown locally (the matrices of the nodes the
// placement holds); the graph gets one edit at the release, Esc
// cancels it. No graph compile, no evaluation and no key per mouse move.
//
// With a PaintField node selected the left button paints (FieldBrush); Alt + left orbits,
// Backspace takes the last stroke back.
//
// Mouse: left drag orbits (on a handle: edits), middle drag or Shift +
// left pans, right drag or the wheel dollies; F or a double click frames
// the whole scene.
class SceneViewport final : public QWidget {
public:
    // Edits (value index, value) of graph node `nodeId`; false = refused
    // (the drag stops).
    using EditHandler = std::function<bool(int nodeId, const std::vector<std::pair<int, float>>& edits)>;

    explicit SceneViewport(QWidget* parent = nullptr);
    ~SceneViewport() override;

    // The scene to show; null shows a hint. A recipe with a new content
    // hash is evaluated again. A scene that lands elsewhere or at another
    // scale than the framed one (first scene, another clip, an import) is
    // framed again; edits that keep it in place keep the user's camera.
    // Framing waits for the real widget size (the view may still be hidden).
    // The selection follows its graph node into the new scene.
    // `pictures`: of SceneRecipe::pictures; new ones alone only draw again.
    // The driver is back after a crash: draws again.
    void renewDevice();
    void setRecipe(std::shared_ptr<const SceneRecipe> recipe, ScenePictures pictures = {});
    void setOverlay(const ViewportOverlaySettings& settings);
    // Where the steps of simulations come from (SceneFrameSource::simulations());
    // draws again, so call it as well when a bake was made or deleted.
    void setSimulations(SimulationSource* simulations);
    void setEditHandler(EditHandler handler) { editHandler_ = std::move(handler); }
    void frameAll();
    // The brush of the selected PaintField node; null: none is.
    void setBrush(const std::optional<FieldBrush::Setup>& setup);
    void setBrushHandler(FieldBrush::Handler handler) { brush_.setHandler(std::move(handler)); }
    const FieldBrush& brush() const noexcept { return brush_; }

    // Selection by graph node id (-1 clears). False if the scene has no such
    // node: the selection stays, and a scene that brings it selects it.
    bool selectGraphNode(int nodeId);
    int selectedGraphNode() const noexcept { return selectedGraphNode_; }
    void setGizmoMode(GizmoMode mode);
    GizmoMode gizmoMode() const noexcept { return gizmoMode_; }
    // The view as the gizmos see it (widget pixels), for tests.
    GizmoView gizmoView() const;
    // The gizmo of the selection; false without one.
    bool selectedGizmo(GizmoFrame* frame) const;
    // Edits sent to the edit handler so far (one per finished drag).
    int gizmoEditCount() const noexcept { return editsSent_; }
    // Ends the interaction now: the next paint is sharp (the rest timer
    // calls it; tests use it instead of waiting).
    void settle();
    // The render type (ViewportModeBar): Primitive for Simplified, Final for
    // Final Render. Default Primitive.
    void setShading(Render3DOptions::Shading shading);
    Render3DOptions::Shading shading() const noexcept { return shading_; }
    void setDisplay(Render3DOptions::Display display);

    const OrbitCamera& camera() const noexcept { return camera_; }
    // Size of the last rendered picture (smaller while interacting).
    QSize renderSize() const { return image_.size(); }
    QString lastError() const { return error_; }
    // The scene as last evaluated (tests); null before the first recipe.
    std::shared_ptr<const SceneEvaluation> evaluation() const { return evaluation_; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    // F, W, E, R, Esc act here, before window shortcuts.
    bool event(QEvent* event) override;

private:
    enum class Drag { None, Orbit, Pan, Dolly, Gizmo, Paint };

    void invalidate();
    // A camera move: render coarse now, sharp when the mouse rests.
    void interact();
    // Frames the scene now, or at the first paint with a real size.
    void requestFrame();
    bool needsReframe() const;
    // The view scene and world matrices of the current evaluation.
    void rebuildTables();
    // Records and submits the frame (false: nothing to finish).
    bool beginRender();
    void finishRender();
    QSize renderTargetSize(bool coarse) const;
    void applyDragPreview();
    void endGizmoDrag(bool commit);
    void drawStatistics(QPainter& painter) const;
    bool ensureRenderer();
    float slopeTop() const;
    void drawOutlines(QPainter& painter, const GizmoView& view) const;
    void drawGizmo(QPainter& painter, const GizmoView& view) const;
    // The selection in the evaluated scene and its recipe row; null if none.
    const ScenePlacement* selectedPlacement() const;
    const SceneRecipeNode* rowOf(const ScenePlacement& placement) const;
    // Its transform block (what a running drag shows); empty if none.
    std::vector<float> selectedValues() const;
    std::int32_t placementOfGraphNode(int nodeId) const;
    void pickAt(const QPointF& position);
    FieldBrush::World brushWorld() const;

    std::shared_ptr<const SceneRecipe> recipe_;
    std::shared_ptr<const SceneEvaluation> evaluation_;
    std::uint64_t evaluatedHash_ = 0;
    std::uint64_t evaluatedMoment_ = 0;
    ScenePictures pictures_;
    SimulationSource* simulations_ = nullptr;
    std::vector<RigidFrameHandle> bodies_; // shown last, by simulation of the scene
    std::vector<std::shared_ptr<const SimulationRecipe>> pushed_; // those that push their bodies, as shown with bodies_
    std::vector<SimulationMeshesHandle> meshes_;
    bool awaitsBodies_ = false;            // looks again soon
    // Built once per evaluation: the scene's world matrices; the scene with
    // the orbit camera appended (its last row) and its world matrices.
    std::vector<Mat4> sceneWorld_;
    Scene3D viewScene_;
    std::vector<Mat4> viewWorld_;
    SceneFrameData frame_; // reused: no allocation per frame
    bool framed_ = false;
    bool framePending_ = false;
    // The bounds last framed (centre, radius): a new scene far from them or
    // of another size is framed again.
    Vec3 framedCentre_{};
    float framedRadius_ = 0.0F;
    OrbitCamera camera_;
    CameraOptics optics_;
    ViewportOverlaySettings overlay_;
    std::shared_ptr<VulkanSceneRenderer> renderer_;
    bool rendererFailed_ = false;
    QImage image_;
    bool dirty_ = true;
    bool interactive_ = false;
    bool renderedCoarse_ = false; // the shown frame is an interaction frame
    bool showStatistics_ = false;
    Render3DOptions::Shading shading_ = Render3DOptions::Shading::Primitive;
    Render3DOptions::Display display_ = Render3DOptions::Display::Textured;
    QTimer* settle_ = nullptr;
    int renders_ = 0;
    QString error_;
    Drag drag_ = Drag::None;
    QPoint lastPosition_;
    QPoint pressPosition_;

    FieldBrush brush_;
    EditHandler editHandler_;
    GizmoMode gizmoMode_ = GizmoMode::Translate;
    int selectedGraphNode_ = -1;
    int awaitedGraphNode_ = -1;
    std::int32_t selected_ = -1; // row of Scene3D::placements
    GizmoHandle hover_ = GizmoHandle::None;
    GizmoDrag gizmoDrag_;
    std::vector<float> dragValues_; // what the running drag shows
    int editsSent_ = 0;
};
