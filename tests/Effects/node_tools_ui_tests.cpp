// The node tools on screen (offscreen platform): Bézier handles in the
// viewer, the shape panel, the keyframe curve editor, expressions on
// parameters, undo / redo and viewer precision in the main window, AI mattes
// during playback and the alpha of footage there, and the composition of the
// "Effects canvas" setting.
#include "Support/TestCheck.h"
#include "Support/StartingTracks.h"

#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectParameterEditor.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Effects/KeyframeCurvePanel.h"
#include "App/Effects/KeyframeStrip.h"
#include "App/Effects/Roto/RotoEditor.h"
#include "App/Effects/Roto/RotoPanel.h"
#include "App/Effects/ParameterLinkDialog.h"
#include "App/Effects/CurvePlot.h"
#include "App/MainWindow.h"
#include "App/Project/TimelineComposer.h"
#include "App/Settings/SettingsDialog.h"
#include "App/Viewer/BezierOverlay.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/PaintOverlay.h"
#include "App/Viewer/ViewerTools.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>

#include <algorithm>
#include <cmath>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* message) { return QString::fromUtf8(message); }

template <typename T>
T* child(QWidget* parent, const char* name) {
    T* found = parent->findChild<T*>(QString::fromLatin1(name));
    require(found, QStringLiteral("No widget %1").arg(QLatin1String(name)));
    return found;
}

// Widgets without Q_OBJECT.
template <typename T>
T* descendant(QWidget& root) {
    for (QWidget* widget : root.findChildren<QWidget*>()) {
        if (auto* match = dynamic_cast<T*>(widget)) {
            return match;
        }
    }
    return nullptr;
}

