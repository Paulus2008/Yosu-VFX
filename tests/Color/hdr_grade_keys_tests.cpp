// Keys of every grading tool: their numbers, the picture, the Color page, what
// moves with a clip. (The HDR viewer, video outputs and control surfaces are
// checked in files of their own, see main.)

#include "HdrSuites.h"

#include "App/Color/ColorPanel.h"
#include "App/Effects/KeyframeStrip.h"
#include "backend/Color/CubeLut.h"
#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "../Support/TestCheck.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <cstdio>
#include <random>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }
bool near(double a, double b, double tolerance = 1.0e-4) { return std::abs(a - b) <= tolerance; }

using Mode = KeyframeInterpolation;

GradeStage exposed(float stops) {
    GradeStage stage;
    stage.correction.exposureStops = stops;
    return stage;
}

void numbers() {
    GradeStage stage = exposed(1.0F);
    check(!stage.hasKeys() && stage.at(5) == stage, text("Without keys nothing changes."));
    stage.toggleKey(GradePart::Correction, 0);
    GradeStage next = stage.at(100);
    next.correction.exposureStops = 3.0F;
    next.correction.lift = {0.1F, 0.0F, -0.1F};
    stage.edit(next, 100);
    check(stage.keyFrames(GradePart::Correction) == std::vector<std::int64_t>({0, 100}), text("An edit elsewhere makes a key."));
    check(near(stage.at(-5).correction.exposureStops, 1.0) && near(stage.at(0).correction.exposureStops, 1.0) && near(stage.at(50).correction.exposureStops, 2.0) &&
              near(stage.at(500).correction.exposureStops, 3.0) && near(stage.at(50).correction.lift[0], 0.05),
          text("Before, between, behind: %1").arg(static_cast<double>(stage.at(50).correction.exposureStops)));
    check(stage.at(25).correction.exposureStops < 1.4F && stage.at(1).correction.exposureStops > 1.0F, text("Smooth at its ends"));
    // Exactly what a KeyframeTrack makes of one of its numbers.
    std::mt19937 random(4);
    for (const Mode mode : {Mode::Bezier, Mode::Linear, Mode::EaseInOut, Mode::Hold}) {
        GradeStage many;
        KeyframeTrack track;
        for (std::int64_t frame = 3; frame < 400; frame += 7 + static_cast<std::int64_t>(random() % 60)) {
            const float value = static_cast<float>(random() % 1000) / 250.0F - 2.0F;
            many.toggleKey(GradePart::Correction, frame);
            many.edit(exposed(value), frame);
            many.setInterpolation(GradePart::Correction, frame, mode);
            track.set(frame, value, mode);
        }
        bool same = true;
        for (std::int64_t frame = -10; frame < 420; ++frame) {
            same = same && near(many.at(frame).correction.exposureStops, track.valueAt(frame), 1.0e-5);
        }
        check(same, text("Interpolation %1 is that of a track.").arg(keyframeInterpolationId(mode)));
    }
    // Moved, not past its neighbours; the last key leaves its value.
    stage.moveKey(GradePart::Correction, 100, -20);
    check(stage.keyFrames(GradePart::Correction) == std::vector<std::int64_t>({0, 1}), text("A key stays behind the one before it."));
    stage.toggleKey(GradePart::Correction, 0);
    stage.toggleKey(GradePart::Correction, 1);
    check(!stage.hasKeys() && near(stage.correction.exposureStops, 3.0), text("Without keys: as it was at the last."));

    // Hue the short way round.
    GradeStage keyed;
    keyed.qualifier.enabled = true;
    keyed.qualifier.hue = 0.95F;
    keyed.toggleKey(GradePart::Qualifier, 0);
    next = keyed.at(10);
    next.qualifier.hue = 0.05F;
    next.qualifier.blur = 40.0F;
    keyed.edit(next, 10);
    const float middle = keyed.at(5).qualifier.hue;
    check((middle < 0.001F || middle > 0.999F) && near(keyed.at(5).qualifier.blur, 20.0), text("Hue across red: %1").arg(static_cast<double>(middle)));
    // Switches are no numbers: they hold everywhere.
    next = keyed.at(7);
    next.qualifier.invert = true;
    keyed.edit(next, 7);
    check(keyed.at(0).qualifier.invert && keyed.keyFrames(GradePart::Qualifier).size() == 2, text("A switch makes no key."));

    // Curves: the same points wander, others are mixed.
    GradeStage curved;
    curved.curves.insert(GradeCurveKind::Luma, {0.4F, 0.3F});
    curved.toggleKey(GradePart::Curves, 0);
    next = curved.at(20);
    next.curves.move(GradeCurveKind::Luma, 1, {0.6F, 0.7F});
    curved.edit(next, 20);
    const GradeCurves::Points between = curved.at(10).curves.points(GradeCurveKind::Luma);
    require(between.size() == 3, text("Three points"));
    check(near(between[1].x, 0.5) && near(between[1].y, 0.5), text("A point wanders."));
    next = curved.at(40);
    next.curves.insert(GradeCurveKind::Luma, {0.2F, 0.1F});
    next.curves.insert(GradeCurveKind::HueSaturation, {0.55F, 0.9F});
    curved.edit(next, 40);
    curved.setInterpolation(GradePart::Curves, 20, Mode::Linear);
    const GradeStage mixed = curved.at(30);
    for (const float x : {0.05F, 0.2F, 0.35F, 0.6F, 0.9F}) {
        const float expected = 0.5F * (curved.at(20).curves.valueAt(GradeCurveKind::Luma, x) + curved.at(40).curves.valueAt(GradeCurveKind::Luma, x));
        check(near(mixed.curves.valueAt(GradeCurveKind::Luma, x), expected, 0.01), text("Mixed at %1").arg(static_cast<double>(x)));
    }

    // Saved and read, also damaged.
    ColorGrade grade;
    grade.stages = {stage, keyed, curved, exposed(0.5F)};
    grade.stages[3].toggleKey(GradePart::Correction, 12);
    const QByteArray json = QJsonDocument(grade.toJson()).toJson(QJsonDocument::Compact);
    const ColorGrade back = ColorGrade::fromJson(QJsonDocument::fromJson(json).object());
    check(back == grade, text("A project keeps the keys."));
    const QJsonArray broken = QJsonDocument::fromJson(R"([[5,"bezier",[1]],"x",[7],[9,"?",[]],[5,"hold",[2]],[1,"linear",["a",1e99]]])").array();
    const GradeKeys read = GradeKeys::fromJson(broken);
    check(read.keys().size() == 2 && read.keys()[0].frame == 1 && read.keys()[0].values == std::vector<float>({0.0F, 0.0F}) && read.keys()[1].values == std::vector<float>({2.0F}),
          text("Damaged keys: %1").arg(read.keys().size()));
}

