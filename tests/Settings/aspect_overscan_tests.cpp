// Data window and display window (Geometry/PictureWindow.h): a file keeps all
// its pixels, whatever its shape, until its layer is resampled onto the canvas.
//   openGate     6000 x 4000 in HD, every scaling mode: the coloured stripes at
//                its top and bottom come into the picture complete, row by row
//                as arithmetic says; lone, with stages, below another clip, with
//                effects on the canvas
//   formats      4:3, 9:16, odd and 2:1 anamorphic files moved, turned by 35
//                degrees and scaled: viewer = export = CPU; one layer and many
//   undistorted  the area, the middle and the angle of what lies there, so
//                nothing is cut or stretched
//   passes       placing a layer is one dispatch, a fitting one is none
//   fill         3:2 in 16:9 shows the middle 84.375 % of the file, row by row,
//                and in the real window at every viewer resolution and by proxy;
//                all modes against the formula
//   navigation   wheel, middle button and keys on the native window: the point
//                under the pointer stays, handles lie on the picture, no frame
//                is made; what a move costs
//   culling      by the whole transformed picture of the file
//   files        pixel aspect from container and codec to the shown size
//   handles      a point of the clip's raster is where the handles draw it
//   GPU time     of a frame, fitted and placed
// Needs Vulkan (native platform).

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/LayerPictures.h"
#include "Support/MediaFixtures.h"
#include "Support/StartingTracks.h"
#include "Support/TimelineClicks.h"

#include "App/MainWindow.h"
#include "App/Project/TimelineComposer.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/MaskOverlay.h"
#include "backend/Effects/Composition/CompositionProgram.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageRendering/ViewerTransform.h"
#include "backend/Profiling/PerfProbe.h"
#include "backend/Proxy/ProxyFile.h"
#include "backend/Proxy/ProxyTranscoder.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/Viewer/Decode/VideoProbe.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"
#include "backend/Viewer/Display/VulkanVideoViewer.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#include <QWindow>

#include <array>
#include <deque>
#include <functional>
#include <future>
#include <string>

using namespace fxtest;

namespace {

constexpr QSize Hd(1920, 1080);
constexpr double Same = 1e-5;

QString text(const std::string& value) { return QString::fromStdString(value); }

// --- One frame on all three ways --------------------------------------------------

struct Clip {
    std::string name;
    PictureShape shape;
    QImage picture;
    LookValues look;
    bool stages = false; // an effect between the file and the transform
};

struct Frame {
    QImage viewer, file;
    std::future<QImage> cpu; // on a thread of its own: the slow one of the three
    FrameComposition shown;
    std::shared_ptr<const VideoFrameDescriptor> descriptor;
};

TimelineComposer::Format formatFor(const std::vector<Clip>& clips, const QSize& canvas, bool effectsOnCanvas) {
    TimelineComposer::Format format;
    format.timelineSize = canvas;
    format.primarySize = clips.front().picture.size();
    format.effectsOnCanvas = effectsOnCanvas;
    QHash<QString, PictureShape> shapes;
    for (const Clip& clip : clips) {
        shapes.insert(text(clip.name), clip.shape);
    }
    format.picture = [shapes](const QString& path) { return shapes.value(path); };
    return format;
}

TimelineModel modelOf(const std::vector<Clip>& clips, const QSize& canvas) {
    TimelineModel model;
    model.setCanvas(canvas);
    int lane = FirstVideoTrack;
    for (const Clip& clip : clips) {
        const int id = model.addClip(clip.name, lane++, 0, 30);
        model.setSourcePicture(clip.name, clip.shape, false);
        if (!clip.look.empty()) {
            model.setClipLook(id, lookWith(clip.look));
        }
        if (clip.stages) {
            // Two passes that keep every area of one colour as it is.
            EffectStack stack;
            const int blur = add(stack, "blur.gaussian", {{"radius", 1.0F}});
            wire(stack, EffectStack::MediaIn, blur);
            wire(stack, blur, EffectStack::MediaOut);
            model.setClipEffects(id, std::make_shared<const EffectStack>(stack));
        }
    }
    return model;
}

// `clips` from the top; `gpu` holds the picture of the first.
Frame render(GpuCheck& gpu, const std::vector<Clip>& clips, const QSize& canvas, bool effectsOnCanvas) {
    const TimelineModel model = modelOf(clips, canvas);
    const TimelineComposer::Format format = formatFor(clips, canvas, effectsOnCanvas);
    const TimelineFrameLayers layers = model.layersAt(10);
    require(layers.primary && layers.primary->sourcePath == clips.front().name && layers.below.size() + 1 == clips.size(),
            "Not every clip is composed.");
    Frame frame;
    const QSize size = clips.front().picture.size();
    frame.shown = TimelineComposer::composeForViewer(layers, 10, 30, {}, size, {}, false, format);
    ExportComposition out;
    out.composition = TimelineComposer::compose(layers, 10, 30, {}, canvas, format);
    out.primary = {nullptr, clips.front().picture};
    auto processing = std::make_shared<VideoFrameProcessing>();
    processing->composition = frame.shown;
    std::vector<QImage> media;
    for (const EffectMediaRequest& request : out.composition.primaryMedia()) {
        const auto clip = std::find_if(clips.begin(), clips.end(), [&](const Clip& c) { return text(c.name) == request.media; });
        require(clip != clips.end(), "A media slot asks for an unknown file.");
        media.push_back(clip->picture);
        out.primaryMedia.push_back({nullptr, clip->picture});
        processing->primaryMedia.push_back(VideoFrameDescriptor::fromImage(clip->picture));
    }
    frame.descriptor = VideoFrameProcessing::attach(*VideoFrameDescriptor::fromImage(clips.front().picture), processing);
    frame.viewer = onViewer(frame.descriptor);
    frame.file = gpu.render(out, canvas);
    FrameComposition reference = out.composition;
    reference.canvas = canvas;
    reference.framed = true; // the exporter lays a clip that is not placed into the frame itself
    frame.cpu = std::async(std::launch::async, [reference, picture = clips.front().picture, media] {
        return reference.composeReference(picture, {}, media);
    });
    return frame;
}

// Checks frames in the order they were made, while `limit` references compute.
// One of a 6000 x 4000 picture holds about two gigabytes, so those come one by one.
class Checks final {
public:
    using Check = std::function<void(Frame& frame, const QImage& cpu)>;