void testBezierOverlay() {
    const ViewerMapping mapping({}, QSize(400, 200), QSize(800, 400));
    BezierOverlay overlay(BezierPath::ellipse(0.5F, 0.5F, 0.25F, 0.25F));
    int edits = 0;
    ShapeEdit last;
    overlay.setEditHandler([&](const ShapeEdit& edit) {
        last = edit;
        ++edits;
    });
    using Handle = BezierOverlay::Handle;
    const auto drag = [&](const QPointF& from, const QPointF& to, Qt::KeyboardModifiers modifiers = {}) {
        const bool grabbed = overlay.press(from, mapping, modifiers);
        overlay.move(to, mapping, modifiers);
        overlay.release(to, mapping);
        return grabbed;
    };
    const BezierPoint before = overlay.path().shapes[0].points[0];
    const QPointF at = overlay.handlePosition({Handle::Point, 0, 0}, mapping);
    require(drag(at, at + QPointF(80, 40)), text("A point can be grabbed."));
    BezierPoint point = overlay.path().shapes[0].points[0];
    check(std::abs(point.x - before.x - 0.1F) < 1e-4F && std::abs(point.y - before.y - 0.1F) < 1e-4F && edits == 1 &&
              last.kind == ShapeEdit::Kind::Move && last.points.size() == 4 && last.points[0] == point,
          text("A dragged point follows the pointer."));
    // The feather handle of the selected point, drawn out of the shape.
    const QPointF feather = overlay.handlePosition({Handle::Feather, 0, 0}, mapping);
    const QPointF centre = overlay.handlePosition({Handle::Point, 0, 0}, mapping);
    const QPointF way = (feather - centre) / BezierOverlay::FeatherReach;
    drag(feather, feather + way * 40.0);
    check(std::abs(overlay.path().shapes[0].points[0].feather - 0.1F) < 1e-3F, text("40 of 400 px are a tenth of the height."));
    drag(overlay.handlePosition({Handle::Feather, 0, 0}, mapping), centre - way * 60.0);
    check(overlay.path().shapes[0].points[0].feather == 0.0F, text("No feather below none."));

    // Alt breaks the handles: the other one stays.
    const QPointF handle = overlay.handlePosition({Handle::Out, 0, 0}, mapping);
    drag(handle, handle + QPointF(16, 24), Qt::AltModifier);
    const BezierPoint broken = overlay.path().shapes[0].points[0];
    check(broken.broken && broken.inX == point.inX && broken.inY == point.inY && broken.outX != point.outX,
          text("Alt + drag breaks a point."));

    // Ctrl: insert on the curve, remove on the point.
    const std::size_t count = overlay.path().shapes[0].points.size();
    const QPointF onCurve = overlay.handlePosition({Handle::Curve, 0, 1, 0.5F}, mapping);
    overlay.press(onCurve, mapping, Qt::ControlModifier);
    overlay.release(onCurve, mapping);
    check(overlay.path().shapes[0].points.size() == count + 1 && last.kind == ShapeEdit::Kind::Insert && last.point == 1,
          text("Ctrl + click inserts a point."));
    overlay.press(overlay.handlePosition({Handle::Point, 0, 2}, mapping), mapping, Qt::ControlModifier);
    check(overlay.path().shapes[0].points.size() == count, text("Ctrl + click on a point removes it."));

    check(drag({400, 200}, {440, 200}), text("The inside moves the shape."));
    check(!overlay.press({5, 5}, mapping, {}), text("Outside is free for panning."));

    // An open path grows with Shift + click.
    BezierPath open;
    open.shapes.push_back({{{0.1F, 0.1F}, {0.2F, 0.1F}}, false, ShapeCombine::Add});
    overlay.setPath(open);
    overlay.press({600, 300}, mapping, Qt::ShiftModifier);
    overlay.release({600, 300}, mapping);
    check(overlay.path().shapes[0].points.size() == 3 && std::abs(overlay.path().shapes[0].points[2].x - 0.75F) < 1e-4F,
          text("Shift + click continues an open path."));

    QImage image(800, 400, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    overlay.paint(painter, mapping);
    painter.end();
    check(qAlpha(image.pixel(600, 300)) > 0, text("The points are drawn."));
}

void testRotoPanel() {
    RotoPanel panel;
    RotoDocument document = RotoDocument::ellipse();
    const auto show = [&](RotoContent content) { panel.setDocument(content, document, 5); };
    int selections = 0;
    RotoContent content = RotoContent::Shapes;
    panel.setHandlers({[&](const RotoPanel::Edit& edit) {
                           edit(document, RotoMotion());
                           show(content);
                       },
                       [&] { ++selections; }});
    show(content);
    child<QToolButton>(&panel, "rotoAddShape")->click();
    child<QComboBox>(&panel, "rotoShapeCombine")->setCurrentIndex(1);
    check(document.shapes.size() == 2 && document.shapes[1].combine == ShapeCombine::Subtract && panel.item() == 1,
          text("A second shape is added and subtracted."));
    child<QToolButton>(&panel, "rotoAddPath")->click();
    check(document.shapes.size() == 3 && !document.shapes[2].closed && !child<QCheckBox>(&panel, "rotoShapeClosed")->isChecked(),
          text("An open path."));
    child<QToolButton>(&panel, "rotoRemove")->click();
    check(document.shapes.size() == 2, text("Shapes are removed one by one."));
    // A key here; its interpolation.
    child<QPushButton>(&panel, "rotoShapeKey")->click();
    child<QComboBox>(&panel, "rotoShapeInterpolation")->setCurrentIndex(1);
    const int item = panel.item();
    check(document.shapes[static_cast<std::size_t>(item)].hasKey(5) &&
              document.shapes[static_cast<std::size_t>(item)].timing().at(5)->interpolation == KeyframeInterpolation::Linear,
          text("A key with its interpolation."));
    child<QDoubleSpinBox>(&panel, "rotoPointFeather")->setValue(10.0);
    check(std::abs(document.shapes[static_cast<std::size_t>(item)].at(5)[0].feather - 0.1F) < 1e-6F, text("Feather of a point."));
    // Layers: eye and tracker in the tree.
    child<QToolButton>(&panel, "rotoAddLayer")->click();
    auto* tree = child<QTreeWidget>(&panel, "rotoTree");
    check(document.layers.size() == 2 && tree->topLevelItemCount() == 2, text("A second layer."));
    tree->topLevelItem(1)->setCheckState(1, Qt::Checked);
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(0, Qt::Unchecked);
    QCoreApplication::processEvents();
    check(document.layers[1].follow && !document.layers[0].visible && document.layers[1].name.isEmpty(), text("Eye and tracker of a layer."));

    // Strokes: the brush, then the stroke it painted.
    content = RotoContent::Strokes;
    document = RotoDocument();
    show(content);
    check(panel.item() == -1, text("No stroke: the brush."));
    child<QDoubleSpinBox>(&panel, "strokeSize")->setValue(8.0);
    child<QComboBox>(&panel, "strokeRange")->setCurrentIndex(1);
    RotoStroke stroke = panel.brush();
    stroke.points = {{0.2F, 0.2F}, {0.4F, 0.4F}};
    panel.addStroke(stroke);
    check(document.strokes.size() == 1 && panel.item() == 0 && std::abs(document.strokes[0].size - 0.08F) < 1e-6F &&
              document.strokes[0].first == 5 && document.strokes[0].isShownAt(5) && !document.strokes[0].isShownAt(6),
          text("Painted with the brush, on this frame only."));
    child<QDoubleSpinBox>(&panel, "strokeOpacity")->setValue(40.0);
    child<QComboBox>(&panel, "strokeTool")->setCurrentIndex(2);
    check(std::abs(document.strokes[0].opacity - 0.4F) < 1e-6F && document.strokes[0].tool == RotoStroke::Tool::Clone &&
              document.strokes[0].points.size() == 2,
          text("A stroke is changed later, its points stay."));
    panel.setBrushTool(RotoStroke::Tool::Erase);
    check(panel.item() == -1 && document.strokes[0].tool == RotoStroke::Tool::Clone && panel.brush().tool == RotoStroke::Tool::Erase,
          text("Another tool is for the next stroke."));
}

void testPaintOverlay() {
    const ViewerMapping mapping({}, QSize(400, 200), QSize(800, 400));
    std::vector<RotoStroke> painted;
    int selected = -2;
    QPointF moved;
    QPointF source;
    PaintOverlay overlay({[&](const RotoStroke& stroke) { painted.push_back(stroke); }, [&](int stroke) { selected = stroke; },
                          [&](int, const QPointF& delta) { moved += delta; }, [&](int, const QPointF& at) { source = at; }});
    RotoStroke brush;
    brush.tool = RotoStroke::Tool::Clone;
    brush.size = 0.1F;
    overlay.setBrush(brush, true);
    // Where from, then the stroke: the source keeps its distance.
    overlay.press({100, 100}, mapping, Qt::ControlModifier);
    overlay.release({100, 100}, mapping);
    check(painted.empty(), text("Picking a source paints nothing."));
    overlay.press({300, 200}, mapping, {});
    overlay.move({340, 200}, mapping, {});
    overlay.move({340.5, 200}, mapping, {});
    check(std::abs(overlay.sourceOf({0.425, 0.5}).x() - 0.175) < 1e-6, text("The crosshair goes along."));
    overlay.release({340.5, 200}, mapping);
    require(painted.size() == 1, text("One stroke."));
    check(painted[0].points.size() == 2 && std::abs(painted[0].offsetX + 0.25F) < 1e-6F && std::abs(painted[0].offsetY + 0.25F) < 1e-6F,
          text("Its points, without those that add nothing, and the offset."));
    check(overlay.hover({10, 10}, mapping) && overlay.cursorAt({10, 10}, mapping) == Qt::CrossCursor, text("The brush follows the pointer."));
    // Editing: select, move, move the source.
    overlay.setStrokes(painted, -1);
    overlay.setBrush(brush, false);
    check(!overlay.press({700, 30}, mapping, {}), text("Beside every stroke."));
    require(overlay.press({320, 205}, mapping, {}) && selected == 0, text("On the stroke."));
    overlay.move({400, 205}, mapping, {});
    overlay.release({400, 205}, mapping);
    check(std::abs(moved.x() - 0.1) < 1e-9, text("It moves with the pointer."));
    require(overlay.press({100, 100}, mapping, {}), text("On its source."));
    overlay.move({120, 100}, mapping, {});
    overlay.release({120, 100}, mapping);
    check(std::abs(source.x() - 0.15) < 1e-9, text("The source moves alone."));
    QImage image(800, 400, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    overlay.paint(painter, mapping);
    painter.end();
    check(qAlpha(image.pixel(320, 200)) > 0 && qAlpha(image.pixel(108, 100)) > 0, text("Stroke and crosshair are drawn."));
}

void testViewerTools() {
    ViewerTools tools;
    QWidget host;
    QWidget* bar = tools.makeBar(&host);
    check(bar->isHidden() && !tools.paints(), text("No node, no tools."));
    const auto shown = [bar] {
        int count = 0;
        for (const QToolButton* button : bar->findChildren<QToolButton*>()) {
            count += button->isHidden() ? 0 : 1;
        }
        return count;
    };
    tools.setTarget(ViewerTools::Target::Strokes);
    check(!bar->isHidden() && shown() == 5 && tools.tool() == ViewerTools::Tool::Paint && tools.paints(), text("The brushes."));
    tools.setTarget(ViewerTools::Target::Focus);
    check(shown() == 2 && tools.tool() == ViewerTools::Tool::Edit, text("The focus picker, not on by itself."));
    tools.setTarget(ViewerTools::Target::Shapes);
    int changes = 0;
    QObject::connect(&tools, &ViewerTools::changed, [&] { ++changes; });
    tools.rippleAction()->trigger();
    check(shown() == 1 && tools.ripple() && changes == 1, text("Ripple Edit."));
}

void testCurveEditor() {
    KeyframeCurveEditor editor;
    editor.resize(516, 150); // 500 px of track
    editor.setRange(0, 100);
    KeyframeTrack track;
    track.set(0, 0.0F);
    track.set(50, 10.0F);
    track.set(99, 0.0F);
    editor.setTrack(track, 0.0F, 20.0F);
    editor.setChangedHandler([&](const KeyframeTrack& changed) { track = changed; });
    using Handle = KeyframeCurveEditor::Handle;
    KeyframeStrip strip;
    strip.resize(516, 34);
    strip.setRange(0, 100);
    check(std::abs(editor.handlePosition({Handle::Key, 1}).x() - strip.xOfFrame(50)) < 1e-6,
          text("Curves and key time line share one frame axis."));
    const auto drag = [&](const QPointF& from, const QPointF& to, Qt::KeyboardModifiers modifiers = {}) {
        QTest::mousePress(&editor, Qt::LeftButton, modifiers, from.toPoint());
        QMouseEvent move(QEvent::MouseMove, to, editor.mapToGlobal(to), Qt::NoButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(&editor, &move);
        QTest::mouseRelease(&editor, Qt::LeftButton, modifiers, to.toPoint());
    };
    const QPointF key = editor.handlePosition({Handle::Key, 1});
    drag(key, key + QPointF(50, 30));
    check(track.keys().size() == 3 && track.keys()[1].frame == 60 && track.keys()[1].value < 9.0F,
          text("A key moves in time and value."));
    editor.setTangents(1, KeyframeTangents::Flat);
    check(track.keys()[1].tangents == KeyframeTangents::Flat &&
              track.keys()[0].interpolation == KeyframeInterpolation::Bezier,
          text("Tangents turn both segments into curves."));
    const QPointF out = editor.handlePosition({Handle::Out, 1});
    drag(out, out + QPointF(0, 25), Qt::AltModifier);
    check(track.keys()[1].tangents == KeyframeTangents::Broken && track.keys()[1].inSlope == 0.0F &&
              track.keys()[1].outSlope < 0.0F,
          text("Alt breaks a tangent: the way in stays flat."));
    editor.setInterpolation(1, KeyframeInterpolation::Hold);
    check(track.valueAt(80) == track.keys()[1].value, text("Step holds the value."));
    QTest::mouseDClick(&editor, Qt::LeftButton, {}, QPoint(static_cast<int>(strip.xOfFrame(30)), 70));
    check(track.keys().size() == 4 && track.at(30), text("A double-click adds a key."));
    editor.removeKey(1);
    check(track.keys().size() == 3 && !track.at(30), text("A key is deleted."));
    editor.grab(); // paints
}

// What the graph shows is what the clip has, also after undo; and one curve
// that swings out of its range does not lock the other parameters.
void testPanelFollows() {
    EffectsPanel panel;
    panel.setTargets({});
    auto* graph = dynamic_cast<EffectNodeGraph*>(child<QWidget>(&panel, "effectNodeGraph"));
    require(graph != nullptr, text("the graph"));
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(EffectStack::instanceOf(QLatin1String(id))))].nodeId;
    };
    const int merge = add("scene3d.meshManager");
    int slot = 0;
    for (; slot < EffectCatalog::instance().find(QStringLiteral("scene3d.meshManager"))->inputList().shown; ++slot) {
        require(stack.connect(add("scene3d.mesh"), merge, stack.bestPort(stack.instances().back().nodeId, merge)), text("a mesh in the manager"));
    }
    const int more = add("scene3d.mesh");
    panel.setStack(stack);
    const int before = graph->wireCount();
    EffectStack wired = stack;
    require(wired.connect(more, merge, wired.bestPort(more, merge)), text("one input more"));
    panel.setStack(wired);
    check(graph->wireCount() == before + 1, text("a wire into the growing list is not shown"));
    panel.setStack(stack); // undo
    check(graph->wireCount() == before, text("a wire that was undone is still shown"));

    EffectStack curved;
    curved.append(QStringLiteral("blur.sharpen"));
    EffectInstance node = curved.instances().front();
    KeyframeTrack track;
    track.set({0, 0.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Broken, -1.0F, -1.0F});
    track.set({10, 0.0F, KeyframeInterpolation::Bezier, KeyframeTangents::Broken, 1.0F, 1.0F});
    require(track.valueAt(5) < 0.0F, text("a curve below the smallest radius"));
    EffectAnimation animation;
    animation.setTrack(0, track);
    curved.setNodeData(0, node.values, animation, nullptr);
    panel.setStack(curved);
    panel.selectNode(0);
    panel.setTime(5);
    auto* editor = descendant<EffectParameterEditor>(panel);
    const QList<QDoubleSpinBox*> boxes = editor->findChildren<QDoubleSpinBox*>();
    require(boxes.size() >= 2, text("two numbers"));
    const std::vector<float> values = panel.stack().instances().front().values;
    boxes.at(1)->setValue(0.5 * (boxes.at(1)->minimum() + boxes.at(1)->maximum()));
    check(panel.stack().instances().front().values != values, text("a parameter cannot be edited because the curve of another one leaves its range"));
}

