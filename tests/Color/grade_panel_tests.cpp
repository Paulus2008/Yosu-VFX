#include "Suites.h"

#include "App/Color/ColorPanel.h"
#include "App/Color/Curves/CurveEditor.h"
#include "App/Color/GradeTools.h"
#include "App/Color/Stages/StageStrip.h"
#include "App/Viewer/FrameGrabber.h"
#include "App/Viewer/ViewerOverlay.h"
#include "Support/TestCheck.h"
#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Grading/ShotMatch.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cmath>

using namespace fxtest;

namespace {

using Kind = GradeWindow::Kind;
using Tool = ColorPanel::Tool;

// Two halves: a warm and a blue one; `gain` over all.
QImage halves(float gain, const QSize& size = {64, 36}) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const float light = gain * (0.3F + 0.7F * static_cast<float>(y) / static_cast<float>(size.height()));
            const bool warm = x < size.width() / 2;
            const float pixel[4] = {light * (warm ? 0.8F : 0.05F), light * (warm ? 0.4F : 0.1F), light * (warm ? 0.2F : 0.6F), 1.0F};
            std::copy(pixel, pixel + 4, row + 4 * x);
        }
    }
    return image;
}

// The panel over one clip as the main window keeps it: every report is stored and
// shown again.
struct Desk {
    ColorPanel panel;
    ColorGrade stored;
    GradeMoment moment;
    int reports = 0;
    QString said;
    int clip = 1;
    QImage picture = halves(1.0F);
    bool decoded = true;
    EffectStack graph;
    std::unique_ptr<GradeTools> tools;
    std::unique_ptr<FrameGrabber> grabber = std::make_unique<FrameGrabber>(nullptr);

    explicit Desk(const QString& looks) : panel(nullptr, looks) {
        moment.sourceFrame = 10;
        moment.frameCount = 100;
        moment.trackers = {{7, QStringLiteral("Camera Tracker #7")}};
        panel.setChangedHandler([this](const ColorGrade& grade) {
            ++reports;
            stored = grade;
            panel.setGrade(stored, moment);
        });
        ClipTargets targets;
        targets.currentClipId = 1;
        panel.setTargets(targets);
        panel.setGrade(stored, moment);
        GradeTools::Host host;
        host.clip = [this] { return clip; };
        host.clipName = [] { return QStringLiteral("A001, frame 10"); };
        host.compose = [this](const ColorGrade& grade) -> std::optional<ExportComposition> {
            if (!decoded) {
                return std::nullopt;
            }
            ExportComposition frame;
            frame.primary = {nullptr, picture, true};
            frame.composition.canvas = picture.size();
            frame.composition.primary.grade = grade.chain(place());
            return frame;
        };
        host.color = [] { return ColorTransformRequest(); };
        host.linear = [this] { return moment.linear; };
        host.frame = [this] { return place(); };
        host.message = [this](const QString& text) { said = text; };
        tools = std::make_unique<GradeTools>(panel, *grabber, std::move(host));
        panel.resize(1100, 500);
        panel.show();
        QApplication::processEvents();
    }
    ~Desk() { grabber.reset(); } // before the tools

    GradeFrame place() const {
        GradeFrame frame;
        frame.context.sourceFrame = moment.sourceFrame;
        frame.context.pictureSize = picture.size();
        frame.context.pictureAspect = 16.0F / 9.0F;
        frame.graph = &graph;
        frame.linear = moment.linear;
        return frame;
    }
    void at(std::int64_t frame) {
        moment.sourceFrame = frame;
        panel.setGrade(stored, moment);
    }
    const GradeStage& stage() const { return stored.stages[static_cast<std::size_t>(panel.stage())]; }
    template <typename T>
    T* child(const char* name) {
        auto* found = panel.findChild<T*>(QLatin1String(name));
        require(found != nullptr, QStringLiteral("missing: %1").arg(QLatin1String(name)));
        return found;
    }
    void set(const char* row, double value) { child<QWidget>(row)->findChild<QDoubleSpinBox*>()->setValue(value); }
    double shown(const char* row) { return child<QWidget>(row)->findChild<QDoubleSpinBox*>()->value(); }
    void choose(const char* combo, int data) {
        auto* box = child<QComboBox>(combo);
        box->setCurrentIndex(box->findData(data));
        emit box->activated(box->currentIndex());
    }
    void click(const char* button) { child<QAbstractButton>(button)->click(); }
};

