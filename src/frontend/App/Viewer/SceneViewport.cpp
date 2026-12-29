#include "SceneViewport.h"

#include "backend/RenderCore/Device/DriverGuard.h"

#include "backend/Simulation/SimulationRecipe.h"

#include "backend/Profiling/PerfProbe.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Scene3D/VulkanSceneRenderer.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPicture>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// Largest render width: the simplified view stays cheap on big screens.
constexpr int MaximumRenderWidth = 1600;
constexpr std::array<float, 4> Background{0.10F, 0.105F, 0.115F, 1.0F};
// Interaction renders at 1 / CoarseFactor of the size, sharp after this rest.
constexpr int CoarseFactor = 2;
constexpr int SettleMilliseconds = 160;
// A press that moves less than this is a click (selects).
constexpr int ClickPixels = 4;
constexpr float Pi = 3.14159265358979323846F;

const QColor AxisColors[3] = {QColor(232, 72, 72), QColor(96, 204, 96), QColor(84, 136, 244)};
const QColor ActiveColor(250, 220, 80);

// One renderer for all Simplified Views: one set of pipelines and one GPU
// mesh cache (meshes are shared by every view and every frame). The view
// whose overlay is uploaded is remembered, so switching views re-uploads.
std::weak_ptr<VulkanSceneRenderer>& sharedRenderer() {
    static std::weak_ptr<VulkanSceneRenderer> renderer;
    return renderer;
}
const SceneViewport* overlayOwner = nullptr;
// Of the renderer before the driver crashed, for the next one.
std::shared_ptr<SimulationStates::Saved>& savedSimulations() {
    static std::shared_ptr<SimulationStates::Saved> saved;
    return saved;
}

QPointF toPoint(const std::array<float, 2>& p) {
    return {p[0], p[1]};
}

} // namespace

SceneViewport::SceneViewport(QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("sceneViewport"));
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(160, 72);
    setMouseTracking(true); // handle highlight under the mouse
    setAttribute(Qt::WA_OpaquePaintEvent);
    setToolTip(tr("Simplified View: click selects, again what holds it; W / E / R move, rotate, scale; left drag orbits, "
                  "middle drag or Shift+left pans, right drag or wheel zooms, F frames the scene."));
    settle_ = new QTimer(this);
    settle_->setSingleShot(true);
    settle_->setInterval(SettleMilliseconds);
    connect(settle_, &QTimer::timeout, this, [this] {
        if (drag_ != Drag::None) {
            settle_->start(); // still holding the mouse: stay coarse
            return;
        }
        settle();
    });
}

SceneViewport::~SceneViewport() {
    if (overlayOwner == this) {
        overlayOwner = nullptr;
    }
}

void SceneViewport::setRecipe(std::shared_ptr<const SceneRecipe> recipe, ScenePictures pictures) {
    const bool samePictures = pictures.identity == pictures_.identity;
    const bool sameAspects = pictures.aspects == pictures_.aspects;
    pictures_ = std::move(pictures);
    const std::uint64_t hash = recipe ? recipe->hash : 0;
    recipe_ = std::move(recipe);
    if (!recipe_) {
        evaluation_.reset();
        evaluatedHash_ = 0;
        rebuildTables();
        selected_ = -1;
        invalidate();
        return;
    }
    if (evaluation_ && hash == evaluatedHash_ && recipe_->moment == evaluatedMoment_ && sameAspects) {
        if (!samePictures) {
            invalidate();
        }
        return; // the same scene
    }
    {
        ScopedProbe probe(Probe::SceneEvaluate);
        CameraOptics optics;
        SceneEvaluation evaluation = SceneHost::evaluateShared(*recipe_, &optics);
        fitCards(pictures_.aspects, &evaluation);
        evaluation_ = std::make_shared<const SceneEvaluation>(std::move(evaluation));
        evaluatedHash_ = hash;
        evaluatedMoment_ = recipe_->moment;
        optics_ = optics.sanitized();
        rebuildTables();
    }
    // The selection is a graph node: find it in the new scene.
    selected_ = placementOfGraphNode(selectedGraphNode_);
    if (drag_ != Drag::Gizmo) {
        if (selected_ < 0) {
            selectedGraphNode_ = -1;
        }
        if (awaitedGraphNode_ >= 0) {
            selectGraphNode(awaitedGraphNode_);
        }
    }
    if (drag_ == Drag::Gizmo) {
        applyDragPreview(); // the running drag stays visible on the new scene
    }
    // A running drag edits this scene: never jump the camera under it.
    if (drag_ != Drag::Gizmo && (!framed_ || needsReframe())) {
        requestFrame();
        framed_ = true;
    }
    invalidate();
}

void SceneViewport::rebuildTables() {
    sceneWorld_.clear();
    viewWorld_.clear();
    viewScene_ = Scene3D();
    if (!evaluation_ || !evaluation_->scene) {
        return;
    }
    // Once per evaluation (not per frame): the hierarchy walk, and the
    // tables of the scene plus the orbit camera (meshes stay shared).
    evaluateWorld(*evaluation_->scene, &sceneWorld_);
    viewScene_ = *evaluation_->scene;
    viewScene_.activeCamera = viewScene_.addCamera("viewport", optics_, camera_.world());
    viewWorld_ = sceneWorld_;
    viewWorld_.push_back(camera_.world());
}