void testLinksInPanel() {
    ParameterLinkDialog dialog(text("Radius"), {0, {}, 0}, {{4, text("Math #4")}});
    auto* expression = child<QLineEdit>(&dialog, "parameterLinkExpression");
    auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    expression->setText(QStringLiteral("value +"));
    check(!ok->isEnabled(), text("An invalid expression cannot be accepted."));
    expression->setText(QStringLiteral("value + frame"));
    child<QComboBox>(&dialog, "parameterLinkNode")->setCurrentIndex(1);
    check(ok->isEnabled() && dialog.link() == ParameterLink{0, QStringLiteral("value + frame"), 4},
          text("Expression and Math node make the link."));

    EffectsPanel panel;
    panel.setTargets({});
    const int blur = panel.addModule(QStringLiteral("blur.gaussian"), {});
    require(blur >= 0 && panel.setLink({0, QStringLiteral("frame*2"), 0}), text("Link a parameter."));
    check(child<QToolButton>(&panel, "link_radius")->toolTip().contains(QStringLiteral("frame*2")),
          text("The parameter shows what drives it."));
    // Pixel Math reports the error of its formula.
    const int math = panel.addModule(QStringLiteral("composite.math"), {});
    EffectStack stack = panel.stack();
    std::vector<float> custom = stack.instances()[static_cast<std::size_t>(math)].values;
    custom[0] = 8.0F;
    stack.setValues(math, custom);
    stack.setText(math, QStringLiteral("a + nope"));
    panel.setStack(stack);
    panel.selectNode(math);
    check(!panel.curvePlot()->isHidden() && panel.curvePlot()->message().contains(QStringLiteral("nope")),
          text("An invalid formula is explained."));
    const int mask = panel.addModule(QStringLiteral("mask.bezier"), {});
    check(!panel.roto()->isHidden() &&
              panel.editRoto(mask, [](RotoDocument& document, const RotoMotion&) { document.shapes[0].combine = ShapeCombine::Subtract; }) &&
              panel.stack().instances()[static_cast<std::size_t>(mask)].roto,
          text("The Roto node shows its shapes."));
    // Ripple in the viewer moves every key, the tools of the bar decide.
    ViewerTools tools;
    RotoEditor editor(panel, tools);
    panel.editRoto(mask, [](RotoDocument& document, const RotoMotion&) {
        document.shapes[0].toggleKey(0);
        document.shapes[0].toggleKey(20);
    });
    const auto poses = [&] { return panel.rotoDocument(mask)->shapes[0].poses(); };
    const auto before = poses();
    const ViewerMapping mapping({}, QSize(400, 200), QSize(800, 400));
    const auto drag = [&](const QPointF& by) {
        auto overlay = std::dynamic_pointer_cast<BezierOverlay>(editor.overlayFor(mask));
        require(overlay != nullptr, text("The handles of the shapes."));
        const QPointF at = overlay->handlePosition({BezierOverlay::Handle::Point, 0, 0}, mapping);
        overlay->press(at, mapping, {});
        overlay->move(at + by, mapping, {});
        overlay->release(at + by, mapping);
    };
    tools.setTarget(ViewerTools::Target::Shapes);
    tools.rippleAction()->setChecked(true);
    drag({80, 0});
    check(poses().size() == 2 && std::abs(poses()[0][0].x - before[0][0].x - 0.1F) < 1e-4F &&
              std::abs(poses()[1][0].x - before[1][0].x - 0.1F) < 1e-4F,
          text("Ripple moves the point at every key."));
    tools.rippleAction()->setChecked(false);
    drag({0, 40});
    check(std::abs(poses()[0][0].y - before[0][0].y - 0.1F) < 1e-4F && poses()[1][0].y == before[1][0].y, text("Without it only the key here."));
    // RotoPaint: painted in the viewer, into the node.
    const int paint = panel.addModule(QStringLiteral("composite.rotopaint"), {});
    panel.selectNode(paint);
    tools.setTarget(ViewerTools::Target::Strokes);
    const std::shared_ptr<ViewerOverlay> brush = editor.overlayFor(paint);
    brush->press({100, 100}, mapping, {});
    brush->move({200, 100}, mapping, {});
    brush->release({200, 100}, mapping);
    check(panel.rotoDocument(paint)->strokes.size() == 1 && panel.roto()->item() == 0, text("A stroke of the viewer."));
}