void testStages(const QString& looks) {
    Desk desk(looks);
    auto* strip = static_cast<StageStrip*>(desk.child<QWidget>("gradeStages"));
    desk.set("parameter_exposure", 1.0);
    check(desk.reports == 1 && desk.stored.stages.size() == 1 && desk.stage().correction.exposureStops == 1.0F, "one change, one report");
    desk.click("gradeStageSerial");
    check(desk.stored.stages.size() == 2 && desk.panel.stage() == 1 && desk.shown("parameter_exposure") == 0.0, "a new stage is chosen and neutral");
    desk.set("parameter_saturation", 0.5);
    desk.click("gradeStageParallel");
    desk.set("parameter_contrast", 1.5);
    check(desk.stored.stages.size() == 3 && desk.stored.stages[2].parallel && desk.stored.stages[1].correction.saturation == 0.5F &&
              desk.stored.stages[1].correction.contrast == 1.0F && desk.stored.stages[2].correction.contrast == 1.5F, "each stage has its own values");
    QApplication::processEvents(); // the layout follows
    // Beside each other: below in the strip, in one column.
    check(strip->boxOf(1).left() == strip->boxOf(2).left() && strip->boxOf(2).top() > strip->boxOf(1).bottom() &&
              strip->boxOf(0).right() < strip->boxOf(1).left() && strip->rect().contains(strip->boxOf(2)), "the strip shows how they are wired");
    // A serial stage goes behind the whole group.
    desk.panel.selectStage(1);
    desk.click("gradeStageSerial");
    check(desk.panel.stage() == 3 && !desk.stored.stages[3].parallel && desk.stored.stages[2].parallel, "behind the parallel ones");
    const int reports = desk.reports;
    QTest::mouseClick(strip, Qt::LeftButton, {}, strip->boxOf(0).center());
    check(desk.panel.stage() == 0 && desk.reports == reports && desk.shown("parameter_exposure") == 1.0, "choosing is no change");
    const QRect box = strip->boxOf(0);
    QTest::mouseClick(strip, Qt::LeftButton, {}, {box.left() + box.height() / 2, box.center().y()});
    check(!desk.stored.stages[0].enabled && desk.stored.stages[0].correction.exposureStops == 1.0F, "the dot switches it off");
    strip->rename(0, QStringLiteral("  Balance "));
    check(desk.stored.stages[0].name == QLatin1String("Balance"), "a name without blanks around it");
    // The first of a group goes: the next takes its place.
    strip->remove(1);
    check(desk.stored.stages.size() == 3 && !desk.stored.stages[1].parallel && desk.stored.stages[1].correction.contrast == 1.5F, "the group stays where it was");
    strip->remove(0);
    strip->remove(0);
    check(desk.stored.stages.size() == 1 && !desk.child<QToolButton>("gradeStageRemove")->isEnabled(), "the last one stays");
    strip->remove(0);
    strip->remove(99);
    strip->toggle(-1);
    check(desk.stored.stages.size() == 1, "nothing to remove");
    for (int i = 0; i < ColorGrade::MaximumStages + 5; ++i) {
        strip->add(i % 2 == 0);
    }
    check(static_cast<int>(desk.stored.stages.size()) == ColorGrade::MaximumStages && !desk.child<QToolButton>("gradeStageSerial")->isEnabled() &&
              !desk.panel.addStage({}), "no more than fit");
    desk.click("colorGradeReset");
    check(desk.stored == ColorGrade() && desk.panel.stage() == 0, "back to one neutral stage");
    // No clip: nothing is reported.
    const int before = desk.reports;
    desk.panel.setTargets({});
    desk.set("parameter_exposure", 2.0);
    check(desk.reports == before && desk.shown("parameter_exposure") == 0.0 && !desk.panel.addStage({}), "nothing without a clip");
}