void SceneViewport::applyDragPreview() {
    const ScenePlacement* placement = selectedPlacement();
    const SceneRecipeNode* row = placement ? rowOf(*placement) : nullptr;
    if (!row || viewWorld_.empty()) {
        return;
    }
    // The drag is shown, not written: only the matrices of the nodes the
    // placement holds change, the graph sees one edit at the release.
    const Scene3D& scene = *evaluation_->scene;
    const Mat4 placed = placement->parent * transformFromValues(dragValues_);
    // What a Transform 3D or Merge 3D holds was placed before; a generator's
    // own matrix is the transform (also from a scale of zero).
    const bool around = row->op == SceneOp::Transform || row->op == SceneOp::Merge;
    const Mat4 change = around ? placed * inverted(placement->parent * transformFromValues(row->values, SceneValues::transformBlockOf(row->op)))
                               : placed;
    for (std::int32_t node = placement->first; node < placement->first + placement->count; ++node) {
        const auto i = static_cast<std::size_t>(node);
        const std::int32_t up = scene.parent[i];
        if (up < 0) {
            viewScene_.local[i] = around ? change * scene.local[i] : change;
        }
        viewWorld_[i] = up >= 0 ? viewWorld_[static_cast<std::size_t>(up)] * viewScene_.local[i] : viewScene_.local[i];
        sceneWorld_[i] = viewWorld_[i];
    }
}

void SceneViewport::endGizmoDrag(bool commit) {
    if (drag_ != Drag::Gizmo) {
        return;
    }
    // One edit for the whole drag: the channels the handle changed, as
    // they are now (a single key with Auto-Key, a single graph change).
    std::vector<std::pair<int, float>> edits;
    const ScenePlacement* placement = selectedPlacement();
    const SceneRecipeNode* row = placement ? rowOf(*placement) : nullptr;
    const int block = row ? SceneValues::transformBlockOf(row->op) : 0;
    for (std::size_t i = 0; i < dragValues_.size() && i < gizmoDrag_.values.size(); ++i) {
        if (dragValues_[i] != gizmoDrag_.values[i]) {
            edits.emplace_back(block + static_cast<int>(i), dragValues_[i]);
        }
    }
    const std::uint64_t before = evaluatedHash_;
    bool applied = false;
    if (commit && !edits.empty() && selectedGraphNode_ >= 0 && editHandler_) {
        ++editsSent_;
        applied = editHandler_(selectedGraphNode_, edits);
    }
    // Until here the drag stays: a scene arriving from the edit is not
    // reframed and keeps the selection.
    drag_ = Drag::None;
    if (!applied || evaluatedHash_ == before) {
        rebuildTables(); // cancelled, refused or no new scene: the graph's values
    }
    invalidate();
}

bool SceneViewport::needsReframe() const {
    if (!evaluation_ || !evaluation_->scene) {
        return false;
    }
    Vec3 minimum;
    Vec3 maximum;
    if (!sceneBounds(*evaluation_->scene, sceneWorld_, &minimum, &maximum)) {
        return false; // nothing to frame: keep the camera
    }
    const Vec3 centre = (minimum + maximum) * 0.5F;
    const float radius = std::max(0.5F * length(maximum - minimum), 1e-3F);
    const float previous = std::max(framedRadius_, 1e-3F);
    // Moved away by more than its size, or 4x bigger / smaller.
    return length(centre - framedCentre_) > 1.5F * std::max(radius, previous) || radius > 4.0F * previous ||
           radius < 0.25F * previous;
}

void SceneViewport::requestFrame() {
    if (isVisible() && width() > 1 && height() > 1) {
        frameAll();
    } else {
        framePending_ = true; // hidden: frame for the real aspect when shown
    }
}

void SceneViewport::setOverlay(const ViewportOverlaySettings& settings) {
    overlay_ = settings;
    if (overlayOwner == this) {
        overlayOwner = nullptr; // upload again at the next render
    }
    invalidate();
}

void SceneViewport::frameAll() {
    if (!evaluation_ || !evaluation_->scene) {
        return;
    }
    Vec3 minimum;
    Vec3 maximum;
    framePending_ = false;
    if (sceneBounds(*evaluation_->scene, sceneWorld_, &minimum, &maximum)) {
        camera_.frame(minimum, maximum, slopeTop());
        framedCentre_ = (minimum + maximum) * 0.5F;
        framedRadius_ = std::max(0.5F * length(maximum - minimum), 1e-3F);
    } else {
        camera_ = OrbitCamera();
    }
    invalidate();
}

bool SceneViewport::selectGraphNode(int nodeId) {
    const std::int32_t placement = placementOfGraphNode(nodeId);
    const bool found = placement >= 0 || nodeId < 0;
    awaitedGraphNode_ = found ? -1 : nodeId;
    if (found && drag_ != Drag::Gizmo) {
        selected_ = placement;
        selectedGraphNode_ = nodeId;
        hover_ = GizmoHandle::None;
        update();
    }
    return found;
}

