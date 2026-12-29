// The parameters of the Edit page, from the slider to the pixel:
//   pivots       clip transform and Text node turn about their anchor (GPU and
//                CPU, landscape and portrait), everything turns clockwise
//   parity       viewer (GPU), export (GPU) and CPU reference of one frame of
//                four tracks show the same working-space values
//   retime       a speed slider there and back changes no number
//   hidden       clips nobody can see get no decoder and no pass
//   drags        200 slider values: GUI thread time, no index, no text bake, no
//                history until the slider is let go, one undo step
//   layers       seven videos over each other are complete on every frame
//   settings     every control of the settings dialog and of the Inspector
//                survives save and load, untouched ones stay as they were
// Runs on the native platform (Vulkan viewer) and alone (it measures time).

#include "Support/CodedClip.h"
#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/LayerPictures.h"
#include "Support/StartingTracks.h"
#include "Support/TimelineClicks.h"

#include "App/MainWindow.h"
#include "App/Project/ProjectDocument.h"
#include "App/Project/TimelineComposer.h"
#include "App/Settings/Scene3DSettings.h"
#include "App/Settings/TimelineSettings.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/Geometry/Transform2D.h"
#include "backend/Profiling/PerfProbe.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/Text/TextLayout.h"

#include <QAction>
#include <QLineEdit>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <array>

using namespace fxtest;