void testCurves(const QString& looks) {
    Desk desk(looks);
    desk.panel.showTool(Tool::Curves);
    QApplication::processEvents();
    auto* editor = static_cast<CurveEditor*>(desk.child<QWidget>("gradeCurveEditor"));
    const auto place = [&](float x, float y) { return editor->positionOf({x, y}).toPoint(); };
    QTest::mousePress(editor, Qt::LeftButton, {}, place(0.5F, 0.5F));
    QTest::mouseMove(editor, place(0.5F, 0.7F));
    QMouseEvent drag(QEvent::MouseMove, place(0.5F, 0.7F), editor->mapToGlobal(QPointF(place(0.5F, 0.7F))), Qt::NoButton, Qt::LeftButton, {});
    QApplication::sendEvent(editor, &drag);
    QTest::mouseRelease(editor, Qt::LeftButton, {}, place(0.5F, 0.7F));
    const GradeCurves::Points& points = desk.stage().curves.points(GradeCurveKind::Luma);
    check(points.size() == 3 && std::abs(points[1].x - 0.5F) < 0.02F && std::abs(points[1].y - 0.7F) < 0.02F, "press and drag make a point");
    check(desk.child<QToolButton>("gradeCurve_0")->font().bold() && !desk.child<QToolButton>("gradeCurve_1")->font().bold(), "the button says which curves work");
    const float height = points[1].y;
    QTest::keyClick(editor, Qt::Key_Up);
    check(desk.stage().curves.points(GradeCurveKind::Luma)[1].y > height, "arrow keys nudge it");
    QTest::mouseClick(editor, Qt::RightButton, {}, editor->positionOf(desk.stage().curves.points(GradeCurveKind::Luma)[1]).toPoint());
    check(desk.stage().curves.isIdentity(), "a right click removes it");
    // A curve by hue, then back.
    desk.click("gradeCurve_5");
    check(editor->kind() == GradeCurveKind::HueSaturation && desk.stage().curves.isIdentity(), "looking at a curve changes nothing");
    const GradeCurves::Point first = desk.stage().curves.points(GradeCurveKind::HueSaturation)[1];
    QTest::mousePress(editor, Qt::LeftButton, {}, place(first.x, first.y));
    QMouseEvent lower(QEvent::MouseMove, place(first.x, 0.2F), editor->mapToGlobal(QPointF(place(first.x, 0.2F))), Qt::NoButton, Qt::LeftButton, {});
    QApplication::sendEvent(editor, &lower);
    QTest::mouseRelease(editor, Qt::LeftButton, {}, place(first.x, 0.2F));
    check(!desk.stage().curves.isNeutral(GradeCurveKind::HueSaturation) && desk.stage().isActive(), "saturation by hue");
    desk.click("gradeCurveReset");
    check(desk.stored == ColorGrade(), "reset of the curve that is shown");
}