void SceneViewport::setGizmoMode(GizmoMode mode) {
    gizmoMode_ = mode;
    hover_ = GizmoHandle::None;
    update();
}

std::int32_t SceneViewport::placementOfGraphNode(int nodeId) const {
    if (nodeId < 0 || !evaluation_ || !evaluation_->scene) {
        return -1;
    }
    const std::vector<ScenePlacement>& placements = evaluation_->scene->placements;
    const auto found = std::find_if(placements.begin(), placements.end(), [&](const ScenePlacement& placement) {
        const SceneRecipeNode* row = rowOf(placement);
        return row && row->graphNode == nodeId;
    });
    return found == placements.end() ? -1 : static_cast<std::int32_t>(found - placements.begin());
}

const ScenePlacement* SceneViewport::selectedPlacement() const {
    if (selected_ < 0 || !evaluation_ || !evaluation_->scene ||
        static_cast<std::size_t>(selected_) >= evaluation_->scene->placements.size()) {
        return nullptr;
    }
    return &evaluation_->scene->placements[static_cast<std::size_t>(selected_)];
}

const SceneRecipeNode* SceneViewport::rowOf(const ScenePlacement& placement) const {
    const auto row = static_cast<std::size_t>(placement.row);
    return recipe_ && row < recipe_->nodes.size() ? &recipe_->nodes[row] : nullptr;
}

std::vector<float> SceneViewport::selectedValues() const {
    const ScenePlacement* placement = selectedPlacement();
    const SceneRecipeNode* row = placement ? rowOf(*placement) : nullptr;
    if (!row) {
        return {};
    }
    if (drag_ == Drag::Gizmo) {
        return dragValues_;
    }
    const auto first = static_cast<std::size_t>(SceneValues::transformBlockOf(row->op));
    const std::size_t last = std::min(first + SceneValues::TransformFloats, row->values.size());
    return first < last ? std::vector<float>(row->values.begin() + static_cast<std::ptrdiff_t>(first),
                                             row->values.begin() + static_cast<std::ptrdiff_t>(last))
                        : std::vector<float>{};
}

GizmoView SceneViewport::gizmoView() const {
    GizmoView view;
    view.width = std::max(1, width());
    view.height = std::max(1, height());
    const Mat4 cameraWorld = camera_.world();
    view.viewProjection = projectionMatrix(optics_, view.width, view.height) * viewMatrix(cameraWorld);
    view.eye = transformPoint(cameraWorld, {});
    return view;
}

bool SceneViewport::selectedGizmo(GizmoFrame* frame) const {
    const std::vector<float> values = selectedValues();
    if (values.empty()) {
        return false;
    }
    *frame = gizmoFrame(selectedPlacement()->parent, values, gizmoView());
    return true;
}

void SceneViewport::pickAt(const QPointF& position) {
    int graphNode = -1;
    if (evaluation_ && evaluation_->scene) {
        const Scene3D& scene = *evaluation_->scene;
        const std::int32_t node = pickNode(scene, sceneWorld_, gizmoView(), static_cast<float>(position.x()),
                                           static_cast<float>(position.y()));
        // On what is selected already: what holds it, after the last the object itself.
        const ScenePlacement* selected = selectedPlacement();
        std::int32_t placement = selected && selected->holds(node) ? placementOf(scene, node, selected_) : -1;
        placement = placement < 0 ? placementOf(scene, node) : placement;
        const SceneRecipeNode* row = placement >= 0 ? rowOf(scene.placements[static_cast<std::size_t>(placement)]) : nullptr;
        graphNode = row ? row->graphNode : -1;
    }
    selectGraphNode(graphNode);
}

void SceneViewport::setBrush(const std::optional<FieldBrush::Setup>& setup) {
    if (brush_.set(setup)) {
        drag_ = drag_ == Drag::Paint && !brush_.isDrawing() ? Drag::None : drag_;
        update();
    }
}

FieldBrush::World SceneViewport::brushWorld() const { return {evaluation_ ? evaluation_->scene.get() : nullptr, &sceneWorld_, gizmoView()}; }

void SceneViewport::invalidate() {
    dirty_ = true;
    update();
}

void SceneViewport::renewDevice() {
    rendererFailed_ = false;
    invalidate();
}

void SceneViewport::interact() {
    interactive_ = true;
    settle_->start();
    invalidate();
}

float SceneViewport::slopeTop() const {
    return frustumSlope(optics_, std::max(1, width()), std::max(1, height())).top;
}

bool SceneViewport::ensureRenderer() {
    if (renderer_ && renderer_->isLost()) {
        if (sharedRenderer().lock() == renderer_) { // the first of the viewports
            savedSimulations() = renderer_->takeSimulations();
            sharedRenderer().reset();
        }
        renderer_.reset();
    }
    if (renderer_) {
        return true;
    }
    if (rendererFailed_) {
        return false;
    }
    renderer_ = sharedRenderer().lock();
    if (renderer_ && !renderer_->isLost()) {
        return true;
    }
    QString error;
    std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (context) {
        renderer_ = VulkanSceneRenderer::create(std::move(context), &error, VulkanContext::Queue::Upload); // where its pictures come from
    }
    if (!renderer_) {
        rendererFailed_ = DriverGuard::instance().losses() == 0; // else it comes back
        error_ = tr("The 3D view needs a Vulkan device: %1").arg(error);
        return false;
    }
    sharedRenderer() = renderer_;
    renderer_->adoptSimulations(std::exchange(savedSimulations(), nullptr));
    overlayOwner = nullptr;
    return true;
}