    explicit Checks(std::size_t limit) : limit_(limit) {}

    void add(Frame frame, Check check) {
        if (waiting_.size() == limit_) {
            next();
        }
        frame.descriptor.reset(); // the pictures it holds are only needed to render
        waiting_.emplace_back(std::move(frame), std::move(check));
    }
    void finish() {
        while (!waiting_.empty()) {
            next();
        }
    }

private:
    void next() {
        auto [frame, check] = std::move(waiting_.front());
        waiting_.pop_front();
        check(frame, frame.cpu.get());
    }
    std::size_t limit_;
    std::deque<std::pair<Frame, Check>> waiting_;
};

// --- Open gate --------------------------------------------------------------------

// Red on top (15 %), blue at the bottom (15 %), green between.
constexpr double Stripe = 0.15;

QImage striped(const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    const int top = static_cast<int>(std::lround(size.height() * Stripe));
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        const std::array<float, 4> colour = y < top                   ? std::array<float, 4>{1.0F, 0.0F, 0.0F, 1.0F}
                                            : y >= size.height() - top ? std::array<float, 4>{0.0F, 0.0F, 1.0F, 1.0F}
                                                                       : std::array<float, 4>{0.0F, 0.5F, 0.0F, 1.0F};
        for (int x = 0; x < size.width(); ++x) {
            std::copy(colour.begin(), colour.end(), row + x * 4);
        }
    }
    return image;
}

// The column in the middle of `image` against arithmetic: the picture is
// `height` canvas pixels tall and moved by `y`; at an edge `mixed` rows on
// either side show two colours. The rows of the stripes seen.
std::array<int, 2> stripesIn(const QString& what, const QImage& image, double height, double y, double mixed) {
    std::array<int, 2> rows{};
    int wrong = 0;
    const double edge = mixed / height;
    const double top = 0.5 * image.height() - 0.5 * height + y;
    for (int row = 0; row < image.height(); ++row) {
        const auto* p = reinterpret_cast<const float*>(image.constScanLine(row)) + image.width() / 2 * 4;
        const double at = (row + 0.5 - top) / height; // 0 .. 1 of the file
        rows[0] += p[0] > 0.9F;
        rows[1] += p[2] > 0.9F;
        if (std::abs(at) < edge || std::abs(at - 1.0) < edge || std::abs(at - Stripe) < edge || std::abs(at - 1.0 + Stripe) < edge) {
            continue;
        }
        const std::array<float, 4> expected = at < 0.0 || at > 1.0 ? std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F}
                                              : at < Stripe        ? std::array<float, 4>{1.0F, 0.0F, 0.0F, 1.0F}
                                              : at > 1.0 - Stripe  ? std::array<float, 4>{0.0F, 0.0F, 1.0F, 1.0F}
                                                                   : std::array<float, 4>{0.0F, 0.5F, 0.0F, 1.0F};
        for (int c = expected[3] > 0.0F ? 0 : 3; c < 4; ++c) {
            wrong += static_cast<double>(std::abs(p[c] - expected[static_cast<std::size_t>(c)])) > 1e-6;
        }
    }
    check(wrong == 0, QStringLiteral("%1: %2 values are not those of the file").arg(what).arg(wrong));
    return rows;
}

void openGate() {
    const QSize size(6000, 4000);
    const QImage picture = striped(size);
    const QImage cover = plate(Hd, QRect(0, 0, 64, 1080)); // a clip above that leaves the middle free
    GpuCheck gpu(picture);
    GpuCheck above(cover);
    struct Case {
        const char* name;
        MediaFit fit;
        float scale;
        double height; // of the picture on the canvas
    };
    double worst = 0.0;
    Checks checks(1);
    for (const Case& mode : {Case{"Fit, 200 %", MediaFit::Fit, 200.0F, 2160.0}, Case{"Fill", MediaFit::Fill, 100.0F, 1280.0},
                             Case{"None (1:1)", MediaFit::Original, 100.0F, 4000.0}}) {
        const double over = 0.5 * (mode.height - Hd.height());
        for (const double y : {over, -over}) {
            for (int variant = 0; variant < 4; ++variant) {
                Clip clip{"gate", {size}, picture, {{ClipLook::Scaling, static_cast<float>(mode.fit)}, {ClipLook::ScaleX, mode.scale},
                                                    {ClipLook::PositionY, static_cast<float>(y)}}};
                // Alone / with stages in between / the same below another clip
                // / with effects on the canvas (there the blur is one of the
                // canvas's pixels, enlarged with the clip).
                clip.stages = variant > 0;
                if (variant > 0) {
                    clip.look.push_back({ClipLook::CropLeft, 1.0F});
                }
                const bool below = variant == 2;
                Frame made = below ? render(above, {{"cover", {Hd}, cover, {{ClipLook::Opacity, 99.0F}}}, clip}, Hd, false)
                                   : render(gpu, {clip}, Hd, variant == 3);
                const QString what = QStringLiteral("3:2 %1, y %2, way %3").arg(QLatin1String(mode.name)).arg(y).arg(variant);
                checks.add(std::move(made), [&worst, what, y, height = mode.height, mixed = variant == 3 ? 7.5 : 1.5](Frame& frame, const QImage& cpu) {
                    worst = std::max({worst, difference(frame.viewer, cpu), difference(frame.file, cpu)});
                    const int expected = std::min(Hd.height(), static_cast<int>(std::lround(height * Stripe)));
                    for (const QImage* image : {static_cast<const QImage*>(&frame.viewer), static_cast<const QImage*>(&frame.file), &cpu}) {
                        const std::array<int, 2> rows = stripesIn(what, *image, height, y, mixed);
                        // Down shows the top stripe, up the bottom one: all of it.
                        check(std::abs(rows[y > 0.0 ? 0 : 1] - expected) <= 3 && rows[y > 0.0 ? 1 : 0] == 0,
                              QStringLiteral("%1: %2 and %3 rows of the stripes, not %4").arg(what).arg(rows[0]).arg(rows[1]).arg(expected));
                    }
                });
            }
        }
    }
    checks.finish();
    std::printf("open gate: 24 frames, viewer / export / CPU at most %.7f apart\n", worst);
    check(worst <= Same, QStringLiteral("Open gate: the ways differ by %1").arg(worst));

    // What the layers below went through before: laid on the canvas first,
    // then moved. The stripe is gone, so the test above can fail.
    EffectChain before;
    before.appendMedia({QStringLiteral("gate"), 0}, MediaFit::Fill);
    before.append({EffectKernel::LayerMask, {0.01F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F, 1.0F}});
    before.appendSampling({1.0, 0.0, 0.0, 0.0, 1.0, -100.0 / 1080.0, 0.0, 0.0, 1.0}, 0, 1);
    const QImage cut = before.applyReference(plate(Hd, {}), {picture});
    check(reinterpret_cast<const float*>(cut.constScanLine(20))[960 * 4 + 3] == 0.0F, "The canvas in between cuts nothing.");
}