void testWindow(const QString& looks) {
    Desk desk(looks);
    desk.panel.showTool(Tool::Window);
    check(!desk.tools->overlay(), "no window: no handles");
    desk.choose("gradeWindowKind", static_cast<int>(Kind::Circle));
    const std::shared_ptr<ViewerOverlay> overlay = desk.tools->overlay();
    require(desk.stage().window.kind() == Kind::Circle && overlay, "a circle with handles");
    const ViewerMapping mapping({}, desk.picture.size() * 10, QSize(640, 360));
    // Drag its middle: the value changes, the overlay stays the same one.
    const auto value = [&](int index) { return desk.stage().window.node()->valuesAt(desk.moment.sourceFrame)[static_cast<std::size_t>(index)]; };
    const auto drag = [&](ViewerOverlay& handles, const QPointF& from, const QPointF& to) {
        require(handles.press(mapping.fromNormalized(from), mapping, {}), "a place to grab");
        handles.move(mapping.fromNormalized(to), mapping, {});
        handles.release(mapping.fromNormalized(to), mapping);
    };
    drag(*overlay, {0.5, 0.5}, {0.6, 0.4});
    check(std::abs(value(MaskValues::CenterX) - 0.6F) < 1e-3F && std::abs(value(MaskValues::CenterY) - 0.4F) < 1e-3F &&
              std::abs(desk.shown("parameter_windowX") - 0.6) < 1e-3, "the window follows the handle, the values follow the window");
    check(desk.tools->overlay() == overlay, "a drag goes on");
    // Keys: the whole window at two places.
    desk.click("gradeKeyToggle");
    check(desk.stage().window.hasKey(10) && desk.stored.isAnimated(), "the first key");
    desk.at(30);
    desk.set("parameter_windowX", 0.2);
    check(desk.stage().window.hasKey(30), "a change elsewhere makes a key");
    desk.at(20);
    check(std::abs(desk.shown("parameter_windowX") - 0.4) < 2e-3 && !desk.stage().window.hasKey(20), "between them half way");
    desk.at(30);
    desk.click("gradeKeyToggle");
    check(!desk.stage().window.hasKey(30) && desk.stage().window.hasKey(10), "a key can go again");
    desk.child<QCheckBox>("gradeWindowOutside")->setChecked(true);
    check(desk.stage().window.node()->valuesAt(30)[static_cast<std::size_t>(MaskValues::invertOf(desk.stage().window.node()->effectId))] == 1.0F, "outside");
    desk.choose("gradeWindowTracker", 7);
    check(desk.stage().window.tracker == 7, "follows the tracker of the clip");
    desk.moment.trackers.clear();
    desk.panel.setGrade(desk.stored, desk.moment);
    check(desk.child<QComboBox>("gradeWindowTracker")->currentData().toInt() == 7, "a tracker that is gone is still named");
    // Rows of what a shape has.
    desk.choose("gradeWindowKind", static_cast<int>(Kind::Gradient));
    check(desk.child<QWidget>("parameter_windowRotation")->isEnabled() && !desk.child<QWidget>("parameter_windowWidth")->isEnabled(), "a gradient has no width");
    const std::shared_ptr<ViewerOverlay> line = desk.tools->overlay();
    require(line && line != overlay, "handles of the gradient");
    drag(*line, {0.5, 0.5}, {0.5, 0.7});
    check(std::abs(value(MaskValues::CenterY) - 0.7F) < 1e-3F, "its line moves");
    // The path: a point of the ellipse it begins with.
    desk.choose("gradeWindowKind", static_cast<int>(Kind::Path));
    const std::shared_ptr<ViewerOverlay> path = desk.tools->overlay();
    require(path != nullptr, "handles of the path");
    const auto shape = [&] { return desk.stage().window.path()->shown(desk.moment.sourceFrame, RotoMotion()).shapes.front(); };
    const BezierPoint point = shape().points.front();
    drag(*path, {static_cast<double>(point.x), static_cast<double>(point.y)}, {static_cast<double>(point.x) + 0.05, static_cast<double>(point.y)});
    check(std::abs(shape().points.front().x - point.x - 0.05F) < 2e-3F, "a point of the path moves");
    desk.panel.showTool(Tool::Primaries);
    check(!desk.tools->overlay(), "handles only with the tool");
}

void testPicking(const QString& looks) {
    Desk desk(looks);
    const auto wait = [&](const std::function<bool()>& done, const char* what) { check(QTest::qWaitFor(done, 8000), QLatin1String(what)); };
    // The first stage swaps nothing the second must not see: it is picked behind it.
    desk.set("parameter_exposure", 1.0);
    desk.click("gradeStageSerial");
    desk.panel.showTool(Tool::Qualifier);
    check(!desk.tools->overlay(), "no picker unless it is asked for");
    desk.click("gradePick");
    const std::shared_ptr<ViewerOverlay> overlay = desk.tools->overlay();
    require(overlay != nullptr, "the picker");
    const ViewerMapping mapping({}, desk.picture.size(), QSize(640, 360));
    check(!overlay->press({-20.0, 5.0}, mapping, {}), "nothing beside the picture");
    check(overlay->press(mapping.fromNormalized({0.25, 0.5}), mapping, {}), "a click");
    wait([&] { return desk.stage().qualifier.enabled; }, "the key is made of the colour");
    const GradeQualifier key = desk.stage().qualifier;
    GradeQualifier direct;
    const float* p = reinterpret_cast<const float*>(desk.picture.constScanLine(18)) + 4 * 16;
    direct.pick({{2.0F * p[0], 2.0F * p[1], 2.0F * p[2]}}, true, false);
    check(key.hueOn && std::abs(key.hue - direct.hue) < 0.01F && key.luma.low < direct.luma.high && std::abs(key.luma.low - direct.luma.low) < 0.05F,
          QStringLiteral("of what the stage before makes: hue %1 / %2, low %3 / %4").arg(key.hue).arg(direct.hue).arg(key.luma.low).arg(direct.luma.low));
    desk.click("gradePickAdd");
    desk.tools->pick({0.75, 0.5});
    wait([&] { return desk.stage().qualifier.hueWidth > key.hueWidth; }, "another colour widens it");
    // Low and high never cross.
    desk.set("parameter_keyLumaHigh", 0.3);
    desk.set("parameter_keyLumaLow", 0.6);
    check(desk.stage().qualifier.luma.low <= desk.stage().qualifier.luma.high, "a range stays one");
    // The picture is not there yet, then the clip is another one.
    desk.decoded = false;
    const GradeQualifier kept = desk.stage().qualifier;
    desk.click("gradePick");
    desk.tools->pick({0.25, 0.5});
    QTest::qWait(200);
    check(desk.stage().qualifier == kept, "waits for the picture");
    desk.decoded = true;
    desk.clip = 2;
    QTest::qWait(400);
    check(desk.stage().qualifier == kept, "another clip meanwhile: dropped");
    desk.clip = 1;
    desk.panel.showTool(Tool::Curves);
    check(!desk.tools->overlay() && desk.panel.qualifier()->pick() == QualifierPage::Pick::Off, "another tool ends picking");
}