QSize SceneViewport::renderTargetSize(bool coarse) const {
    // Device pixels (HiDPI), clamped to MaximumRenderWidth; coarse = the
    // interaction size.
    const qreal ratio = devicePixelRatioF();
    int w = std::max(1, static_cast<int>(std::lround(width() * ratio)));
    int h = std::max(1, static_cast<int>(std::lround(height() * ratio)));
    if (w > MaximumRenderWidth) {
        h = std::max(1, h * MaximumRenderWidth / w);
        w = MaximumRenderWidth;
    }
    if (coarse) {
        w = std::max(1, w / CoarseFactor);
        h = std::max(1, h / CoarseFactor);
    }
    return {w, h};
}

bool SceneViewport::beginRender() {
    dirty_ = false;
    if (!evaluation_ || !evaluation_->scene || viewWorld_.empty() || !ensureRenderer()) {
        image_ = {};
        return false;
    }
    const QSize size = renderTargetSize(interactive_);
    // Only the camera row changes per frame (a root: world = local).
    const Mat4 cameraWorld = camera_.world();
    viewScene_.local.back() = cameraWorld;
    viewWorld_.back() = cameraWorld;
    // Final: the light basis of the export (render options, scene lights,
    // multisampling); a scene without any light gets the headlight so its
    // meshes do not stay black. Simplified: primitive shading (view light
    // only, one sample per pixel).
    Render3DOptions options = recipe_ ? recipe_->render : Render3DOptions();
    options.shading = shading_;
    options.display = display_;
    if (evaluation_->scene->lights.empty()) {
        options.headlight = true;
    }
    SceneMoments moments;
    for (const SceneEvaluation::Lock& lock : evaluation_->locks) {
        moments.locks.push_back({lock.frame, lock.scene.get()});
    }
    // Rigid bodies and liquids are made elsewhere: until they are there, the last ones stay.
    bool solving = false;
    moments.bodies.resize(viewScene_.simulations.size());
    for (std::size_t i = 0; simulations_ && i < moments.bodies.size(); ++i) {
        if (!simulations_->bodies(*viewScene_.simulations[i].recipe, pictures_.images, false, &moments.bodies[i])) {
            solving = true;
            moments.bodies[i] = i < bodies_.size() ? bodies_[i] : nullptr;
        }
    }
    bodies_ = moments.bodies;
    // What pushes its bodies goes no further than they do: this thread does not wait for them.
    pushed_.resize(viewScene_.simulations.size());
    std::vector<std::shared_ptr<const SimulationRecipe>> wanted(pushed_.size());
    for (std::size_t i = 0; simulations_ && i < wanted.size(); ++i) {
        std::shared_ptr<const SimulationRecipe>& recipe = viewScene_.simulations[i].recipe;
        wanted[i] = recipe;
        if (!simulations_->exchange(*recipe)) {
            continue;
        }
        if (bodies_[i] && bodies_[i]->step == std::min(recipe->step, recipe->last)) {
            pushed_[i] = recipe;
        } else {
            auto before = std::make_shared<SimulationRecipe>(pushed_[i] ? *pushed_[i] : *recipe);
            before->step = pushed_[i] ? before->step : -1;
            recipe = std::move(before);
        }
    }
    moments.meshes.resize(viewScene_.simulations.size());
    for (std::size_t i = 0; simulations_ && i < moments.meshes.size(); ++i) {
        if (!simulations_->meshes(*viewScene_.simulations[i].recipe, pictures_.images, false, &moments.meshes[i])) {
            solving = true;
            moments.meshes[i] = moments.meshes[i] || i >= meshes_.size() ? moments.meshes[i] : meshes_[i];
        }
    }
    meshes_ = moments.meshes;
    if (solving && !awaitsBodies_) {
        awaitsBodies_ = true;
        QTimer::singleShot(40, this, [this] {
            awaitsBodies_ = false;
            invalidate();
        });
    }
    buildFrameData(viewScene_, viewWorld_, options, optics_, size.width(), size.height(), &frame_, moments);
    for (std::size_t i = 0; simulations_ && i < wanted.size(); ++i) {
        viewScene_.simulations[i].recipe = wanted[i];
    }
    if (overlayOwner != this) {
        renderer_->setOverlay(overlay_);
        overlayOwner = this;
    }
    QString error;
    SceneRenderJob job{frame_};
    job.background = Background;
    job.overlays = true;
    job.pictures = &pictures_.images;
    job.simulations = simulations_;
    if (!renderer_->beginPreview(job, &error)) {
        error_ = error;
        image_ = {};
        return false;
    }
    return true;
}