namespace {

using Values = LookValues;

QString text(const char* value) { return QString::fromLatin1(value); }

// --- Pictures -------------------------------------------------------------------

FrameComposition placed(const Values& values, const QSize& size) {
    TimelineModel model;
    model.setCanvas(size);
    model.setClipLook(model.addClip("top.png", FirstVideoTrack, 0, 30), lookWith(values));
    TimelineComposer::Format format;
    format.timelineSize = format.primarySize = size;
    FrameComposition composition = TimelineComposer::compose(model.layersAt(10), 10, 30, {}, size, format);
    composition.canvas = size;
    return composition;
}

// --- Pivots ---------------------------------------------------------------------

// Where the centre of a shape belongs that was at `from` before it was turned.
void checkTurned(const QString& what, const Shape& now, QPointF from, QPointF pivot, double angle, double* worst) {
    const Turn2D turn = Turn2D::ofDegrees(angle);
    const QPointF d = from - pivot;
    const double off = std::hypot(now.x - (pivot.x() + d.x() * turn.c - d.y() * turn.s),
                                  now.y - (pivot.y() + d.x() * turn.s + d.y() * turn.c));
    *worst = std::max(*worst, off);
    check(off <= 0.5, text("%1: %2 px beside its pivot").arg(what).arg(off));
}

void pivots() {
    double worst = 0.0;
    for (const QSize size : {QSize(1920, 1080), QSize(1080, 1920)}) {
        const QPointF middle(size.width() / 2.0, size.height() / 2.0);
        const QRect box(size.width() / 2 - 60, size.height() / 2 - 100, 300, 160);
        const QPointF centre(box.left() + 150.0, box.top() + 80.0);
        const QImage picture = plate(size, box);
        GpuCheck gpu(picture);
        for (const QPointF pivot : {QPointF(box.topLeft()), centre, middle}) {
            for (const float angle : {0.0F, 30.0F, 45.0F, 90.0F, 180.0F}) {
                const FrameComposition composition = placed({{ClipLook::AnchorX, static_cast<float>(pivot.x() - middle.x())},
                                                             {ClipLook::AnchorY, static_cast<float>(pivot.y() - middle.y())},
                                                             {ClipLook::Rotation, angle}}, size);
                ExportComposition frame;
                frame.primary = {nullptr, picture};
                frame.composition = composition;
                const QString what = text("Transform %1x%2, %3 degrees").arg(size.width()).arg(size.height()).arg(angle);
                checkTurned(what + text(", GPU"), shapeOf(gpu.render(frame, size), 3), centre, pivot, angle, &worst);
                checkTurned(what + text(", CPU"), shapeOf(composition.composeReference(picture), 3), centre, pivot, angle, &worst);
            }
        }

        // The Text node: about its origin, and about an anchor beside it.
        const QImage empty = plate(size, {});
        GpuCheck textGpu(empty);
        for (const QPointF anchor : {QPointF(), QPointF(120.0, -60.0)}) {
            Shape first;
            for (const float angle : {0.0F, 30.0F, 90.0F, 180.0F}) {
                EffectInstance node = EffectStack::instanceOf(QLatin1String(TextValues::EffectId));
                node.text = text("L—");
                node.values[TextValues::Size] = 110.0F;
                node.values[TextValues::PositionX] = 150.0F;
                node.values[TextValues::PositionY] = -90.0F;
                node.values[TextValues::AnchorX] = static_cast<float>(anchor.x());
                node.values[TextValues::AnchorY] = static_cast<float>(anchor.y());
                node.values[TextValues::Rotation] = angle;
                EffectStack stack;
                stack.append(node);
                ExportComposition frame;
                frame.primary = {nullptr, empty};
                frame.composition.primary.effects = stack.chain(contextOf(size));
                const Shape onGpu = shapeOf(textGpu.render(frame, size), 3);
                const Shape onCpu = shapeOf(frame.composition.primary.effects.applyReference(empty), 3);
                if (angle == 0.0F) {
                    first = onCpu;
                }
                const QPointF pivot = middle + QPointF(150.0, -90.0) + anchor;
                const QString what = text("Text %1x%2, %3 degrees").arg(size.width()).arg(size.height()).arg(angle);
                checkTurned(what + text(", GPU"), onGpu, {first.x, first.y}, pivot, angle, &worst);
                checkTurned(what + text(", CPU"), onCpu, {first.x, first.y}, pivot, angle, &worst);
            }
        }

        // Positive = clockwise on screen, for everything that has a rotation;
        // +X to the right, +Y down.
        const QRect bar(size.width() / 2 - 150, size.height() / 2 - 30, 300, 60);
        const auto clockwise = [&](const char* id, int channel, const std::vector<std::pair<const char*, float>>& values) {
            EffectStack stack;
            const int node = add(stack, id, values);
            if (channel == 3) {
                wire(stack, EffectStack::MediaIn, node);
            }
            wire(stack, node, EffectStack::MediaOut);
            const Shape shape = shapeOf(chainOf(stack, size).applyReference(plate(size, bar)), channel);
            check(std::abs(shape.axis - 30.0) < 0.1, text("%1 turns to %2 instead of +30").arg(text(id)).arg(shape.axis));
        };
        clockwise("transform.transform", 3, {{"rotation", 30.0F}});
        clockwise("mask.rectangle", 0, {{"rotation", 30.0F}, {"width", 0.3F}, {"height", 0.05F}});
        clockwise("mask.ellipse", 0, {{"rotation", 30.0F}, {"width", 0.3F}, {"height", 0.05F}});
        const Shape moved = shapeOf(placed({{ClipLook::Rotation, 30.0F}, {ClipLook::PositionX, 100.0F}, {ClipLook::PositionY, 40.0F}}, size)
                                        .composeReference(plate(size, bar)), 3);
        check(std::abs(moved.axis - 30.0) < 0.1 && std::abs(moved.x - middle.x() - 100.0) < 0.1 &&
                  std::abs(moved.y - middle.y() - 40.0) < 0.1, text("The clip transform goes the wrong way."));
    }
    std::printf("pivots: at most %.4f px off\n", worst);

    // Exact at right angles, and one matrix is the inverse of the other.
    Transform2D t;
    t.positionX = 12.5; t.positionY = -40.0; t.anchorX = 33.0; t.anchorY = 7.0; t.rotation = 77.0; t.scaleX = -1.5; t.scaleY = 0.4;
    const auto [cx, cy] = t.toPixelMatrix().map(5.0, -9.0);
    const auto [bx, by] = t.toLayerMatrix().map(cx, cy);
    const auto [ax, ay] = t.toPixelMatrix().map(33.0, 7.0);
    check(std::hypot(bx - 5.0, by + 9.0) < 1e-9 && std::hypot(ax - 45.5, ay + 33.0) < 1e-9, text("Transform2D is not its own inverse."));
    check(Turn2D::ofDegrees(-270.0).c == 0.0 && Turn2D::ofDegrees(450.0).s == 1.0 && Turn2D::ofDegrees(540.0).c == -1.0,
          text("A right angle is not exact."));
}

// --- Parity ---------------------------------------------------------------------

// A picture of `path` at frame `frame`: smooth, coloured, another every frame.
QImage pictureOf(const std::string& path, qint64 frame, const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    const double seed = static_cast<double>(path.at(0) - 'a') * 0.7 + static_cast<double>(frame) * 0.11;
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                row[x * 4 + c] = static_cast<float>(0.5 + 0.45 * std::sin(seed + x * 0.013 * (c + 1) + y * 0.021));
            }
            row[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

void parity() {
    const QSize size(960, 540);
    TimelineModel model;
    model.setCanvas(size);
    std::vector<int> lanes;
    for (const TimelineTrack& track : model.tracks()) {
        if (model.isVideoTrack(track.id)) {
            lanes.push_back(track.id);
        }
    }
    // From the top: a turned title with an outline, a cropped and moved
    // picture, one at half speed, a full one.
    const int title = model.addClip("a", lanes[0], 0, 40);
    EffectInstance node = EffectStack::instanceOf(QLatin1String(TextValues::EffectId));
    node.text = text("Parity");
    node.values[TextValues::Size] = 150.0F;
    node.values[TextValues::Rotation] = 24.0F;
    node.values[TextValues::AnchorX] = 40.0F;
    node.values[TextValues::OutlineWidth] = 4.0F;
    node.values[TextValues::Outline] = 1.0F;
    EffectStack stack;
    stack.append(node);
    model.setClipEffects(title, std::make_shared<const EffectStack>(stack));
    model.setClipLook(title, lookWith({{ClipLook::Opacity, 80.0F}, {ClipLook::ScaleX, 60.0F}}));
    model.setClipLook(model.addClip("b", lanes[1], 0, 40),
                      lookWith({{ClipLook::PositionX, 90.0F}, {ClipLook::PositionY, -35.0F}, {ClipLook::Rotation, -17.0F},
                                {ClipLook::ScaleX, 70.0F}, {ClipLook::CropLeft, 12.0F}, {ClipLook::CropBottom, 20.0F},
                                {ClipLook::CropSoftness, 8.0F}, {ClipLook::Opacity, 65.0F}}));
    const int slow = model.addClip("c", lanes[2], 0, 40);
    model.setClipSource(slow, FrameRate(24, 1), 400);
    ClipRetime half;
    half.speedPermille = 500;
    require(model.setClipRetime(slow, half), text("The clip was not slowed down."));
    model.setClipLook(slow, lookWith({{ClipLook::Opacity, 50.0F}, {ClipLook::ScaleX, 85.0F}}));
    model.addClip("d", lanes[3], 0, 40);

    const int frame = 17;
    const TimelineFrameLayers layers = model.layersAt(frame);
    require(layers.primary && layers.primary->id == title && layers.below.size() == 3, text("Not all four tracks show."));
    TimelineComposer::Format format;
    format.timelineSize = format.primarySize = size;
    format.picture = [size](const QString&) { return PictureShape{size}; };
    const FrameComposition shown = TimelineComposer::composeForViewer(layers, frame, 80, {}, size, {}, false, format);
    const FrameComposition exported = TimelineComposer::compose(layers, frame, 80, {}, size, format);

    const QImage primary = pictureOf("a", 0, size);
    std::vector<QImage> media;
    ExportComposition out;
    auto processing = std::make_shared<VideoFrameProcessing>();
    MediaTimebase base;
    base.rate = FrameRate(24, 1);
    base.frameCount = 400;
    bool slowed = false;
    for (const EffectMediaRequest& request : exported.primaryMedia()) {
        const qint64 at = TimelineComposer::mediaFrame(request, FrameRate(24, 1), base, FrameRateConversion::Hold).frame;
        slowed = slowed || (request.media == text("c") && at == frame / 2);
        media.push_back(pictureOf(request.media.toStdString(), at, size));
        out.primaryMedia.push_back({nullptr, media.back()});
        processing->primaryMedia.push_back(VideoFrameDescriptor::fromImage(media.back()));
    }
    check(slowed, text("The slowed clip does not show frame 8."));
    out.primary = {nullptr, primary};
    out.composition = exported;
    processing->composition = shown;

    VulkanVideoSettings::setColorPipeline({});
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba32F);
    const QImage viewer = onViewer(VideoFrameProcessing::attach(*VideoFrameDescriptor::fromImage(primary), processing));
    GpuCheck gpu(primary);
    const QImage file = gpu.render(out, size);
    FrameComposition reference = exported;
    reference.canvas = size;
    const QImage cpu = reference.composeReference(primary, {}, media);
    const double viewerFile = difference(viewer, file);
    const double fileCpu = difference(file, cpu);
    const double viewerCpu = difference(viewer, cpu);
    std::printf("parity: viewer - export %.7f, export - CPU %.7f, viewer - CPU %.7f\n", viewerFile, fileCpu, viewerCpu);
    check(viewerFile <= 1e-4 && fileCpu <= 1e-4 && viewerCpu <= 1e-4, text("Viewer, export and CPU reference differ."));
}

// --- Model ----------------------------------------------------------------------

void retime() {
    int tried = 0;
    int drifted = 0;
    for (const int speed : {10, 330, 500, 999, 1500, 3330, 7000}) {
        for (const int length : {1, 7, 24, 101}) {
            for (const bool slider : {false, true}) {
                TimelineModel model;
                const int id = model.addClip("a.mov", FirstVideoTrack, 0, length);
                model.setClipSourceStartFrame(id, 13);
                model.setClipSource(id, FrameRate(24, 1), 4000);
                EffectInstance look = ClipLook::blank(true);
                for (int k = 0; k < length; k += 5) {
                    look.toggleKey(ClipLook::Opacity, 13 + k);
                    look.editValue(ClipLook::Opacity, static_cast<float>(k % 100), 13 + k, true);
                }
                model.setClipLook(id, std::make_shared<const EffectInstance>(look));
                const TimelineClip before = *model.clipById(id);
                ClipRetime retime;
                while (slider && retime.speedPermille != speed) {
                    retime.speedPermille += std::clamp(speed - retime.speedPermille, -37, 37);
                    model.setClipRetime(id, retime);
                }
                retime.speedPermille = speed;
                model.setClipRetime(id, retime);
                // The whole source at that speed, whatever came before.
                const auto wanted = static_cast<int>(std::max<std::int64_t>(1, RationalTime(length * 1000LL, speed).roundScaled(1)));
                check(model.clipById(id)->durationFrames == wanted, text("%1 frames at %2 %").arg(length).arg(speed / 10.0));
                model.setClipRetime(id, {});
                const TimelineClip& after = *model.clipById(id);
                ++tried;
                drifted += after.durationFrames != before.durationFrames || after.sourceStartFrame != before.sourceStartFrame ||
                           !(*after.look == *before.look);
            }
        }
    }
    check(drifted == 0, text("%1 of %2 clips came back from another speed changed").arg(drifted).arg(tried));

    // An edit in between counts: what was trimmed stays trimmed.
    TimelineModel model;
    const int id = model.addClip("a.mov", FirstVideoTrack, 0, 100);
    model.setClipSource(id, FrameRate(24, 1), 4000);
    ClipRetime half;
    half.speedPermille = 500;
    model.setClipRetime(id, half);
    model.trimRight(id, 50);
    model.setClipRetime(id, {});
    check(model.clipById(id)->durationFrames == 25, text("The speed brought back what was trimmed off."));
}

void hidden() {
    const QSize canvas(1920, 1080);
    const auto shows = [&](const Values& values) {
        TimelineModel model;
        model.setCanvas(canvas);
        const int top = model.addClip("top.mov", FirstVideoTrack, 0, 30);
        model.addClip("low.mov", FirstVideoTrack + 1, 0, 30);
        model.setClipLook(top, lookWith(values));
        const TimelineFrameLayers layers = model.layersAt(5);
        check(model.topVideoClipAt(5)->id == top, text("A hidden clip can still be edited."));
        return layers.primary && layers.primary->id == top;
    };
    check(!shows({{ClipLook::Opacity, 0.0F}}), text("Opacity 0 is composed."));
    check(!shows({{ClipLook::CropLeft, 60.0F}, {ClipLook::CropRight, 40.0F}}), text("A clip cropped to nothing is composed."));
    check(!shows({{ClipLook::PositionX, 2000.0F}}), text("A clip outside the picture is composed."));
    check(!shows({{ClipLook::PositionX, 1700.0F}, {ClipLook::PositionY, 1000.0F}, {ClipLook::Rotation, 45.0F}, {ClipLook::ScaleX, 40.0F}}),
          text("A turned clip outside a corner is composed."));
    check(shows({{ClipLook::PositionX, 1900.0F}}), text("A clip that reaches in is left out."));
    check(shows({{ClipLook::PositionX, 1500.0F}, {ClipLook::Rotation, 90.0F}}) , text("A turned clip that reaches in is left out."));
    check(shows({{ClipLook::Opacity, 0.0F}, {ClipLook::Blend, static_cast<float>(MergeMode::Mask)}}),
          text("A mask of nothing clears what is below."));

    // Keys that bring it back are seen in time to open its file.
    TimelineModel model;
    model.setCanvas(canvas);
    const int top = model.addClip("top.mov", FirstVideoTrack, 0, 30);
    EffectInstance look = ClipLook::blank(true);
    look.toggleKey(ClipLook::Opacity, 10);
    look.editValue(ClipLook::Opacity, 0.0F, 10, true);
    look.editValue(ClipLook::Opacity, 100.0F, 20, true);
    model.setClipLook(top, std::make_shared<const EffectInstance>(look));
    check(!model.shownVideoClipAt(5) && model.nextShownByKeys(5, 29) == 11 && model.nextShownByKeys(5, 9) == -1,
          text("The clip that fades in by keys is not announced."));
}

// --- Window ---------------------------------------------------------------------

struct Counts {
    std::uint64_t lanes = perf::stats(Probe::LaneIndex).count;
    std::uint64_t history = perf::stats(Probe::HistoryRecord).count;
    std::uint64_t composed = perf::stats(Probe::FrameCompose).count;
    std::uint64_t reused = perf::stats(Probe::DecoderReuse).count;
    int fields = TextLayout::fieldsMade();
};

QJsonObject clip(const QString& source, int track, int start, int frames, double opacity = 100.0) {
    QJsonObject object{{"source", source}, {"trackId", track}, {"startFrame", start}, {"durationFrames", frames},
                       {"sourceStartFrame", 0}, {"sourceRate", "24"}, {"sourceFrameCount", 96}};
    if (opacity != 100.0) {
        object.insert(text("look"), QJsonObject{{"id", "clip.picture"}, {"values", QJsonObject{{"opacity", opacity}}}});
    }
    return object;
}

class WindowTests final {
public:
    explicit WindowTests(const QString& directory) : directory_(directory) {
        for (int i = 0; i < 7; ++i) {
            videos_ << directory_.filePath(text("v%1.mov").arg(i));
            require(writeCodedClip(videos_.back(), ExportCodec::ProRes422HQ, QSize(640, 360)), text("No test clip."));
        }
        window_.resize(1920, 1080);
        window_.show();
        window_.importMediaPaths(videos_);
        for (QWidget* widget : window_.findChildren<QWidget*>()) {
            if (auto* found = dynamic_cast<TimelineWidget*>(widget)) {
                timeline_ = found;
            }
        }
        require(timeline_ != nullptr, text("No timeline."));
        QTest::qWait(300);
    }