// --- Fill -------------------------------------------------------------------------

// Every scaling mode against the formula: s from the sides, PAR in the width.
void scalingModes() {
    for (const QSize& canvas : {Hd, QSize(1080, 1920), QSize(4096, 1716), QSize(1080, 1080)}) {
        for (const PictureShape& file : {PictureShape{{6000, 4000}}, PictureShape{{1440, 1080}}, PictureShape{{1080, 1920}}, PictureShape{{1999, 1333}},
                                         PictureShape{{1434, 1200}, 2.0}, PictureShape{{2880, 2160}, 1.33}, PictureShape{{1920, 1080}}}) {
            const double width = file.size.width() * file.pixelAspect;
            const double height = file.size.height();
            const double x = canvas.width() / width;
            const double y = canvas.height() / height;
            const std::array<QSizeF, MediaFitCount> expected{QSizeF(width, height) * std::min(x, y), QSizeF(width, height) * std::max(x, y),
                                                             QSizeF(canvas), QSizeF(width, height)};
            for (int mode = 0; mode < MediaFitCount; ++mode) {
                const QRect lies = PictureWindow::onCanvas(file, canvas, static_cast<MediaFit>(mode));
                const QSizeF& size = expected[static_cast<std::size_t>(mode)];
                const QString what = QStringLiteral("%1x%2, PAR %3 in %4x%5, mode %6").arg(file.size.width()).arg(file.size.height())
                                         .arg(file.pixelAspect).arg(canvas.width()).arg(canvas.height()).arg(mode);
                check(std::abs(lies.width() - size.width()) <= 1.0 && std::abs(lies.height() - size.height()) <= 1.0,
                      QStringLiteral("%1: %2x%3 on the canvas, not %4x%5").arg(what).arg(lies.width()).arg(lies.height()).arg(size.width()).arg(size.height()));
                check(std::abs(2 * lies.x() + lies.width() - canvas.width()) <= 1 && std::abs(2 * lies.y() + lies.height() - canvas.height()) <= 1,
                      what + QStringLiteral(": not in the middle"));
                // Back: a step on the canvas is 1 / s texels, once and on its axis.
                const std::array<double, 9> m = PictureWindow::sourceMatrix({1, 0, 0, 0, 1, 0, 0, 0, 1}, 0.0, 0.0, lies, file.size, canvas);
                check(std::abs(m[0] * lies.width() - file.size.width()) < 1e-6 && std::abs(m[4] * lies.height() - file.size.height()) < 1e-6 &&
                          m[1] == 0.0 && m[3] == 0.0,
                      what + QStringLiteral(": the way back is not 1 / s"));
            }
        }
    }
}

// 3:2 in 16:9, filled: every row of the canvas shows the row of the file that
// (3/2) / (16/9) = 84.375 % of its height say, 7.8125 % hang over on each side.
void fillShowsTheMiddle() {
    const QSize size(6000, 4000);
    QImage ramp(size, QImage::Format_RGBA32FPx4); // red: the row, green: the column, 0 .. 1
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(ramp.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const std::array<float, 4> value{(static_cast<float>(y) + 0.5F) / 4000.0F, (static_cast<float>(x) + 0.5F) / 6000.0F, 0.0F, 1.0F};
            std::copy(value.begin(), value.end(), row + x * 4);
        }
    }
    GpuCheck gpu(ramp);
    double worst = 0.0;
    for (const bool effectsOnCanvas : {false, true}) {
        Frame frame = render(gpu, {{"gate", {size}, ramp, {{ClipLook::Scaling, 1.0F}}}}, Hd, effectsOnCanvas);
        const QImage cpu = frame.cpu.get();
        for (const QImage* image : {static_cast<const QImage*>(&frame.viewer), static_cast<const QImage*>(&frame.file), &cpu}) {
            for (int y = 0; y < Hd.height(); ++y) {
                const auto* row = reinterpret_cast<const float*>(image->constScanLine(y));
                for (const int x : {0, 1, 700, 960, 1918, 1919}) {
                    const double down = 0.078125 + 0.84375 * (y + 0.5) / Hd.height();
                    const double across = (x + 0.5) / Hd.width();
                    worst = std::max({worst, std::abs(static_cast<double>(row[x * 4]) - down) * size.height(),
                                      std::abs(static_cast<double>(row[x * 4 + 1]) - across) * size.width(), std::abs(static_cast<double>(row[x * 4 + 3]) - 1.0)});
                }
            }
        }
    }
    std::printf("fill, 3:2 in 16:9: at most %.4f px of the file beside the middle 84.375 %%\n", worst);
    check(worst < 0.05, "Fill does not show the middle 84.375 % of the file.");
}

// --- Formats ----------------------------------------------------------------------

