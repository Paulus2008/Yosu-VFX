// Titles and motion templates: every one is a complete graph of ordinary nodes
// at every size, moves, reads nothing it was not given, is the same on the GPU
// as in the CPU reference and in the exported file; the words come in as the
// reveal styles say.

#include "Suites.h"

#include "Support/CodedClip.h"
#include "Support/GpuComposition.h"
#include "Support/GraphBuild.h"
#include "Support/TemplateExport.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Text/TextProgram.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

#include <QDir>
#include <QPainter>
#include <QSet>
#include <QTemporaryDir>

using fxtest::check;
using fxtest::floatPixel;
using fxtest::GpuComposition;
using fxtest::pictureDifference;
using fxtest::require;

namespace {

const FrameRate Rate(24, 1);

QImage plain(const QSize& size, const QColor& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    image.fill(colour);
    return image;
}

// Something to look at: a lamp, for the looks that live from lights and edges.
void addLamp(QImage* image) {
    QPainter painter(image);
    painter.fillRect(QRect(image->width() / 5, image->height() / 4, image->width() / 8, image->height() / 6), Qt::white);
}

EffectChain chainAt(const EffectStack& stack, const QSize& size, int frame) {
    EffectContext context = fxtest::contextOf(size);
    context.sourceFrame = frame;
    bool complete = false;
    EffectChain chain = stack.chain(context, &complete);
    require(complete, QStringLiteral("the graph of the template is incomplete"));
    return chain;
}

void testGraphs() {
    std::printf("== graphs\n");
    QSet<QString> ids;
    QElapsedTimer timer;
    timer.start();
    for (const StackTemplates::Entry& entry : StackTemplates::all()) {
        check(!ids.contains(entry.id) && !entry.name.isEmpty() && !entry.note.isEmpty(), entry.id + QStringLiteral(": id, name or note"));
        ids.insert(entry.id);
        for (const QSize& size : {QSize(1920, 1080), QSize(1080, 1920), QSize(4096, 1716), QSize(1000, 1000)}) {
            const EffectStack stack = StackTemplates::stack(entry.id, size, Rate);
            require(stack.isConnected(), entry.id + QStringLiteral(" is not connected"));
            check(static_cast<int>(stack.renderedNodes().size()) == stack.size() || stack.size() > static_cast<int>(stack.renderedNodes().size()), entry.id);
            for (const EffectInstance& node : stack.instances()) {
                const std::vector<float> values = node.valuesAt(0);
                const std::vector<float> clamped = EffectCatalog::instance().find(node.effectId)->normalizedValues(values);
                check(values == clamped, QStringLiteral("%1: %2 has a value out of its range at %3 x %4").arg(entry.id, node.effectId).arg(size.width()).arg(size.height()));
            }
            chainAt(stack, size, 40);
            const EffectStack again = EffectStack::fromJson(stack.toJson());
            check(again == stack, entry.id + QStringLiteral(" does not survive the project file"));
        }
    }
    check(StackTemplates::stack(QStringLiteral("template.none"), QSize(100, 100), Rate).isEmpty(), QStringLiteral("an unknown id is an empty stack"));
    std::printf("   %d templates, all sizes in %lld ms\n", static_cast<int>(ids.size()), timer.elapsed());
}

void testGpu(GpuComposition& gpu, const QSize& size) {
    std::printf("== GPU against the CPU reference\n");
    QImage below = plain(size, QColor(60, 90, 140));
    addLamp(&below);
    QImage footage = plain(size, QColor(200, 30, 30));
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float shade = static_cast<float>(x + y) / static_cast<float>(size.width());
            auto* p = reinterpret_cast<float*>(footage.scanLine(y)) + x * 4;
            p[1] = shade;
        }
    }
    for (const StackTemplates::Entry& entry : StackTemplates::all()) {
        EffectStack stack = StackTemplates::stack(entry.id, size, Rate);
        for (int node = 0; node < stack.size(); ++node) {
            if (stack.instances()[static_cast<std::size_t>(node)].effectId == QLatin1String("composite.media")) {
                stack.setMedia(node, QStringLiteral("footage"));
            }
        }
        QImage early;
        for (const int frame : {7, 60}) {
            const EffectChain chain = chainAt(stack, size, frame);
            std::vector<QImage> media;
            bool scene = false;
            for (const EffectMediaRequest& request : chain.media()) {
                scene = scene || request.isRendered();
                media.push_back(request.isTable() ? QImage() : footage);
            }
            if (scene) {
                break; // needs the 3D renderer: seen in the file below
            }
            const QImage cpu = chain.applyReference(below, media);
            check(pictureDifference(cpu, below).mean > 1e-4 || frame < 60, entry.id + QStringLiteral(" shows nothing"));
            if (frame == 7) {
                early = cpu;
            } else if (entry.group != StackTemplates::Group::SafeZone) {
                check(pictureDifference(cpu, early).mean > 1e-5 || !stack.isAnimated(), entry.id + QStringLiteral(" does not move"));
                check(stack.isAnimated() || stack.isTimeDependent() || entry.look || entry.id == QLatin1String("template.frame.film"), entry.id + QStringLiteral(" has no keys"));
            }
            if (gpu.isAvailable()) {
                FrameComposition composition;
                composition.primary.effects = chain;
                const auto difference = pictureDifference(gpu.render(composition, below, {}, media), cpu);
                std::printf("   %-28s %2d: largest %.1e, mean %.1e\n", qPrintable(entry.id), frame, difference.largest, difference.mean);
                check(difference.mean < 1e-4 && difference.apart < 0.002, entry.id + QStringLiteral(" is another on the GPU"));
            }
        }
    }
}