    void run() {
        drags();
        layers();
        settings();
    }

private:
    void load(const QJsonArray& clips, const QJsonObject& editing = {}) {
        QString error;
        require(timeline_->loadClips(clips, &error, FrameRate(24, 1), editing), error);
        timeline_->seekToFrame(0);
        QTest::qWait(250);
    }
    void select(std::size_t index, int frame) {
        clickClip(*timeline_, timeline_->clips()[index]);
        timeline_->seekToFrame(frame);
        QTest::qWait(250);
    }
    QSlider* slider(const char* group, const char* parameter) {
        auto* editor = window_.findChild<QWidget*>(text("clipInspector"))->findChild<QWidget*>(text(group));
        auto* row = editor ? editor->findChild<QWidget*>(text("parameter_") + text(parameter)) : nullptr;
        require(row && row->findChild<QSlider*>(), text(parameter));
        return row->findChild<QSlider*>();
    }

    // 200 values on the GUI thread; what each one costs until control is back.
    void measure(const char* name, const std::function<void(int)>& change) {
        QTest::qWait(TimelineHistory::MergeWindowMs + 100);
        const Counts before;
        double sum = 0.0;
        double worst = 0.0;
        for (int i = 0; i < 200; ++i) {
            QElapsedTimer timer;
            timer.start();
            change(i);
            const double ms = static_cast<double>(timer.nsecsElapsed()) / 1e6;
            sum += ms;
            worst = std::max(worst, ms);
            QApplication::processEvents();
        }
        const Counts after;
        std::printf("drag %-16s: %.3f ms on average, at most %.3f ms\n", name, sum / 200.0, worst);
        check(sum / 200.0 < 0.5 && worst < 3.0, text("%1 holds up the window: %2 ms, at most %3 ms").arg(text(name)).arg(sum / 200.0).arg(worst));
        check(after.lanes == before.lanes, text("%1 rebuilds the lane index.").arg(text(name)));
        check(after.fields == before.fields, text("%1 bakes glyphs again.").arg(text(name)));
        check(after.history == before.history, text("%1 looks through the history.").arg(text(name)));
        check(after.reused == before.reused, text("%1 resets a decoder.").arg(text(name)));
    }
    void drag(const char* name, const char* group, const char* parameter) {
        QSlider* handle = slider(group, parameter);
        const int from = handle->value();
        const QJsonArray before = TimelineJson::clips(timeline_->timeline());
        handle->setSliderDown(true);
        measure(name, [handle](int i) { handle->setValue(300 + i * 2); });
        handle->setSliderDown(false);
        const QJsonArray dragged = TimelineJson::clips(timeline_->timeline());
        check(handle->value() != from && dragged != before, text("%1 changed nothing.").arg(text(name)));
        QTest::qWait(TimelineHistory::MergeWindowMs + 200);
        window_.findChild<QAction*>(text("undoAction"))->trigger();
        check(TimelineJson::clips(timeline_->timeline()) == before, text("%1 is not one undo step.").arg(text(name)));
        window_.findChild<QAction*>(text("redoAction"))->trigger();
        check(TimelineJson::clips(timeline_->timeline()) == dragged, text("%1 cannot be redone.").arg(text(name)));
    }