// What moves with a clip.
void moves() {
    GradeStage stage = exposed(0.0F);
    stage.toggleKey(GradePart::Correction, 0);
    stage.edit(exposed(2.0F), 48);
    stage.window = GradeWindow::of(GradeWindow::Kind::Circle);
    stage.window.toggleKey(24);
    ColorGrade grade;
    grade.stages = {stage};
    check(grade.isAnimated() && grade.isTimeDependent(), text("A grade with keys follows the time."));
    const ColorGrade slower = grade.rescaled(FrameRate(24, 1), FrameRate(48, 1));
    check(slower.stages[0].keyFrames(GradePart::Correction) == std::vector<std::int64_t>({0, 96}) && slower.stages[0].keyFrames(GradePart::Window) == std::vector<std::int64_t>({48}), text("Another rate"));
    const ColorGrade turned = grade.withKeysMoved([](std::int64_t frame) { return 100 - frame; });
    check(near(turned.at(100 - 30).stages[0].correction.exposureStops, grade.at(30).stages[0].correction.exposureStops) && turned.stages[0].hasKey(GradePart::Window, 76), text("Backwards"));
    stage.setInterpolation(GradePart::Window, 24, Mode::Hold);
    check(stage.interpolationAt(GradePart::Window, 24) == Mode::Hold, text("The window takes the interpolation as well."));
}

// The passes: at each frame those of the still grade of that moment.
void picture() {
    ColorGrade grade;
    grade.stages = {exposed(0.0F), GradeStage()};
    GradeStage& stage = grade.stages[1];
    grade.stages[0].toggleKey(GradePart::Correction, 0);
    grade.stages[0].edit(exposed(2.0F), 100);
    QTemporaryDir folder;
    QString error;
    stage.lut.table = CubeLut::fromLattice(text("half"), 2, [] {
        QImage lattice = CubeLut::lattice(2);
        for (int y = 0; y < lattice.height(); ++y) {
            auto* row = reinterpret_cast<float*>(lattice.scanLine(y));
            for (int x = 0; x < lattice.width() * 4; ++x) {
                row[x] *= x % 4 == 3 ? 1.0F : 0.5F;
            }
        }
        return lattice;
    }(), QString());
    require(stage.lut.table != nullptr, text("A table"));
    stage.lut.code = LutCode::Working;
    stage.lut.amount = 0.0F;
    stage.toggleKey(GradePart::Lut, 0);
    GradeStage next = stage.at(100);
    next.lut.amount = 1.0F;
    stage.edit(next, 100);
    QImage grey(4, 4, QImage::Format_RGBA32FPx4);
    grey.fill(QColor::fromRgbF(0.25F, 0.25F, 0.25F));
    const auto shown = [&](std::int64_t frame) {
        GradeFrame at;
        at.context.sourceFrame = frame;
        const QImage result = grade.chain(at).applyReference(grey.copy());
        return reinterpret_cast<const float*>(result.constScanLine(2))[4];
    };
    check(near(shown(0), 0.25, 1.0e-3) && near(shown(50), 0.25 * 2.0 * 0.75, 1.0e-3) && near(shown(100), 0.25 * 4.0 * 0.5, 1.0e-3),
          text("Brightness %1, %2, %3").arg(static_cast<double>(shown(0))).arg(static_cast<double>(shown(50))).arg(static_cast<double>(shown(100))));

    // 24 stages, all of them keyed.
    ColorGrade large;
    large.stages.clear();
    for (int index = 0; index < ColorGrade::MaximumStages; ++index) {
        GradeStage each = exposed(0.1F);
        each.curves.insert(GradeCurveKind::Luma, {0.5F, 0.6F});
        each.qualifier.enabled = true;
        for (const GradePart part : {GradePart::Correction, GradePart::Curves, GradePart::Qualifier}) {
            for (std::int64_t frame = 0; frame < 1000; frame += 50) {
                each.toggleKey(part, frame);
            }
        }
        large.stages.push_back(std::move(each));
    }
    GradeFrame at;
    QElapsedTimer clock;
    clock.start();
    std::size_t passes = 0;
    for (int frame = 0; frame < 500; ++frame) {
        at.context.sourceFrame = frame * 2 + 1;
        passes += large.at(at.context.sourceFrame).stages.size();
    }
    const double us = static_cast<double>(clock.nsecsElapsed()) / 500.0e3;
    std::printf("24 stages with keys on three tools: %.1f us a frame\n", us);
    check(passes == 12000 && us < 2000.0, text("Keys are slow."));
}