// Smooth and hard-edged at once, opaque, another for every seed.
QImage pattern(const QSize& size, int seed) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                row[x * 4 + c] = static_cast<float>(0.5 + 0.45 * std::sin(seed + x * 0.013 * (c + 1) + y * 0.021));
            }
            if ((x / 40 + y / 40) % 5 == 0) {
                row[x * 4 + seed % 3] = 1.0F;
            }
            row[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

const std::array<Clip, 5>& files() {
    static const std::array<Clip, 5> all{{{"4:3", {QSize(1440, 1080)}, {}, {}},
                                          {"9:16", {QSize(1080, 1920)}, {}, {}},
                                          {"odd 3:2", {QSize(1999, 1333)}, {}, {}},
                                          {"2.39:1, 2x", {QSize(1434, 1200), 2.0}, {}, {}},
                                          {"16:9, 1.33x", {QSize(1440, 1080), 4.0 / 3.0}, {}, {}}}};
    return all;
}

void formats() {
    const Clip floor{"floor", {QSize(960, 540)}, pattern(QSize(960, 540), 2), {}};
    const Clip title{"title", {Hd}, plate(Hd, QRect(300, 200, 500, 120)), {{ClipLook::Opacity, 70.0F}, {ClipLook::Rotation, 12.0F}}};
    GpuCheck above(title.picture);
    double worst = 0.0;
    int frames = 0;
    Checks checks(6);
    for (Clip clip : files()) {
        clip.picture = pattern(clip.shape.size, 1);
        GpuCheck gpu(clip.picture);
        for (const MediaFit fit : {MediaFit::Fit, MediaFit::Fill, MediaFit::Stretch, MediaFit::Original}) {
            clip.look = {{ClipLook::PositionX, 210.0F}, {ClipLook::PositionY, -130.0F}, {ClipLook::Rotation, 35.0F},
                         {ClipLook::ScaleX, 140.0F},    {ClipLook::AnchorX, 60.0F},     {ClipLook::Scaling, static_cast<float>(fit)}};
            for (int variant = 0; variant < 5; ++variant) {
                clip.stages = variant == 1 || variant == 3;
                if (variant == 2) {
                    clip.look.insert(clip.look.end(), {{ClipLook::CropRight, 13.0F}, {ClipLook::CropSoftness, 30.0F}});
                }
                // Alone / alone, effects on the canvas / between two / the same
                // with effects on the canvas / alone and not moved.
                const bool many = variant == 2 || variant == 3;
                if (variant == 4) {
                    clip.look = {{ClipLook::Scaling, static_cast<float>(fit)}};
                }
                const QString what = QStringLiteral("%1, mode %2, way %3").arg(text(clip.name)).arg(static_cast<int>(fit)).arg(variant);
                ++frames;
                checks.add(many ? render(above, {title, clip, floor}, Hd, variant == 3) : render(gpu, {clip}, Hd, variant == 1),
                           [&worst, what](Frame& frame, const QImage& cpu) {
                               const double apart = std::max({difference(frame.viewer, frame.file), difference(frame.file, cpu),
                                                              difference(frame.viewer, cpu)});
                               worst = std::max(worst, apart);
                               check(apart <= Same, QStringLiteral("%1: %2 apart").arg(what).arg(apart));
                           });
            }
        }
    }
    checks.finish();
    std::printf("formats: %d frames, viewer / export / CPU at most %.7f apart\n", frames, worst);
}

void undistorted() {
    // A block that is a square once the pixel aspect is taken into account.
    double angle = 0.0;
    double place = 0.0;
    double area = 0.0;
    for (const auto& [file, moved] : [] {
             std::vector<std::pair<Clip, bool>> cases;
             for (const Clip& file : files()) {
                 cases.insert(cases.end(), {{file, true}, {file, false}});
             }
             return cases;
         }()) {
        const QSize& size = file.shape.size;
        const double pixel = file.shape.pixelAspect;
        const int tall = static_cast<int>(std::min<double>(size.height(), size.width() * pixel)) / 4;
        const QRect box(size.width() / 8, size.height() / 8, static_cast<int>(std::lround(2.0 * tall / pixel)), tall);
        Clip clip = file;
        clip.picture = plate(size, box);
        if (moved) {
            clip.look = {{ClipLook::PositionX, 150.0F}, {ClipLook::PositionY, 90.0F}, {ClipLook::Rotation, 35.0F}, {ClipLook::ScaleX, 60.0F}};
        }
        GpuCheck gpu(clip.picture);
        Frame frame = render(gpu, {clip}, Hd, false);
        const QImage cpu = frame.cpu.get();
        const double unit = std::min(1920.0 / (size.width() * pixel), 1080.0 / size.height()); // canvas px per line of the file
        Transform2D transform;
        if (moved) {
            transform.positionX = 150.0;
            transform.positionY = 90.0;
            transform.rotation = 35.0;
            transform.scaleX = transform.scaleY = 0.6;
        }
        const auto [x, y] = transform.toPixelMatrix().map((box.x() + 0.5 * box.width() - 0.5 * size.width()) * pixel * unit,
                                                          (box.y() + 0.5 * box.height() - 0.5 * size.height()) * unit);
        for (const QImage* image : {static_cast<const QImage*>(&frame.viewer), static_cast<const QImage*>(&frame.file), &cpu}) {
            const Shape shape = shapeOf(*image, 3);
            const double full = box.width() * pixel * box.height() * unit * unit * transform.scaleX * transform.scaleY;
            place = std::max(place, std::hypot(shape.x - 960.0 - x, shape.y - 540.0 - y));
            angle = std::max(angle, std::abs(shape.axis - transform.rotation));
            area = std::max(area, std::abs(shape.mass / full - 1.0));
        }
    }
    std::printf("undistorted: %.3f px, %.3f degrees, %.3f %% of the area off\n", place, angle, area * 100.0);
    check(place < 0.75 && angle < 0.1 && area < 0.005, "A picture is cut, moved or stretched.");
}

// --- Passes -----------------------------------------------------------------------

void passes() {
    const auto steps = [](const Clip& clip, bool effectsOnCanvas = false) {
        const std::vector<Clip> clips{clip};
        const TimelineModel model = modelOf(clips, Hd);
        const FrameComposition composition = TimelineComposer::composeForViewer(model.layersAt(10), 10, 30, {}, clip.picture.size(), {}, false,
                                                                                formatFor(clips, Hd, effectsOnCanvas));
        CompositionInputs inputs;
        inputs.primary.size = clip.picture.size();
        return CompositionProgram::build(composition, inputs).steps.size();
    };
    const QImage uhd(3840, 2160, QImage::Format_RGBA32FPx4);
    const QImage gate(6000, 4000, QImage::Format_RGBA32FPx4);
    const LookValues moved{{ClipLook::PositionY, 400.0F}, {ClipLook::Rotation, 35.0F}, {ClipLook::Scaling, 1.0F}};
    check(steps({"uhd", {uhd.size()}, uhd, {}}) == 0, "A picture of the shape of the timeline costs a pass.");
    check(steps({"gate", {gate.size()}, gate, {}}) == 1, "Fitting takes more than one pass.");
    check(steps({"gate", {gate.size()}, gate, moved}) == 1, "Fitting and placing take more than one pass.");
    check(steps({"gate", {gate.size(), 2.0}, gate, moved}) == 1, "Pixel aspect costs a pass.");
    const Clip staged{"gate", {gate.size()}, gate, moved, true};
    Clip still = staged;
    still.look.clear();
    check(steps(staged) == steps(still), "Moving a clip with effects costs a pass more than showing it.");
}

// GPU time of a frame of the viewer, upload of 6000 x 4000 included: fitted
// only; moved, turned and scaled in the same pass; and the same in two steps,
// fitted to the canvas first. One pass reads the file's own texels under every
// pixel, so it may cost more than the coarser two steps, but not much.
void gpuTime() {
    const QImage picture = pattern(QSize(6000, 4000), 1);
    GpuCheck gpu(picture);
    const auto frameOf = [&](const LookValues& look) { return render(gpu, {{"gate", {picture.size()}, picture, look}}, Hd, false); };
    const Frame still = frameOf({});
    const Frame moved = frameOf({{ClipLook::PositionY, 60.0F}, {ClipLook::Rotation, 35.0F}, {ClipLook::ScaleX, 90.0F}});
    auto twoSteps = std::make_shared<VideoFrameProcessing>();
    twoSteps->composition = still.shown;
    twoSteps->composition.timeline.appendSampling(moved.shown.primary.look.sampling, 0, 1);
    const std::array<std::shared_ptr<const VideoFrameDescriptor>, 3> ways{still.descriptor, moved.descriptor,
                                                                          VideoFrameProcessing::attach(*still.descriptor, twoSteps)};
    std::array<std::vector<double>, 3> times;
    for (int round = 0; round < 15; ++round) {
        for (std::size_t way = 0; way < ways.size(); ++way) { // in turn: the clock of the GPU changes
            // A time is read when its slot comes round again; four frames of one
            // way fill them.
            for (int frame = 0; frame < 4; ++frame) {
                (void)onViewer(ways[way]);
            }
            times[way].push_back(perf::stats(Probe::GpuUpload).lastMs());
        }
    }
    std::array<double, 3> median{};
    for (std::size_t way = 0; way < ways.size(); ++way) {
        std::sort(times[way].begin(), times[way].end());
        median[way] = times[way][times[way].size() / 2];
    }
    std::printf("GPU time of a 6000 x 4000 frame: fitted %.2f ms, moved and turned %.2f ms, in two steps %.2f ms\n", median[0], median[1],
                median[2]);
    check(median[0] > 0.0 && median[1] < median[0] + 2.0, "Placing a picture takes far more GPU time than fitting it.");
}

// --- Culling ----------------------------------------------------------------------

void culling() {
    const auto shows = [](const PictureShape& shape, const LookValues& values) {
        TimelineModel model;
        model.setCanvas(Hd);
        const int top = model.addClip("top.mov", FirstVideoTrack, 0, 30);
        model.addClip("low.mov", FirstVideoTrack + 1, 0, 30);
        model.setSourcePicture("top.mov", shape, false);
        model.setClipLook(top, lookWith(values));
        const TimelineClip* shown = model.shownVideoClipAt(5);
        return shown && shown->id == top;
    };
    const PictureShape gate{QSize(6000, 4000)};
    const auto mode = [](MediaFit fit) { return std::pair<int, float>(ClipLook::Scaling, static_cast<float>(fit)); };
    // Fill: 1280 rows, so 1180 px take it out; the canvas alone would say 1080.
    check(shows(gate, {mode(MediaFit::Fill), {ClipLook::PositionY, 1150.0F}}), "The part above the canvas is not counted.");
    check(!shows(gate, {mode(MediaFit::Fill), {ClipLook::PositionY, 1210.0F}}), "Fill: a clip outside is composed.");
    check(shows(gate, {mode(MediaFit::Original), {ClipLook::PositionX, 3900.0F}, {ClipLook::PositionY, -2500.0F}}), "1:1 pixels are not counted.");
    check(!shows(gate, {mode(MediaFit::Original), {ClipLook::PositionX, 4000.0F}}), "1:1: a clip outside is composed.");
    // 9:16 fitted is 607 px wide: gone at 1264, not at 1920.
    check(shows({QSize(1080, 1920)}, {{ClipLook::PositionX, 1240.0F}}), "9:16 is left out too early.");
    check(!shows({QSize(1080, 1920)}, {{ClipLook::PositionX, 1300.0F}}), "9:16 outside is composed.");
    // Turned by 90 degrees it is 1920 rows ... of 0.5625: 1080 across.
    check(shows({QSize(1080, 1920)}, {{ClipLook::PositionX, 1480.0F}, {ClipLook::Rotation, 90.0F}}), "The turned box is not the turned picture.");
    // Pixel aspect 2: 1440 x 1080 is 2.67 : 1, 720 rows.
    check(shows({QSize(1440, 1080), 2.0}, {{ClipLook::PositionY, 880.0F}}) && !shows({QSize(1440, 1080), 2.0}, {{ClipLook::PositionY, 930.0F}}),
          "Culling ignores the pixel aspect.");
    // A file nobody has looked into yet is only left out where that is certain.
    check(shows({}, {mode(MediaFit::Fill), {ClipLook::PositionY, 3000.0F}}) && !shows({}, {{ClipLook::PositionY, 1200.0F}}),
          "An unknown file is judged by a guess.");

    // Bars are canvas: what lies below shows there, moved or not.
    TimelineModel model;
    model.setCanvas(Hd);
    model.addClip("tall.mov", FirstVideoTrack, 0, 30);
    model.addClip("low.mov", FirstVideoTrack + 1, 0, 30);
    model.setSourcePicture("tall.mov", {QSize(1080, 1920)}, false);
    check(model.layersAt(5).below.size() == 1, "The clip below is missing beside a 9:16 clip.");
    model.setSourcePicture("tall.mov", {QSize(1440, 1080), 4.0 / 3.0}, false);
    check(model.layersAt(5).below.empty(), "A clip that covers the canvas asks for the one below.");
}

// --- Files ------------------------------------------------------------------------

void pixelAspectOfFiles(const QString& folder) {
    for (const char* container : {"mov", "mp4", "mkv"}) {
        for (const double stated : {1.0, 4.0 / 3.0, 1.5, 2.0}) {
            ToneFileSpec spec;
            spec.container = QString::fromLatin1(container);
            spec.seconds = 0.5;
            spec.pixelAspect = stated;
            const QString path = folder + QStringLiteral("/par%1.%2").arg(qRound(stated * 100)).arg(spec.container);
            QString error;
            require(writeToneFile(path, spec, &error), error);
            VideoMetadata facts;
            require(VideoProbe::read(path, &facts), "The file cannot be read.");
            VideoStreamDecoder decoder{VideoStreamDecoder::Options()};
            DecodedFrame frame;
            require(decoder.open(path, &error) && decoder.frameAt(0, &frame, &error), error);
            const QString what = QStringLiteral("%1, %2").arg(spec.container).arg(stated);
            check(std::abs(facts.shape().pixelAspect - stated) < 1e-3, what + QStringLiteral(": probed %1").arg(facts.shape().pixelAspect));
            check(std::abs(frame.picture.pixelAspect - stated) < 1e-3, what + QStringLiteral(": decoded %1").arg(frame.picture.pixelAspect));
            // Without a timeline (source monitor) it is shown in square pixels.
            const QSize shown = VideoFrameProcessing::shownSize(frame.picture);
            check(frame.picture.size == QSize(64, 64) && shown == QSize(static_cast<int>(std::lround(64 * stated)), 64), what + QStringLiteral(": shown size"));
        }
    }
    // A proxy is half as large, its pixels have the shape of the original's.
    ToneFileSpec spec;
    spec.seconds = 0.5;
    spec.pixelAspect = 2.0;
    const QString original = folder + QStringLiteral("/anamorphic.mov");
    QString error;
    require(writeToneFile(original, spec, &error), error);
    require(ProxyTranscoder::run(original, ProxyCodec::ProRes422Proxy, [](double) { return true; }, &error), error);
    VideoMetadata proxy;
    require(VideoProbe::read(ProxyFile::pathFor(original), &proxy), "The proxy cannot be read.");
    check(std::abs(proxy.shape().pixelAspect - 2.0) < 1e-3, "The proxy loses the pixel aspect.");

    VideoFrameDescriptor upright;
    upright.size = QSize(1440, 1080);
    upright.pixelAspect = 2.0;
    upright.rotationDegrees = 90;
    check(upright.shape() == PictureShape{QSize(1080, 1440), 0.5} && upright.shape().squareSize() == QSize(1080, 2880),
          "A turned file turns its pixels.");
}

// --- In the window ----------------------------------------------------------------

template <typename Widget>
Widget* widgetOf(QWidget& window) {
    for (QWidget* each : window.findChildren<QWidget*>()) {
        if (auto* found = dynamic_cast<Widget*>(each)) {
            return found;
        }
    }
    require(false, "A widget is missing.");
    return nullptr;
}

// A 3:2 video in the real window: filled by the box of the Inspector, at every
// viewer resolution, with a proxy and with effects on the timeline's format.
void fillInTheWindow(const QString& folder) {
    const QSize size(1536, 1024);
    const QString path = folder + QStringLiteral("/gate.mov");
    FFmpegVideoEncoder encoder;
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.resolution = size;
    QString error;
    require(encoder.open(path, format, FrameRate(24, 1), false, &error), error);
    QImage picture = striped(size).convertToFormat(QImage::Format_RGB32);
    for (int frame = 0; frame < 48; ++frame) {
        require(encoder.encodeVideoFrame(picture, frame, &error), error);
    }
    require(encoder.finish(&error), error);

    require(ProxyTranscoder::run(path, ProxyCodec::ProRes422Proxy, [](double) { return true; }, &error), error);

    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    window.importMediaPaths({path});
    auto* timeline = widgetOf<TimelineWidget>(window);
    QTest::qWait(300);
    require(timeline->loadClips({QJsonObject{{"source", path}, {"trackId", FirstVideoTrack}, {"startFrame", 0}, {"durationFrames", 48},
                                             {"sourceStartFrame", 0}, {"sourceRate", "24"}, {"sourceFrameCount", 48}}},
                                &error, FrameRate(24, 1), {}), error);
    clickClip(*timeline, timeline->clips().front());
    timeline->seekToFrame(3);
    require(QTest::qWaitFor([&] { return window.shownVideoFrame() != nullptr; }, 5000), "The viewer shows nothing.");
    QTest::qWait(300);
    auto* row = window.findChild<QWidget*>(QStringLiteral("clipInspector"))->findChild<QWidget*>(QStringLiteral("parameter_scaling"));
    auto* modes = row ? row->findChild<QComboBox*>() : nullptr;
    require(modes && modes->count() == MediaFitCount, "The Inspector has no box for the scaling mode.");

    // Share of the picture's height the red stripe takes, on the GPU.
    const auto stripe = [&] {
        QTest::qWait(400);
        VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba32F); // the project's is 8 bit; readable
        const QImage image = onViewer(std::make_shared<const VideoFrameDescriptor>(*window.shownVideoFrame()));
        int rows = 0;
        for (int y = 0; y < image.height() / 2; ++y) {
            const auto* p = reinterpret_cast<const float*>(image.constScanLine(y)) + image.width() / 2 * 4;
            rows += p[0] > 2.0F * p[1];
        }
        return static_cast<double>(rows) / image.height();
    };
    const auto expect = [&](const QString& what, double share) {
        const double seen = stripe();
        std::printf("window, %s: stripe %.4f of the height, expected %.4f\n", qPrintable(what), seen, share);
        check(std::abs(seen - share) < 0.006, QStringLiteral("%1: the stripe takes %2, not %3").arg(what).arg(seen).arg(share));
    };
    const double filled = (0.15 - 0.078125) / 0.84375;
    expect(QStringLiteral("Fit"), 0.15);
    modes->setCurrentIndex(1);
    expect(QStringLiteral("Fill"), filled);
    auto* resolutions = window.findChild<QComboBox*>(QStringLiteral("mainViewportModeResolution"));
    require(resolutions, "No box for the viewer resolution.");
    for (const int index : {2, 3, 1}) {
        resolutions->setCurrentIndex(index);
        expect(QStringLiteral("Fill at ") + resolutions->currentText(), filled);
    }
    auto* proxies = window.findChild<QAction*>(QStringLiteral("useProxiesAction"));
    proxies->setChecked(true);
    timeline->seekToFrame(5);
    expect(QStringLiteral("Fill from the proxy"), filled);
    check(window.shownVideoFrame()->storedScale == 2, "The proxy is not shown.");
    proxies->setChecked(false);
    modes->setCurrentIndex(0);
    expect(QStringLiteral("Fit again"), 0.15);

    // H fits the viewer in use; elsewhere the key is free.
    auto* viewer = window.findChild<QWidget*>(QStringLiteral("mainViewer"));
    auto* shown = dynamic_cast<ImageViewer*>(viewer);
    require(shown != nullptr, "The main viewer is missing.");
    window.activateWindow();
    require(QTest::qWaitForWindowActive(&window), "The window does not become active.");
    shown->setFocus();
    shown->setViewTransform({4.0, {120.0, -40.0}});
    QTest::keyClick(shown, Qt::Key_H);
    check(shown->viewTransform().isFit(), "H does not fit the picture.");
}