    void drags() {
        // One of four hundred clips: the length of the timeline costs nothing.
        QJsonArray clips{clip(videos_[0], FirstVideoTrack, 0, 90)};
        for (int i = 0; i < 400; ++i) {
            clips.append(clip(videos_[0], FirstVideoTrack, 100 + i * 60, 50));
        }
        load(clips);
        select(0, 10);
        require(QTest::qWaitFor([this] { return window_.shownVideoFrame() != nullptr; }, 5000), text("The viewer shows nothing."));
        drag("transform X", "clipLookEditor", "positionX");
        drag("transform Y", "clipLookEditor", "positionY");
        drag("rotation", "clipLookEditor", "rotation");
        measure("timeline zoom", [this](int i) { timeline_->setZoom(0.5 + i * 0.02); });

        QJsonObject title = clip(QLatin1String(TimelineWidget::CompositionSource), FirstVideoTrack, 0, 90);
        title.insert(text("effects"), StackTemplates::stack(StackTemplates::all().front().id, QSize(1920, 1080), FrameRate(24, 1)).toJson());
        load({title, clip(videos_[0], FirstVideoTrack + 1, 0, 90)});
        select(0, 40);
        drag("text scale", "clipTitleEditor", "scale");
        drag("text rotation", "clipTitleEditor", "rotation");

        // Two sliders in a row are two steps, however quickly.
        const QJsonArray start = TimelineJson::clips(timeline_->timeline());
        slider("clipTitleEditor", "rotation")->setValue(100);
        const QJsonArray first = TimelineJson::clips(timeline_->timeline());
        slider("clipLookEditor", "opacity")->setValue(400);
        QAction* undo = window_.findChild<QAction*>(text("undoAction"));
        undo->trigger();
        check(TimelineJson::clips(timeline_->timeline()) == first, text("The second slider is no step of its own."));
        undo->trigger();
        check(TimelineJson::clips(timeline_->timeline()) == start, text("The first slider was lost."));
    }