void SceneViewport::finishRender() {
    QString error;
    if (!renderer_->finishPreview(&image_, &error)) {
        error_ = error;
        image_ = {};
        return;
    }
    error_.clear();
    renderedCoarse_ = interactive_;
    ++renders_;
    if (!renderer_->previewIsWhole()) {
        invalidate();
    }
}

void SceneViewport::setShading(Render3DOptions::Shading shading) {
    if (shading == shading_) {
        return;
    }
    shading_ = shading;
    invalidate();
}

void SceneViewport::setSimulations(SimulationSource* simulations) {
    simulations_ = simulations;
    invalidate();
}

void SceneViewport::setDisplay(Render3DOptions::Display display) {
    if (display != display_) {
        display_ = display;
        invalidate();
    }
}

void SceneViewport::settle() {
    settle_->stop();
    if (!interactive_) {
        return;
    }
    interactive_ = false;
    invalidate();
}

void SceneViewport::drawOutlines(QPainter& painter, const GizmoView& view) const {
    if (!evaluation_ || !evaluation_->scene) {
        return;
    }
    const Scene3D& scene = *evaluation_->scene;
    const std::vector<Mat4>& world = sceneWorld_;
    const auto project = [&](const Vec3& point, QPointF* out) {
        const std::optional<std::array<float, 2>> p = screenPoint(view, point);
        if (!p) {
            return false; // behind the view camera
        }
        *out = toPoint(*p);
        return true;
    };
    const auto line = [&](const Vec3& a, const Vec3& b) {
        QPointF pa;
        QPointF pb;
        if (project(a, &pa) && project(b, &pb)) {
            painter.drawLine(pa, pb);
        }
    };
    painter.setRenderHint(QPainter::Antialiasing);
    int cards = 0;
    for (std::size_t i = 0; i < scene.nodeCount() && i < world.size(); ++i) {
        const std::size_t payload = static_cast<std::size_t>(std::max(scene.payload[i], 0));
        const Mat4& m = world[i];
        switch (scene.kind[i]) {
        case SceneNodeKind::Simulation: { // the box of its grid, or about where the particles are
            Vec3 low;
            Vec3 high;
            if (simulationBounds(scene.simulations[payload], &low, &high)) {
                painter.setPen(QPen(QColor(240, 140, 60), 1.0, Qt::DashLine));
                const auto corner = [&](int c) {
                    return transformPoint(m, {(c & 1) ? high.x : low.x, (c & 2) ? high.y : low.y, (c & 4) ? high.z : low.z});
                };
                for (int c = 0; c < 8; ++c) {
                    for (const int bit : {1, 2, 4}) {
                        if ((c & bit) == 0) {
                            line(corner(c), corner(c | bit));
                        }
                    }
                }
            }
            break;
        }
        case SceneNodeKind::Card: {
            const float half = 0.5F * scene.cards[payload].aspect;
            const Vec3 c[4] = {transformPoint(m, {-half, 0.5F, 0.0F}), transformPoint(m, {half, 0.5F, 0.0F}),
                               transformPoint(m, {half, -0.5F, 0.0F}), transformPoint(m, {-half, -0.5F, 0.0F})};
            QPointF p[4];
            const bool visible = project(c[0], &p[0]) && project(c[1], &p[1]) && project(c[2], &p[2]) &&
                                 project(c[3], &p[3]);
            painter.setPen(QPen(QColor(90, 210, 230), 1.5));
            if (visible) {
                QPainterPath path(p[0]);
                path.lineTo(p[1]);
                path.lineTo(p[2]);
                path.lineTo(p[3]);
                path.closeSubpath();
                painter.drawPath(path);
                painter.drawText(p[0] + QPointF(4.0, 14.0), tr("Card %1").arg(++cards));
            } else {
                for (int k = 0; k < 4; ++k) {
                    line(c[k], c[(k + 1) % 4]);
                }
            }
            break;
        }
        case SceneNodeKind::Camera: {
            // Frustum to 1 m (or the near plane if that is farther).
            const CameraOptics& optics = scene.cameras[payload];
            const FrustumSlope slope = frustumSlope(optics, 1920, 1080);
            const float d = std::max(1.0F, optics.nearClip);
            const Vec3 eye = transformPoint(m, {});
            const Vec3 corners[4] = {transformPoint(m, {-slope.right * d, slope.top * d, -d}),
                                     transformPoint(m, {slope.right * d, slope.top * d, -d}),
                                     transformPoint(m, {slope.right * d, -slope.top * d, -d}),
                                     transformPoint(m, {-slope.right * d, -slope.top * d, -d})};
            const bool active = static_cast<std::int32_t>(i) == scene.activeCamera;
            painter.setPen(QPen(active ? QColor(240, 200, 80) : QColor(170, 150, 90), active ? 1.6 : 1.0));
            for (int k = 0; k < 4; ++k) {
                line(eye, corners[k]);
                line(corners[k], corners[(k + 1) % 4]);
            }
            // "Up" marker above the frame.
            line(corners[0], transformPoint(m, {0.0F, slope.top * d * 1.4F, -d}));
            line(corners[1], transformPoint(m, {0.0F, slope.top * d * 1.4F, -d}));
            break;
        }
        case SceneNodeKind::Light: {
            const Vec3 origin = transformPoint(m, {});
            painter.setPen(QPen(QColor(250, 150, 70), 1.4));
            line(origin, transformPoint(m, {0.0F, 0.0F, -1.0F}));
            QPointF centre;
            if (project(origin, &centre)) {
                painter.drawEllipse(centre, 4.0, 4.0);
            }
            break;
        }
        case SceneNodeKind::Group:
        case SceneNodeKind::Solid:
        case SceneNodeKind::Mesh: break;
        }
    }

    // The selection: the bounds of every mesh below it.
    const ScenePlacement* placement = selectedPlacement();
    if (!placement) {
        return;
    }
    painter.setPen(QPen(QColor(255, 255, 255, 200), 1.0, Qt::DashLine));
    for (std::int32_t node = placement->first; node < placement->first + placement->count; ++node) {
        const auto i = static_cast<std::size_t>(node);
        if (scene.kind[i] != SceneNodeKind::Mesh) {
            continue;
        }
        const MeshData* mesh = scene.meshes[static_cast<std::size_t>(std::max(scene.payload[i], 0))].get();
        if (!mesh || mesh->indices.empty()) {
            continue;
        }
        Vec3 corners[8];
        for (int c = 0; c < 8; ++c) {
            corners[c] = transformPoint(world[i], {(c & 1) ? mesh->boundsMax.x : mesh->boundsMin.x,
                                                   (c & 2) ? mesh->boundsMax.y : mesh->boundsMin.y,
                                                   (c & 4) ? mesh->boundsMax.z : mesh->boundsMin.z});
        }
        for (int c = 0; c < 8; ++c) {
            for (const int bit : {1, 2, 4}) {
                if (!(c & bit)) {
                    line(corners[c], corners[c | bit]);
                }
            }
        }
    }
}