void testTables(const QString& looks, const QString& directory) {
    Desk desk(looks);
    const auto wait = [&](const std::function<bool()>& done, const char* what) { check(QTest::qWaitFor(done, 8000), QLatin1String(what)); };
    desk.set("parameter_saturation", 0.4);
    desk.panel.showTool(Tool::Lut);
    const QString path = directory + QStringLiteral("/desaturated.cube");
    desk.tools->exportTable(path, 17);
    wait([&] { return !desk.said.isEmpty(); }, "a word about the file");
    check(QFile::exists(path), desk.said);
    QString error;
    require(desk.panel.lut()->importTable(path, &error), error);
    check(desk.stage().lut.table && desk.stage().lut.table->size() == 17 && desk.stage().lut.code == LutCode::AcesCct &&
              desk.child<QLabel>("gradeLutName")->text().contains(QStringLiteral("17")), "in again, with the code it says");
    check(!desk.panel.lut()->importTable(directory + QStringLiteral("/none.cube"), &error) && !error.isEmpty() && desk.stage().lut.table, "a missing file changes nothing");
    desk.click("gradeLutRemove");
    check(!desk.stage().lut.table, "removed");
    desk.said.clear();
    desk.tools->exportTable(directory + QStringLiteral("/no/such/folder/x.cube"), 17);
    wait([&] { return !desk.said.isEmpty(); }, "a word about a file that could not be written");

    // Shot match: the picture of now is the reference, a darker one follows.
    desk.click("colorGradeReset");
    check(!desk.child<QPushButton>("gradeMatchApply")->isEnabled(), "nothing to match to yet");
    desk.click("gradeMatchTake");
    wait([&] { return desk.child<QPushButton>("gradeMatchApply")->isEnabled(); }, "a reference");
    check(desk.child<QLabel>("gradeMatchReference")->text().contains(QStringLiteral("A001")), "with the name of the shot");
    const QImage reference = desk.picture;
    desk.picture = halves(0.4F);
    const float before = ShotMatch::difference(desk.picture, reference, true);
    desk.click("gradeMatchApply");
    wait([&] { return desk.stored != ColorGrade(); }, "a stage that matches");
    const float after = ShotMatch::difference(desk.stored.chain(desk.place()).applyReference(desk.picture), reference, true);
    check(desk.stored.stages.size() == 1 && !desk.stage().name.isEmpty() && after < 0.1F * before,
          QStringLiteral("distance %1 before, %2 after").arg(before).arg(after));
}

} // namespace

void colortests::testGradePanel() {
    QTemporaryDir directory;
    const QString looks = directory.filePath(QStringLiteral("looks.json"));
    testStages(looks);
    testCurves(looks);
    testWindow(looks);
    testPicking(looks);
    testTables(looks, directory.path());
}