void testEffectsCanvas() {
    TimelineClip clip;
    clip.id = 1;
    clip.durationFrames = 10;
    auto graph = std::make_shared<EffectStack>();
    graph->append(QStringLiteral("blur.gaussian"));
    graph->setValues(0, {30.0F});
    clip.effects = graph;
    TimelineFrameLayers layers;
    layers.primary = &clip;
    TimelineComposer::Format format;
    format.timelineSize = QSize(1920, 1080);
    format.primarySize = QSize(3840, 1600);
    const auto radius = [](const FrameComposition& composition) {
        // 3 sigma of the first Gaussian pass; strides scale the taps.
        return composition.primary.effects.passes().front().parameters;
    };
    // Clip picture: px are source pixels in the viewer and in every export.
    const FrameComposition viewer =
        TimelineComposer::composeForViewer(layers, 0, 10, {}, format.primarySize, {}, false, format);
    const FrameComposition small = TimelineComposer::compose(layers, 0, 10, {}, QSize(960, 540), format);
    check(!viewer.effectsOnCanvas && radius(viewer) == radius(small), text("Clip picture: the output size is no factor."));
    // Timeline resolution: px are pixels of the format, whatever the raster is.
    const auto withRadius = [&](float pixels, const QSize& output) {
        graph->setValues(0, {pixels});
        return TimelineComposer::compose(layers, 0, 10, {}, output, format);
    };
    const auto near = [&](const FrameComposition& a, const FrameComposition& b) {
        const std::vector<float> p = radius(a);
        const std::vector<float> q = radius(b);
        return std::equal(p.begin(), p.end(), q.begin(), q.end(), [](float x, float y) { return std::abs(x - y) < 1e-3F; });
    };
    const FrameComposition source = withRadius(60.0F, QSize(1920, 1080));
    format.effectsOnCanvas = true;
    // 3840 px across 1920: the file keeps its raster, 30 px are 60 of its own,
    // at every output size.
    const FrameComposition canvas = withRadius(30.0F, QSize(1920, 1080));
    check(canvas.usesCanvas() && canvas.canvas == QSize(1920, 1080) && near(canvas, source) &&
              near(withRadius(30.0F, QSize(960, 540)), source),
          text("Timeline resolution: a large file blurs in its own pixels."));
    // A file no finer than the output: its raster is the output's.
    format.primarySize = QSize(640, 360);
    check(near(withRadius(30.0F, QSize(960, 540)), withRadius(15.0F, QSize(1920, 1080))),
          text("Timeline resolution: 30 px are 15 px at half the output size."));

    TimelineSettings settings;
    check(!settings.effectsOnCanvas && !TimelineSettings::fromJson({}).effectsOnCanvas, text("Older projects: clip picture"));
    settings.effectsOnCanvas = true;
    TimelineSettingsPage page(settings);
    check(TimelineSettings::fromJson(page.settings().toJson()).effectsOnCanvas, text("The setting is edited and saved."));
}