// --- Handles ----------------------------------------------------------------------

void handles() {
    double worst = 0.0;
    for (const Clip& file : files()) {
        for (const bool effectsOnCanvas : {false, true}) {
            const QSize& size = file.shape.size;
            const QPoint at(size.width() / 3, size.height() / 4);
            Clip clip = file;
            clip.picture = plate(size, QRect(at - QPoint(20, 20), QSize(40, 40)));
            clip.look = {{ClipLook::PositionX, -80.0F}, {ClipLook::PositionY, 45.0F}, {ClipLook::Rotation, 35.0F}, {ClipLook::ScaleX, 80.0F}};
            GpuCheck gpu(clip.picture);
            const Frame frame = render(gpu, {clip}, Hd, effectsOnCanvas);
            const VideoFrameProcessing::ClipRaster raster = VideoFrameProcessing::clipRaster(*frame.descriptor);
            const LayerWindow window = frame.shown.primary.look.window(size, frame.shown.canvas, effectsOnCanvas);
            check(raster.size == window.raster && (effectsOnCanvas || raster.size == size), "The handles use another raster than the effects.");
            const QPointF inRaster(window.picture.x() + static_cast<double>(at.x()) * window.picture.width() / size.width(),
                                   window.picture.y() + static_cast<double>(at.y()) * window.picture.height() / size.height());
            // A viewer of 960 x 600 widget pixels.
            const ViewerMapping viewer({}, VideoFrameProcessing::shownSize(*frame.descriptor), QSize(960, 600));
            const ViewerMapping mapping = viewer.ofRaster(raster.size, raster.toShown);
            const Shape shape = shapeOf(frame.viewer, 3);
            const QPointF seen = viewer.toWidget({shape.x, shape.y});
            const QPointF handle = mapping.toWidget(inRaster);
            const QPointF back = mapping.toPicture(handle) - inRaster;
            worst = std::max({worst, std::hypot(seen.x() - handle.x(), seen.y() - handle.y()), std::hypot(back.x(), back.y())});
        }
    }
    std::printf("handles: at most %.3f widget px beside the picture\n", worst);
    check(worst < 0.5, "The handles are not where the picture is.");
}