    void layers() {
        QJsonArray tracks;
        for (int i = 1; i <= 7; ++i) {
            tracks.append(QJsonObject{{"id", i}, {"type", "video"}});
        }
        for (int i = 11; i <= 12; ++i) {
            tracks.append(QJsonObject{{"id", i}, {"type", "audio"}});
        }
        QJsonObject editing = TimelineJson::editing(timeline_->timeline(), timeline_->targets());
        editing.insert(text("tracks"), tracks);
        const auto seek = [&](const char* name, double top, double low, std::size_t media) {
            QJsonArray stack;
            for (int i = 0; i < 7; ++i) {
                stack.append(clip(videos_[i], 1 + i, 0, 90, i == 0 ? top : low));
            }
            load(stack, editing);
            const Counts before;
            int complete = 0;
            for (int i = 1; i <= 20; ++i) {
                timeline_->seekToFrame(i);
                const auto isAt = [i](const VideoFrameDescriptor* picture) {
                    return picture && picture->ptsUs / 1000 == i * 1000 / 24;
                };
                complete += QTest::qWaitFor([&] {
                    const VideoFrameDescriptor* frame = window_.shownVideoFrame();
                    if (!isAt(frame) || !frame->processing || frame->processing->primaryMedia.size() != media) {
                        return false;
                    }
                    const auto& pictures = frame->processing->primaryMedia;
                    return std::all_of(pictures.begin(), pictures.end(), [&](const auto& each) { return isAt(each.get()); });
                }, 1000);
            }
            const Counts after;
            std::printf("%-24s: %d of 20 frames complete, composed %.2f times each, %llu decoders taken away\n", name, complete,
                        static_cast<double>(after.composed - before.composed) / 20.0,
                        static_cast<unsigned long long>(after.reused - before.reused));
            check(complete == 20, text("%1: frames without all their layers").arg(text(name)));
            check(after.reused == before.reused, text("%1: layers take each other's decoders").arg(text(name)));
            check(after.composed - before.composed <= 60, text("%1: composed again for every layer").arg(text(name)));
        };
        seek("seven layers", 50.0, 50.0, 6);
        seek("the lower six hidden", 50.0, 0.0, 0);
    }