void testMainWindow() {
    MainWindow window;
    auto* timeline = descendant<TimelineWidget>(window);
    auto* panel = descendant<EffectsPanel>(window);
    require(timeline && panel, text("Timeline and Effects page exist."));
    require(timeline->addCompositionClip(fxtest::FirstVideoTrack, 0) >= 0, text("Add a composition clip."));
    timeline->seekToFrame(5);
    QApplication::processEvents();
    const auto graph = [&] {
        const auto& effects = timeline->clips().front().effects;
        return effects ? *effects : EffectStack();
    };
    QAction* undo = window.findChild<QAction*>(QStringLiteral("undoAction"));
    QAction* redo = window.findChild<QAction*>(QStringLiteral("redoAction"));
    require(undo && redo, text("Undo and Redo are in the Edit menu."));
    require(panel->addModule(QStringLiteral("blur.gaussian"), {40, 40}) == 0, text("Add a node."));
    const EffectStack added = graph();
    require(added.size() == 1, text("The clip got the node."));
    undo->trigger();
    check(graph().isEmpty() && panel->stack().isEmpty(), text("Undo removes the added node, clip and panel."));
    redo->trigger();
    check(graph() == added && panel->stack().size() == 1, text("Redo brings it back."));

    using Precision = VulkanWorkingPrecision;
    window.findChild<QAction*>(QStringLiteral("precision_32f"))->trigger();
    check(VulkanVideoSettings::workingPrecision() == Precision::Rgba32F, text("Viewer precision 32F"));
    window.findChild<QAction*>(QStringLiteral("precision_16f"))->trigger();
    check(VulkanVideoSettings::workingPrecision() == Precision::Rgba16F, text("Viewer precision 16F"));
    window.findChild<QAction*>(QStringLiteral("precision_auto"))->trigger();
    check(VulkanVideoSettings::workingPrecision() == Precision::Rgba8, text("Automatic follows 8 bit."));
}