// --- Navigation -------------------------------------------------------------------

// Fills the box of the plate, in the raster of the clip.
class BoxOverlay final : public ViewerOverlay {
public:
    explicit BoxOverlay(const QRectF& box) : box_(box) {}
    void paint(QPainter& painter, const ViewerMapping& mapping) const override {
        painter.setTransform(mapping.toWidget(), true);
        painter.fillRect(box_, QColor(255, 0, 0));
    }
    bool press(const QPointF&, const ViewerMapping&, Qt::KeyboardModifiers) override { return false; }
    void move(const QPointF&, const ViewerMapping&, Qt::KeyboardModifiers) override {}
    void release(const QPointF&, const ViewerMapping&) override {}
    Qt::CursorShape cursorAt(const QPointF&, const ViewerMapping&) const override { return Qt::ArrowCursor; }

private:
    QRectF box_;
};

// Wheel, middle button and keys on the native window of the viewer, as the
// system sends them: the point under the pointer stays, the picture follows
// the hand, the handles lie on it, and no frame is made for any of it.
void navigation() {
    const QSize size(3000, 2000);
    const QRect box(900, 700, 300, 200);
    const Clip clip{"gate", {size}, plate(size, box), {{ClipLook::Scaling, 1.0F}, {ClipLook::Rotation, 90.0F}}};
    GpuCheck gpu(clip.picture);
    const Frame frame = render(gpu, {clip}, Hd, false);

    ImageViewer viewer;
    viewer.resize(1920, 1080);
    viewer.show();
    require(viewer.setVideoFrame(frame.descriptor), "The viewer does not take the frame.");
    auto* display = widgetOf<VulkanVideoViewer>(viewer);
    QWindow* native = nullptr;
    for (QWindow* each : QGuiApplication::allWindows()) {
        native = each->surfaceType() == QSurface::VulkanSurface ? each : native;
    }
    require(native && QTest::qWaitForWindowExposed(native) && QTest::qWaitFor([&] { return !viewer.snapshot(64).isNull(); }, 5000), "The viewer shows nothing.");
    QTest::qWait(200);

    const auto wheel = [&](const QPointF& at, double notches) {
        QWheelEvent event(at, native->mapToGlobal(at), {}, QPoint(0, static_cast<int>(std::lround(notches * 120.0))), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(native, &event);
    };
    const auto mouse = [&](QEvent::Type type, const QPointF& at, Qt::MouseButtons held) {
        QMouseEvent event(type, at, at, native->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::MiddleButton, held, Qt::NoModifier);
        QCoreApplication::sendEvent(native, &event);
    };
    // Where red or white is in the window, as presented.
    const auto extent = [&](bool overlay) {
        viewer.setOverlay(overlay ? std::make_shared<BoxOverlay>(box) : nullptr);
        QApplication::processEvents();
        const QImage image = display->grabWindow().convertToFormat(QImage::Format_RGB32);
        QRect area;
        for (int y = 0; y < image.height(); ++y) {
            const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                if (qRed(row[x]) > 200 && (overlay ? qGreen(row[x]) < 50 : qGreen(row[x]) > 200)) { // not the checkerboard
                    area |= QRect(x, y, 1, 1);
                }
            }
        }
        return area;
    };
    double apart = 0.0; // handles and picture, window pixels
    const auto together = [&](const char* when) {
        const QRect picture = extent(false);
        const QRect handles = extent(true);
        require(!picture.isEmpty() && !handles.isEmpty(), QStringLiteral("%1: nothing is seen").arg(QLatin1String(when)));
        apart = std::max<double>({apart, static_cast<double>(std::abs(picture.left() - handles.left())), static_cast<double>(std::abs(picture.top() - handles.top())),
                                  static_cast<double>(std::abs(picture.right() - handles.right())), static_cast<double>(std::abs(picture.bottom() - handles.bottom()))});
    };
    together("fit");

    // The wheel, to both ends and back, a touchpad's fractions too.
    const std::uint64_t uploads = perf::stats(Probe::GpuUpload).count;
    const std::uint64_t composed = perf::stats(Probe::FrameCompose).count;
    const QPointF at(1133.0, 401.0);
    const QPointF under = viewer.viewerMapping().toPicture(at);
    double drift = 0.0;
    double low = 1.0;
    double high = 1.0;
    const auto turn = [&](int count, double notches) {
        for (int i = 0; i < count; ++i) {
            const double before = viewer.viewTransform().zoom;
            wheel(at, notches);
            const double after = viewer.viewTransform().zoom;
            const bool atEnd = after == ViewerTransform::MinimumZoom || after == ViewerTransform::MaximumZoom || after == 1.0;
            check(atEnd || std::abs(after / before - std::pow(ViewerTransform::WheelStep, notches)) < 1e-2, "A notch is not the same step.");
            const QPointF now = viewer.viewerMapping().toWidget(under) - at;
            drift = std::max(drift, std::hypot(now.x(), now.y()));
            low = std::min(low, after);
            high = std::max(high, after);
        }
    };
    turn(16, 1.0);
    turn(30, -1.0);
    turn(14, 1.0);
    turn(10, 0.1);
    check(low == 0.1 && high == 16.0, "The wheel does not reach 0.1 and 16.");
    check(drift < 0.6, QStringLiteral("The point under the pointer moves by %1 px.").arg(drift)); // 0.5: back on fit
    together("zoomed");

    // The hand, in all directions; let go; let go unseen.
    const ViewerTransform start = viewer.viewTransform();
    mouse(QEvent::MouseButtonPress, {600, 500}, Qt::MiddleButton);
    for (const QPointF& to : {QPointF(700, 500), QPointF(420, 500), QPointF(600, 380), QPointF(600, 650), QPointF(655, 447)}) {
        mouse(QEvent::MouseMove, to, Qt::MiddleButton);
        check(viewer.viewTransform().zoom == start.zoom && viewer.viewTransform().pan == start.pan + (to - QPointF(600, 500)),
              "The picture does not follow the hand.");
    }
    mouse(QEvent::MouseButtonRelease, {655, 447}, Qt::NoButton);
    const ViewerTransform moved = viewer.viewTransform();
    mouse(QEvent::MouseMove, {900, 900}, Qt::NoButton);
    check(viewer.viewTransform() == moved, "The picture moves without the button.");
    together("moved");

    // Back to fit: double click, Shift+Z.
    mouse(QEvent::MouseButtonDblClick, {655, 447}, Qt::MiddleButton);
    mouse(QEvent::MouseButtonRelease, {655, 447}, Qt::NoButton);
    check(viewer.viewTransform().isFit(), "The double click does not fit the picture.");
    wheel(at, 3.0);
    QTest::keyClick(&viewer, Qt::Key_Z, Qt::ShiftModifier);
    check(viewer.viewTransform().isFit(), "Shift+Z does not fit the picture.");
    together("fit again");
    check(apart <= 1.0, QStringLiteral("The handles are %1 px beside the picture.").arg(apart));

    // What a move costs the GUI thread, with handles to draw and without.
    viewer.showMaximized();
    QTest::qWait(300);
    for (const bool overlay : {false, true}) {
        viewer.setOverlay(overlay ? std::make_shared<MaskOverlay>(MaskOverlay::Kind::Ellipse, std::vector<float>{0.5F, 0.5F, 0.3F, 0.3F, 0.0F, 10, 0, 1}) : nullptr);
        QApplication::processEvents();
        mouse(QEvent::MouseButtonPress, {600, 500}, Qt::MiddleButton);
        std::vector<double> events;
        std::vector<double> drawn;
        for (int i = 0; i < 200; ++i) {
            QElapsedTimer timer;
            timer.start();
            mouse(QEvent::MouseMove, QPointF(600 + i, 500 + i / 2), Qt::MiddleButton);
            events.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
            timer.restart();
            QCoreApplication::sendPostedEvents(&viewer, QEvent::MetaCall); // the handles
            drawn.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
            QTest::qWait(2);
        }
        mouse(QEvent::MouseButtonRelease, {800, 600}, Qt::NoButton);
        std::sort(events.begin(), events.end());
        std::sort(drawn.begin(), drawn.end());
        std::printf("navigation, %dx%d%s: a move %.4f ms (95 %%: %.4f), handles %.4f ms (95 %%: %.4f)\n", viewer.width(), viewer.height(),
                    overlay ? " with handles" : "", events[100], events[190], drawn[100], drawn[190]);
        check(events[100] < 0.2, "A move of the picture holds up the window.");
    }
    check(perf::stats(Probe::GpuUpload).count == uploads && perf::stats(Probe::FrameCompose).count == composed,
          "Zoom or pan makes a frame again.");
    std::printf("navigation: the point under the pointer stays within %.3f px, handles within %.0f px\n", drift, apart);
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    VulkanVideoSettings::setColorPipeline({});
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba32F);
    scalingModes();
    fillShowsTheMiddle();
    culling();
    passes();
    gpuTime();
    pixelAspectOfFiles(temporary.path());
    undistorted();
    handles();
    formats();
    openGate();
    navigation();
    fillInTheWindow(temporary.path()); // last: the window sets the colours of its project
    return finish("aspect_overscan_tests");
}