    // The dialog as the user sees it; `edit` changes controls, then Save.
    void inDialog(const std::function<void(QWidget&)>& edit) {
        bool shown = false;
        QTimer::singleShot(0, &window_, [&] {
            QWidget* dialog = QApplication::activeModalWidget();
            require(dialog && dialog->objectName() == text("settingsDialog"), text("No settings dialog."));
            shown = true;
            edit(*dialog);
            dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
        });
        window_.findChild<QAction*>(text("settingsAction"))->trigger();
        require(shown, text("The settings dialog did not open."));
    }
    // Everything the window writes about the project.
    ProjectDocument saved() {
        window_.findChild<QAction*>(text("saveProjectAction"))->trigger();
        ProjectDocument document;
        QString error;
        require(ProjectDocument::load(project_, &document, &error), error);
        return document;
    }
    void reopen() {
        // What the tests before left behind is not saved.
        QTimer::singleShot(0, &window_, [] {
            if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                question->button(QMessageBox::Discard)->click();
            }
        });
        require(window_.openProjectPath(project_), text("The project does not open."));
        QTest::qWait(250);
    }

    void settings() {
        project_ = directory_.filePath(text("roundtrip.yosuvfx"));
        // Values no control can show: names of the default, an own unit, digits
        // a field has no room for.
        ProjectDocument plain;
        Scene3DSettings scene;
        scene.importConvention.metersPerUnit = 0.0254;
        scene.defaultCamera.focalLengthMm = 35.126F;
        plain.current().settings = TimelineSettings().toJson();
        plain.scene3d = scene.toJson();
        QString error;
        require(plain.save(project_, &error), error);
        reopen();
        inDialog([](QWidget&) {});
        const ProjectDocument untouched = saved();
        check(untouched.current().settings == plain.current().settings && untouched.scene3d == plain.scene3d, text("Saving the dialog untouched changes the project."));

        // Every control of the two pages gets another value.
        int changed = 0;
        const auto changeAll = [&changed](QWidget& dialog) {
            for (QWidget* control : dialog.findChildren<QWidget*>()) {
                const QString name = control->objectName();
                if (!name.startsWith(text("timeline")) && !name.startsWith(text("scene3d"))) {
                    continue;
                }
                if (auto* combo = qobject_cast<QComboBox*>(control); combo && combo->count() > 1) {
                    combo->setCurrentIndex((combo->currentIndex() + 1) % combo->count());
                } else if (auto* box = qobject_cast<QCheckBox*>(control)) {
                    box->toggle();
                } else if (auto* number = qobject_cast<QDoubleSpinBox*>(control)) {
                    number->setValue(number->value() * 1.5);
                } else if (auto* whole = qobject_cast<QSpinBox*>(control)) {
                    whole->setValue(whole->value() + 64);
                } else if (auto* line = qobject_cast<QLineEdit*>(control)) {
                    line->setText(text("02:00:00:00"));
                } else {
                    continue;
                }
                ++changed;
            }
        };
        inDialog(changeAll);
        const ProjectDocument edited = saved();
        check(changed >= 20, text("Only %1 controls found.").arg(changed));
        for (const auto& [before, after] : {std::pair{untouched.current().settings, edited.current().settings}, std::pair{untouched.scene3d, edited.scene3d}}) {
            for (const QString& key : before.keys()) {
                check(before.value(key) != after.value(key) || key == text("height"), text("Setting %1 did not change.").arg(key));
            }
        }
        // It holds at once, without a restart: rate and depth of the viewer.
        const TimelineSettings now = TimelineSettings::fromJson(edited.current().settings);
        check(timeline_->frameRate() == now.frameRate, text("The timeline runs at the old rate."));
        for (const TimelineBitDepth depth : TimelineSettings::bitDepths()) {
            inDialog([depth](QWidget& dialog) {
                auto* combo = dialog.findChild<QComboBox*>(text("timelineBitDepth"));
                combo->setCurrentIndex(combo->findData(TimelineSettings::bitDepthId(depth)));
            });
            const int bits = TimelineSettings::intermediateBitsPerChannel(depth);
            const VulkanWorkingPrecision wanted = bits == 32 ? VulkanWorkingPrecision::Rgba32F
                : bits == 16 ? VulkanWorkingPrecision::Rgba16F : VulkanWorkingPrecision::Rgba8;
            check(VulkanVideoSettings::workingPrecision() == wanted, text("The viewer works at the old depth (%1).").arg(TimelineSettings::bitDepthId(depth)));
        }

        // Clips with every value of the Inspector away from its default.
        const auto moved = [](const EffectDefinition& effect) {
            std::vector<float> values;
            for (const EffectParameter& parameter : effect.parameters()) {
                const bool whole = parameter.kind == EffectParameter::Kind::Choice;
                const float last = whole ? static_cast<float>(parameter.choices.size()) - 1.0F : parameter.maximum;
                const float to = whole ? last : parameter.minimum + (last - parameter.minimum) * 0.37F;
                values.insert(values.end(), static_cast<std::size_t>(parameter.floatCount()), to == parameter.defaultValue ? parameter.minimum : to);
            }
            check(effect.normalizedValues(values) == values, text("The test makes values the effect does not take."));
            return values;
        };
        const QString picture = videos_[0];
        load({clip(QLatin1String(TimelineWidget::CompositionSource), FirstVideoTrack, 0, 48), clip(picture, FirstVideoTrack + 1, 0, 48),
              clip(picture, FirstAudioTrack, 0, 48)});
        const auto id = [this](std::size_t index) { return timeline_->clips()[index].id; };
        EffectInstance node = EffectStack::instanceOf(QLatin1String(TextValues::EffectId));
        node.text = text("Round — trip");
        node.values = moved(*EffectCatalog::instance().find(node.effectId));
        EffectStack stack;
        stack.append(node);
        timeline_->setClipEffects(id(0), std::make_shared<const EffectStack>(stack));
        for (const std::size_t index : {std::size_t{1}, std::size_t{2}}) {
            EffectInstance look = ClipLook::blank(index == 1);
            look.values = moved(*ClipLook::find(look.effectId));
            timeline_->setClipLooks({{id(index), std::make_shared<const EffectInstance>(look)}});
        }
        timeline_->setClipFadeFrames({{id(2), {7, 5}}});
        ClipRetime half;
        half.speedPermille = 500;
        half.reverse = true;
        timeline_->setClipRetimes({{id(1), half}});
        const ProjectDocument before = saved();
        reopen();
        const VideoFrameDescriptor* shown = window_.shownVideoFrame();
        check(shown && shown->processing && !shown->processing->composition.primary.effects.isEmpty(),
              text("The title of an opened project is not on screen."));
        const ProjectDocument after = saved();
        check(before.current().clips == after.current().clips && !before.current().clips.isEmpty(), text("The clips are not the same after loading."));
        check(before.current().editing == after.current().editing && before.current().processing == after.current().processing, text("The editing state is not the same after loading."));
        check(before.current().settings == after.current().settings && before.scene3d == after.scene3d, text("The settings are not the same after loading."));
        const std::vector<TimelineClip>& clips = timeline_->clips();
        check(clips.size() == 3 && clips[0].effects && *clips[0].effects == stack &&
                  clips[0].effects->instances()[0].values[TextValues::AnchorX] != 0.0F && clips[1].retime == half && clips[2].fadeInFrames == 7,
              text("The Inspector's values were not restored."));
    }

    QDir directory_;
    QStringList videos_;
    MainWindow window_;
    TimelineWidget* timeline_ = nullptr;
    QString project_;
};

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());

    retime();
    hidden();
    pivots();
    parity();
    WindowTests(temporary.path()).run();
    return finish("settings_and_smoothness_tests");
}