void SceneViewport::drawGizmo(QPainter& painter, const GizmoView& view) const {
    const std::vector<float> values = selectedValues();
    if (values.empty()) {
        return;
    }
    const GizmoFrame frame = gizmoFrame(selectedPlacement()->parent, values, view);
    const std::optional<std::array<float, 2>> centre = screenPoint(view, frame.origin);
    if (!centre) {
        return;
    }
    const GizmoHandle active = drag_ == Drag::Gizmo ? gizmoDrag_.handle : hover_;
    const auto colorOf = [&](int axis) {
        return static_cast<int>(active) == axis ? ActiveColor : AxisColors[axis];
    };
    painter.setRenderHint(QPainter::Antialiasing);
    const QPointF c = toPoint(*centre);
    switch (gizmoMode_) {
    case GizmoMode::Translate:
    case GizmoMode::Scale: {
        const auto& directions = gizmoMode_ == GizmoMode::Translate ? frame.translate : frame.scale;
        for (int axis = 0; axis < 3; ++axis) {
            const std::optional<std::array<float, 2>> tip =
                screenPoint(view, frame.origin + directions[static_cast<std::size_t>(axis)] * frame.length);
            if (!tip) {
                continue;
            }
            const QPointF t = toPoint(*tip);
            const QColor color = colorOf(axis);
            painter.setPen(QPen(color, 2.2));
            painter.drawLine(c, t);
            const QPointF along = t - c;
            const qreal pixels = std::hypot(along.x(), along.y());
            if (pixels < 1.0) {
                continue; // pointing at the viewer
            }
            const QPointF unit = along / pixels;
            const QPointF side(-unit.y(), unit.x());
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            if (gizmoMode_ == GizmoMode::Translate) {
                const QPointF head[3] = {t + unit * 12.0, t + side * 5.0, t - side * 5.0};
                painter.drawPolygon(head, 3);
            } else {
                painter.drawRect(QRectF(t - QPointF(4.5, 4.5), QSizeF(9.0, 9.0)));
            }
        }
        const QColor centreColor = active == GizmoHandle::Centre ? ActiveColor : QColor(235, 235, 235);
        painter.setPen(QPen(centreColor, 1.6));
        painter.setBrush(Qt::NoBrush);
        if (gizmoMode_ == GizmoMode::Translate) {
            painter.drawEllipse(c, 7.0, 7.0);
        } else {
            painter.drawRect(QRectF(c - QPointF(6.0, 6.0), QSizeF(12.0, 12.0)));
        }
        break;
    }
    case GizmoMode::Rotate: {
        constexpr int Segments = 64;
        for (int axis = 0; axis < 3; ++axis) {
            painter.setPen(QPen(colorOf(axis), 2.0));
            std::optional<std::array<float, 2>> previous;
            for (int s = 0; s <= Segments; ++s) {
                const float angle = 2.0F * Pi * static_cast<float>(s) / Segments;
                const std::optional<std::array<float, 2>> point = screenPoint(view, gizmoRingPoint(frame, axis, angle));
                if (point && previous) {
                    painter.drawLine(toPoint(*previous), toPoint(*point));
                }
                previous = point;
            }
        }
        painter.setPen(QPen(QColor(235, 235, 235, 160), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(c, 3.0, 3.0);
        break;
    }
    }
    painter.setBrush(Qt::NoBrush);
}

void SceneViewport::paintEvent(QPaintEvent*) {
    if (framePending_ && width() > 1 && height() > 1) {
        frameAll();
    }
    // A sharp frame is owed whenever the view rests: also after a
    // device-pixel-ratio change (another monitor) or a missed timer.
    const bool sharpOwed = !interactive_ && (renderedCoarse_ || image_.size() != renderTargetSize(false));
    const bool rendering = (dirty_ || (sharpOwed && evaluation_)) && beginRender();
    // While the GPU renders: the outlines and the gizmo are projected and
    // recorded on the CPU.
    const GizmoView view = gizmoView();
    QPicture overlay;
    {
        QPainter recorder(&overlay);
        drawOutlines(recorder, view);
        drawGizmo(recorder, view);
        brush_.paint(recorder, brushWorld());
    }
    if (rendering) {
        finishRender();
    }
    QPainter painter(this);
    painter.fillRect(rect(), QColor(26, 27, 29));
    if (!image_.isNull()) {
        // Smooth scaling for the coarse frame and HiDPI; a 1:1 frame is copied.
        painter.setRenderHint(QPainter::SmoothPixmapTransform, image_.size() != size());
        painter.drawImage(rect(), image_);
    }
    painter.drawPicture(0, 0, overlay);
    painter.setPen(QColor(200, 200, 200));
    QString hint;
    if (!recipe_) {
        hint = tr("No 3D scene reaches Media Out.");
    } else if (!error_.isEmpty()) {
        hint = error_;
    } else if (evaluation_ && !evaluation_->messages.empty()) {
        hint = QString::fromStdString(evaluation_->messages.front());
    }
    if (!hint.isEmpty()) {
        painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignTop | Qt::AlignLeft | Qt::TextWordWrap, hint);
    }
    if (showStatistics_) {
        drawStatistics(painter);
    }
    static const QString modeNames[3] = {tr("Move"), tr("Rotate"), tr("Scale")};
    painter.setPen(QColor(150, 150, 150));
    painter.drawText(rect().adjusted(10, 0, -10, -8), Qt::AlignBottom | Qt::AlignLeft,
                     brush_.isActive() ? tr("Left drag: paint the field  ·  Alt + left: orbit  ·  Backspace: last stroke off  ·  pan: middle / Shift  ·  zoom: wheel  ·  F: frame")
                     : tr("%2  ·  %1 (W / E / R)  ·  click: select  ·  orbit: left drag  ·  "
                        "pan: middle / Shift  ·  zoom: wheel  ·  F: frame  ·  P: timings")
                         .arg(modeNames[static_cast<int>(gizmoMode_)],
                              shading_ == Render3DOptions::Shading::Primitive ? tr("Simplified") : tr("Final Render")));
}

void SceneViewport::drawStatistics(QPainter& painter) const {
    // The PerfProbe table: last and mean time of every measuring point.
    QStringList lines;
    for (std::size_t i = 0; i < perf::ProbeCount; ++i) {
        const auto probe = static_cast<Probe>(i);
        const ProbeStats stats = perf::stats(probe);
        if (stats.count > 0) {
            lines << QStringLiteral("%1  %2 ms  (mean %3 ms, %4x)")
                         .arg(QString::fromLatin1(perf::name(probe)), -16)
                         .arg(stats.lastMs(), 0, 'f', 2)
                         .arg(stats.averageMs(), 0, 'f', 2)
                         .arg(stats.count);
        }
    }
    if (renderer_) {
        const VulkanSceneRenderer::Statistics s = renderer_->statistics();
        lines << tr("%1x MSAA  ·  %2 meshes cached  ·  %3 renders here  ·  render %4 x %5%6")
                     .arg(s.samples)
                     .arg(s.cachedMeshes)
                     .arg(renders_)
                     .arg(image_.width())
                     .arg(image_.height())
                     .arg(s.gpuTimestamps ? QString() : tr("  ·  no GPU timestamps"));
    }
    QFont font = painter.font();
    font.setStyleHint(QFont::Monospace);
    font.setFamily(QStringLiteral("Consolas"));
    painter.setFont(font);
    const QFontMetrics metrics(font);
    const QRect box(rect().right() - 440, 10, 430, metrics.height() * static_cast<int>(lines.size()) + 12);
    painter.fillRect(box, QColor(0, 0, 0, 170));
    painter.setPen(QColor(210, 230, 210));
    painter.drawText(box.adjusted(8, 6, -8, -6), Qt::AlignTop | Qt::AlignLeft, lines.join(QLatin1Char('\n')));
}

void SceneViewport::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    invalidate();
}