// The notice over the picture (AI engine starting) and that it goes away.
void testViewerNotice() {
    ImageViewer viewer;
    viewer.resize(480, 270);
    QImage picture(480, 270, QImage::Format_RGB32);
    picture.fill(Qt::darkGreen);
    viewer.setImage(picture);
    const QImage plain = viewer.grab().toImage();
    viewer.setNotice(QStringLiteral("Initializing AI engine…"));
    const QImage noted = viewer.grab().toImage();
    check(noted != plain && noted.copy(0, 0, 480, 100) == plain.copy(0, 0, 480, 100),
          text("The notice covers the middle of the picture only."));
    viewer.setNotice({});
    check(viewer.grab().toImage() == plain, text("Nothing of it stays."));
}

// Playback through a matting node, in the real window: it runs on with the
// switch off and waits for the first matte with it on; the clip says how its
// alpha is stored and Media In can say otherwise.
void testAnalysisPlayback(const QString& folder) {
    const QString path = folder + QStringLiteral("/clip.mov");
    {
        ExportFormat format;
        format.codec = ExportCodec::ProRes4444;
        format.resolution = QSize(640, 360);
        format = format.normalized();
        FFmpegVideoEncoder encoder;
        QString error;
        require(encoder.open(path, format, FrameRate(24, 1), false, &error), error);
        QImage image(640, 360, QImage::Format_RGBA64);
        for (int i = 0; i < 96; ++i) {
            image.fill(QColor(100 + i, 130, 90));
            require(encoder.encodeVideoFrame(image, i, &error), error);
        }
        require(encoder.finish(&error), error);
    }
    // Premultiplied with black in the header of the file.
    QFile movie(path);
    require(movie.open(QIODevice::ReadWrite), text("Movie"));
    const qsizetype header = movie.readAll().lastIndexOf("vmhd");
    require(header > 0 && movie.seek(header + 8) && movie.write("\x01\x02", 2) == 2, text("Graphics mode"));
    movie.close();

    MainWindow window;
    window.resize(1200, 800);
    window.show();
    auto* timeline = descendant<TimelineWidget>(window);
    auto* panel = descendant<EffectsPanel>(window);
    window.importMediaPaths({path});
    QJsonObject clip;
    clip.insert(QStringLiteral("source"), path);
    clip.insert(QStringLiteral("trackId"), fxtest::FirstVideoTrack);
    clip.insert(QStringLiteral("startFrame"), 0);
    clip.insert(QStringLiteral("durationFrames"), 96);
    clip.insert(QStringLiteral("sourceStartFrame"), 0);
    require(timeline->loadClips(QJsonArray{clip}), text("Clip on the timeline"));
    timeline->seekToFrame(0);
    QTest::qWait(200);

    // The alpha of the file reaches the graph: premultiplied into Media Out.
    auto* alpha = panel->findChild<QComboBox*>(QStringLiteral("mediaInAlpha"));
    require(alpha, text("Media In has an Alpha Mode."));
    check(alpha->isVisibleTo(panel) && alpha->currentIndex() == 0, text("It is shown without a selected node, on Auto."));
    alpha->setCurrentIndex(static_cast<int>(AlphaSetting::Straight));
    require(!timeline->clips().empty() && timeline->clips().front().effects, text("The clip has the setting."));
    check(timeline->clips().front().effects->mediaInAlpha() == AlphaSetting::Straight, text("The clip keeps it."));

    require(panel->addModule(QStringLiteral("key.ai"), {40, 40}) == 0, text("AI Core Matte"));
    check(!alpha->isVisibleTo(panel), text("A selected node shows its own parameters."));
    // Wired between the clip and the output.
    EffectStack graph = timeline->clips().front().effects ? *timeline->clips().front().effects : EffectStack();
    require(graph.size() == 1, text("The clip has the node."));
    const int node = graph.instances()[0].nodeId;
    require(graph.connect(EffectStack::MediaIn, node) && graph.connect(node, EffectStack::MediaOut), text("Wires"));
    timeline->setClipEffects(timeline->clips().front().id, std::make_shared<const EffectStack>(graph));
    auto* wait = window.findChild<QAction*>(QStringLiteral("waitForAnalyses"));
    require(wait && !wait->isChecked(), text("Waiting is off at first."));
    const auto play = [&](bool waiting) {
        wait->setChecked(waiting);
        timeline->seekToFrame(waiting ? 50 : 0);
        const int start = timeline->playheadFrame();
        timeline->togglePlayback();
        QElapsedTimer timer;
        timer.start();
        int holds = 0;
        double longest = 0.0;
        bool held = false;
        while (timer.elapsed() < 20000 && timeline->playheadFrame() < start + 24) {
            QElapsedTimer turn;
            turn.start();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            longest = std::max(longest, static_cast<double>(turn.nsecsElapsed()) * 1e-6);
            holds += timeline->isPlaybackHeld() && !held ? 1 : 0;
            held = timeline->isPlaybackHeld();
            QThread::msleep(1);
        }
        const int moved = timeline->playheadFrame() - start;
        std::printf("playback with AI Core Matte, %s: %d frames in %lld ms, %d holds, longest event turn %.1f ms\n",
                    waiting ? "waiting" : "running on", moved, static_cast<long long>(timer.elapsed()), holds, longest);
        if (timeline->isPlaying() || timeline->isPlaybackHeld()) {
            timeline->togglePlayback();
        }
        check(moved >= 24, text("The playback gets there."));
        check(waiting || holds == 0, text("Without the switch nothing waits."));
        check(!waiting || holds > 0, text("With the switch the first matte is waited for."));
        check(!timeline->isPlaybackHeld(), text("Stopping ends the hold."));
    };
    play(false);
    // Large mattes take longer than a frame lasts: there is something to wait for.
    std::vector<float> values = graph.instances()[0].values;
    values[0] = 2048.0F;
    graph.setValues(0, values);
    timeline->setClipEffects(timeline->clips().front().id, std::make_shared<const EffectStack>(graph));
    play(true);
    wait->setChecked(false);
}

} // namespace

int main(int argc, char* argv[]) {
    // Settings of the test never touch the user's.
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    testBezierOverlay();
    testRotoPanel();
    testPaintOverlay();
    testViewerTools();
    testCurveEditor();
    testPanelFollows();
    testLinksInPanel();
    testEffectsCanvas();
    testMainWindow();
    testViewerNotice();
    testAnalysisPlayback(settings.path());
    return fxtest::finish("node_tools_ui_tests");
}