void panel() {
    QTemporaryDir folder;
    ColorPanel panel(nullptr, folder.filePath(text("looks.json")));
    ColorGrade stored;
    GradeMoment moment;
    moment.sourceFrame = 10;
    moment.firstFrame = 0;
    moment.frameCount = 100;
    panel.setChangedHandler([&](const ColorGrade& grade) { stored = grade; });
    panel.setSeekHandler([&](std::int64_t frame) {
        moment.sourceFrame = frame;
        panel.setGrade(stored, moment);
    });
    ClipTargets targets;
    targets.currentClipId = 1;
    panel.setTargets(targets);
    panel.setGrade(stored, moment);
    panel.resize(1100, 600);
    panel.show();
    QApplication::processEvents();
    const auto button = [&](const char* name) { return panel.findChild<QAbstractButton*>(QLatin1String(name)); };
    auto* exposure = panel.findChild<QWidget*>(text("parameter_exposure"))->findChild<QDoubleSpinBox*>();
    auto* strip = static_cast<KeyframeStrip*>(panel.findChild<QWidget*>(text("gradeKeyStrip")));
    require(button("gradeKeyToggle") && exposure && strip, text("The key row"));
    const auto seek = [&](std::int64_t frame) {
        moment.sourceFrame = frame;
        panel.setGrade(stored, moment);
    };
    button("gradeKeyToggle")->click();
    seek(50);
    exposure->setValue(2.0);
    check(stored.stages[0].keyFrames(GradePart::Correction) == std::vector<std::int64_t>({10, 50}) && strip->keys() == std::vector<std::int64_t>({10, 50}), text("Two keys"));
    seek(30);
    check(near(exposure->value(), 1.0, 0.01), text("The dial follows the time: %1").arg(exposure->value()));
    button("gradeKeyPrevious")->click();
    check(moment.sourceFrame == 10 && button("gradeKeyToggle")->isChecked() && !button("gradeKeyPrevious")->isEnabled(), text("Back to the key before"));
    button("gradeKeyNext")->click();
    check(moment.sourceFrame == 50 && !button("gradeKeyNext")->isEnabled(), text("On to the next"));
    // Drag the second key to 70.
    const QPoint from(static_cast<int>(strip->xOfFrame(50)), strip->height() - 6);
    const QPoint to(static_cast<int>(strip->xOfFrame(70)), strip->height() - 6);
    QTest::mousePress(strip, Qt::LeftButton, {}, from);
    QMouseEvent move(QEvent::MouseMove, to, strip->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, {});
    QApplication::sendEvent(strip, &move);
    QTest::mouseRelease(strip, Qt::LeftButton, {}, to);
    check(stored.stages[0].keyFrames(GradePart::Correction) == std::vector<std::int64_t>({10, 70}), text("A key is dragged."));
    seek(20);
    auto* mode = panel.findChild<QComboBox*>(text("gradeKeyInterpolation"));
    mode->setCurrentIndex(mode->findData(static_cast<int>(Mode::Hold)));
    emit mode->activated(mode->currentIndex());
    seek(60);
    check(near(exposure->value(), 0.0, 0.001) && stored.stages[0].interpolationAt(GradePart::Correction, 10) == Mode::Hold, text("Held until the next key"));
    panel.showTool(ColorPanel::Tool::Lut);
    check(!button("gradeKeyToggle")->isEnabled() && strip->keys().empty(), text("No table, no key; the row shows the keys of its tool."));
}

} // namespace

void hdrtests::testGradeKeys() {
    numbers();
    moves();
    picture();
    panel();
}

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Nothing of the user is read or written.
    QStandardPaths::setTestModeEnabled(true);
    const QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication application(argc, argv);
    hdrtests::testGradeKeys();
    hdrtests::testHdrViewer();
    hdrtests::testVideoOutputs();
    hdrtests::testControlSurfaces();
    return fxtest::finish("hdr_grade_keys_tests");
}