void SceneViewport::mousePressEvent(QMouseEvent* event) {
    lastPosition_ = event->position().toPoint();
    pressPosition_ = lastPosition_;
    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (event->modifiers() & Qt::ShiftModifier))) {
        drag_ = Drag::Pan;
    } else if (event->button() == Qt::LeftButton && brush_.isActive() && !(event->modifiers() & Qt::AltModifier)) {
        brush_.press(brushWorld(), event->position());
        drag_ = Drag::Paint;
        update();
    } else if (event->button() == Qt::LeftButton) {
        drag_ = Drag::Orbit;
        if (std::vector<float> values = selectedValues(); !values.empty()) {
            const GizmoView view = gizmoView();
            const auto x = static_cast<float>(event->position().x());
            const auto y = static_cast<float>(event->position().y());
            const GizmoFrame frame = gizmoFrame(selectedPlacement()->parent, values, view);
            const GizmoHandle handle = pickHandle(frame, gizmoMode_, view, x, y);
            if (handle != GizmoHandle::None && editHandler_) {
                gizmoDrag_ = beginDrag(frame, gizmoMode_, handle, std::move(values), x, y, view);
                dragValues_ = gizmoDrag_.values;
                drag_ = Drag::Gizmo;
            }
        }
    } else if (event->button() == Qt::RightButton) {
        drag_ = Drag::Dolly;
    }
    event->accept();
}