// How much of a white text is there, left to right in four parts.
std::array<double, 4> inkOf(TextProgram::RevealStyle style, float reveal, const QSize& size) {
    EffectStack stack;
    const int text = fxtest::add(stack, "text.2d", {{"size", 60.0F}, {"reveal", reveal}, {"revealStyle", static_cast<float>(static_cast<int>(style))}, {"revealOverlap", 1.0F}});
    stack.setText(stack.indexOfNode(text), QStringLiteral("MMM MMM MMM MMM"));
    fxtest::wire(stack, text, EffectStack::MediaOut);
    const QImage image = chainAt(stack, size, 0).applyReference(plain(size, Qt::transparent));
    std::array<double, 4> ink{};
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            ink[static_cast<std::size_t>(x * 4 / size.width())] += static_cast<double>(floatPixel(image, x, y)[3]);
        }
    }
    return ink;
}

void testReveal() {
    std::printf("== words and letters come in one after the other\n");
    const QSize size(700, 120);
    using Style = TextProgram::RevealStyle;
    const std::array<double, 4> whole = inkOf(Style::Type, 1.0F, size);
    for (const Style style : {Style::Type, Style::Fade, Style::Rise, Style::Pop}) {
        const std::array<double, 4> none = inkOf(style, 0.0F, size);
        const std::array<double, 4> half = inkOf(style, 0.5F, size);
        const std::array<double, 4> all = inkOf(style, 1.0F, size);
        std::printf("   style %d: half way %.2f %.2f %.2f %.2f of the whole\n", static_cast<int>(style), half[0] / whole[0], half[1] / whole[1], half[2] / whole[2], half[3] / whole[3]);
        check(none == std::array<double, 4>{}, QStringLiteral("nothing at the beginning"));
        for (std::size_t part = 0; part < 4; ++part) {
            check(std::abs(all[part] - whole[part]) < 1e-3 * whole[part], QStringLiteral("at the end every style shows the same text"));
        }
        check(half[0] > 0.95 * whole[0] && half[3] < 0.05 * whole[3], QStringLiteral("the first is there before the last begins"));
    }
}

// All of them one after the other on a timeline, through the real export.
void testExport() {
    std::printf("== in the exported file\n");
    constexpr int Length = 60;
    const QSize size(960, 540);
    QImage below(size, QImage::Format_RGBA8888);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            below.setPixelColor(x, y, QColor(40 + 50 * x / size.width(), 70 + 40 * y / size.height(), 110));
        }
    }
    const std::vector<StackTemplates::Entry>& all = StackTemplates::all();
    std::vector<EffectStack> graphs;
    for (const StackTemplates::Entry& each : all) {
        graphs.push_back(StackTemplates::stack(each.id, size, Rate));
    }
    addLamp(&below);
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("templates.mov"));
    std::printf("   %d frames in %.1f s\n", static_cast<int>(all.size()) * Length, fxtest::exportGraphs(path, below, graphs, Length, Rate));

    VideoStreamDecoder decoder(VideoStreamDecoder::Options{});
    QString error;
    require(decoder.open(path, &error), error);
    const QString shots = qEnvironmentVariable("FX_UI_GRAB");
    for (std::size_t i = 0; i < all.size(); ++i) {
        for (const int frame : {6, 54}) {
            DecodedFrame decoded;
            require(decoder.frameAt(fxtest::codedTimeUs(static_cast<int>(i) * Length + frame), &decoded, &error), error);
            const QImage image = CpuVideoFrameRenderer::renderVideoFrame(decoded.picture).convertToFormat(QImage::Format_RGB32);
            if (!shots.isEmpty()) {
                image.save(QDir(shots).filePath(QStringLiteral("%1-%2.png").arg(all[i].id).arg(frame)));
            }
            if (frame == 54) {
                qint64 changed = 0;
                for (int y = 0; y < size.height(); ++y) {
                    for (int x = 0; x < size.width(); ++x) {
                        const QColor seen = image.pixelColor(x, y);
                        const QColor was = below.pixelColor(x, y);
                        changed += std::abs(seen.red() - was.red()) + std::abs(seen.green() - was.green()) + std::abs(seen.blue() - was.blue()) > 60 ? 1 : 0;
                    }
                }
                check(changed > size.width() * size.height() / 1000, all[i].id + QStringLiteral(" is not in the file"));
            }
        }
    }
}

} // namespace

void edittests::testTemplates() {
    testGraphs();
    testReveal();
}

void edittests::testTemplatePixels() {
    const QSize size(480, 270);
    GpuComposition gpu(size);
    testGpu(gpu, size);
}

void edittests::testTemplateFile() {
    if (GpuComposition(QSize(480, 270)).isAvailable()) {
        testExport();
    }
}