void SceneViewport::mouseMoveEvent(QMouseEvent* event) {
    const QPoint position = event->position().toPoint();
    if (drag_ == Drag::Paint || (drag_ == Drag::None && brush_.isActive())) {
        brush_.move(brushWorld(), event->position());
        update();
        return;
    }
    if (drag_ == Drag::None) {
        // Highlight the handle under the mouse.
        GizmoHandle handle = GizmoHandle::None;
        if (GizmoFrame frame; selectedGizmo(&frame)) {
            handle = pickHandle(frame, gizmoMode_, gizmoView(), static_cast<float>(event->position().x()),
                                static_cast<float>(event->position().y()));
        }
        if (handle != hover_) {
            hover_ = handle;
            update();
        }
        return;
    }
    const QPoint delta = position - lastPosition_;
    lastPosition_ = position;
    const float viewHeight = static_cast<float>(std::max(1, height()));
    switch (drag_) {
    case Drag::Orbit: camera_.orbit(-0.4F * static_cast<float>(delta.x()), 0.4F * static_cast<float>(delta.y())); break;
    case Drag::Pan:
        camera_.pan(static_cast<float>(delta.x()) / viewHeight, static_cast<float>(delta.y()) / viewHeight,
                    slopeTop());
        break;
    case Drag::Dolly: camera_.dolly(-static_cast<float>(delta.y()) / 40.0F); break;
    case Drag::Gizmo: {
        // Absolute values from the press, shown locally; the graph gets
        // them once, at the release (endGizmoDrag).
        dragValues_ = gizmoDrag_.values;
        for (const auto& [index, value] :
             dragEdits(gizmoDrag_, gizmoView(), static_cast<float>(event->position().x()),
                       static_cast<float>(event->position().y()))) {
            if (index >= 0 && static_cast<std::size_t>(index) < dragValues_.size()) {
                dragValues_[static_cast<std::size_t>(index)] = value;
            }
        }
        applyDragPreview();
        break;
    }
    case Drag::Paint:
    case Drag::None: break;
    }
    interact();
}

void SceneViewport::mouseReleaseEvent(QMouseEvent* event) {
    const bool click = drag_ == Drag::Orbit && !brush_.isActive() &&
                       (event->position().toPoint() - pressPosition_).manhattanLength() < ClickPixels;
    if (drag_ == Drag::Gizmo) {
        endGizmoDrag(true);
    } else if (drag_ == Drag::Paint) {
        brush_.release();
        update();
    }
    drag_ = Drag::None;
    if (click) {
        pickAt(event->position());
    }
    if (interactive_) {
        settle_->start(); // the sharp frame follows when the mouse rests
    }
}

void SceneViewport::mouseDoubleClickEvent(QMouseEvent* event) {
    if (brush_.isActive()) { // two dabs
        mousePressEvent(event);
        return;
    }
    frameAll();
}

void SceneViewport::wheelEvent(QWheelEvent* event) {
    camera_.dolly(static_cast<float>(event->angleDelta().y()) / 120.0F);
    interact();
    event->accept();
}

void SceneViewport::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
    case Qt::Key_F: frameAll(); return;
    case Qt::Key_W: setGizmoMode(GizmoMode::Translate); return;
    case Qt::Key_E: setGizmoMode(GizmoMode::Rotate); return;
    case Qt::Key_R: setGizmoMode(GizmoMode::Scale); return;
    case Qt::Key_P:
        showStatistics_ = !showStatistics_;
        update();
        return;
    case Qt::Key_Backspace: brush_.removeLast(); return;
    case Qt::Key_Escape:
        if (drag_ == Drag::Gizmo) {
            endGizmoDrag(false); // cancel: nothing reaches the graph
        } else if (drag_ == Drag::Paint) {
            brush_.cancel();
            drag_ = Drag::None;
            update();
        } else {
            selectGraphNode(-1);
        }
        return;
    default: break;
    }
    QWidget::keyPressEvent(event);
}

bool SceneViewport::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        const int k = key->key();
        if (key->modifiers() == Qt::NoModifier && (k == Qt::Key_F || k == Qt::Key_W || k == Qt::Key_E ||
                                                   k == Qt::Key_R || k == Qt::Key_P || k == Qt::Key_Escape ||
                                                   (k == Qt::Key_Backspace && brush_.isActive()))) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}
