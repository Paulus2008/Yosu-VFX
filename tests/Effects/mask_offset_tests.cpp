// Masks grown and shrunk by a true distance: squares, discs and slanted edges
// against distances computed here, offsets inside the shapes themselves, keyers,
// a glow through a grown mask, projects from before; the GPU against the CPU
// reference, whole and in tiles; the time at UHD.
//
// Exits with 0 and a "skipped" note for the GPU part without a Vulkan device.
#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Kernels/MaskOffset.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <functional>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::require;
using fxtest::wire;

namespace {

constexpr float Pi = 3.14159265F;

// A picture whose alpha is `level` at the middle of each pixel.
QImage maskOf(const QSize& size, const std::function<float(float, float)>& level) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const float m = level(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F);
            std::fill(row + x * 4, row + x * 4 + 4, m);
        }
    }
    return image;
}

float covered(float distance) { return std::clamp(0.5F - distance, 0.0F, 1.0F); }

float alphaAt(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y))[x * 4 + 3]; }

EffectChain offsetChain(float offset, float softness = 0.0F) {
    EffectChain chain;
    require(MaskOffset::append(&chain, offset, softness), QStringLiteral("the passes are appended"));
    return chain;
}

// Largest and mean difference of the mask to an edge at `distance` = 0, in pixels:
// the coverage of an antialiased edge is its position.
struct Error {
    float worst = 0.0F;
    double mean = 0.0;
};
Error errorOf(const QImage& mask, const std::function<float(float, float)>& distance) {
    Error error;
    int edge = 0;
    for (int y = 0; y < mask.height(); ++y) {
        for (int x = 0; x < mask.width(); ++x) {
            const float wanted = covered(distance(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F));
            const float off = std::abs(alphaAt(mask, x, y) - wanted);
            error.worst = std::max(error.worst, off);
            if (wanted > 0.0F && wanted < 1.0F) {
                error.mean += off;
                ++edge;
            }
        }
    }
    error.mean /= std::max(edge, 1);
    return error;
}

float boxDistance(float x, float y, float halfWidth, float halfHeight) {
    const float qx = std::abs(x) - halfWidth;
    const float qy = std::abs(y) - halfHeight;
    return std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F)) + std::min(std::max(qx, qy), 0.0F);
}

void testDistances() {
    const QSize size(420, 360);
    const float cx = 210.3F;
    const float cy = 179.6F;
    const auto disc = [&](float radius) { return [=](float x, float y) { return std::hypot(x - cx, y - cy) - radius; }; };
    for (const float offset : {-60.0F, -40.0F, -7.5F, -1.0F, 0.6F, 3.0F, 12.0F, 29.0F, 34.0F, 85.0F}) {
        const auto before = disc(80.0F);
        const QImage grown = offsetChain(offset).applyReference(maskOf(size, [&](float x, float y) { return covered(before(x, y)); }));
        const Error error = errorOf(grown, disc(80.0F + offset));
        std::printf("disc, %6.1f px: %.3f px at most, %.4f on average\n", static_cast<double>(offset), static_cast<double>(error.worst), error.mean);
        check(error.worst < 0.2F && error.mean < 0.05, QStringLiteral("a disc moved by %1 px").arg(offset));
    }
    // A turned square: round corners outside, sharp ones inside.
    const float c = std::cos(0.4F);
    const float s = std::sin(0.4F);
    const auto square = [&](float half) {
        return [=](float x, float y) { return boxDistance(c * (x - cx) + s * (y - cy), c * (y - cy) - s * (x - cx), half, half); };
    };
    const QImage sharp = maskOf(size, [&](float x, float y) { return covered(square(70.0F)(x, y)); });
    for (const float offset : {4.0F, 20.0F, 60.0F}) {
        const auto rounded = [&](float x, float y) { return square(70.0F)(x, y) - offset; };
        const Error grown = errorOf(offsetChain(offset).applyReference(sharp), rounded);
        const Error shrunk = errorOf(offsetChain(-offset).applyReference(sharp), square(70.0F - offset));
        std::printf("square, %4.1f px: grown %.3f / %.4f, shrunk %.3f / %.4f\n", static_cast<double>(offset), static_cast<double>(grown.worst),
                    grown.mean, static_cast<double>(shrunk.worst), shrunk.mean);
        // Where a corner is within its pixel is not in the mask: up to a pixel there.
        const QImage mask = offsetChain(offset).applyReference(sharp);
        bool within = true;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                const float d = rounded(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F);
                within = within && alphaAt(mask, x, y) >= covered(d + 1.0F) - 1e-3F && alphaAt(mask, x, y) <= covered(d - 1.0F) + 1e-3F;
            }
        }
        check(within && grown.mean < 0.15 && shrunk.worst < 0.2F && shrunk.mean < 0.03, QStringLiteral("a turned square moved by %1 px").arg(offset));
    }
    // Softness: a smooth ramp of this width about the moved edge.
    const QImage soft = offsetChain(10.0F, 40.0F).applyReference(maskOf(size, [&](float x, float y) { return covered(disc(80.0F)(x, y)); }));
    float worst = 0.0F;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float t = std::clamp(0.5F - disc(90.0F)(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F) / 40.0F, 0.0F, 1.0F);
            worst = std::max(worst, std::abs(alphaAt(soft, x, y) - t * t * (3.0F - 2.0F * t)));
        }
    }
    check(worst < 0.02F, QStringLiteral("a soft edge follows the distance (%1 off)").arg(worst));
}

void testEdgeCases() {
    const QSize size(64, 40);
    check(offsetChain(0.0F).passes().empty(), QStringLiteral("no offset costs no pass"));
    for (const float level : {0.0F, 1.0F, 0.3F, 0.7F}) {
        for (const float offset : {-250.0F, 250.0F}) {
            const QImage flat = offsetChain(offset).applyReference(maskOf(size, [&](float, float) { return level; }));
            check(alphaAt(flat, 0, 0) == (level >= 0.5F ? 1.0F : 0.0F) && alphaAt(flat, 63, 39) == alphaAt(flat, 0, 0),
                  QStringLiteral("a mask without an edge has nothing to move"));
        }
    }
    // One pixel, a hair, odd sizes; the frame is no edge.
    const QImage dot = offsetChain(5.0F).applyReference(maskOf({33, 31}, [](float x, float y) { return x == 16.5F && y == 15.5F ? 1.0F : 0.0F; }));
    check(alphaAt(dot, 16, 15) == 1.0F && alphaAt(dot, 20, 15) == 1.0F && alphaAt(dot, 16, 22) == 0.0F, QStringLiteral("a single pixel becomes a disc"));
    const QImage gone = offsetChain(-3.0F).applyReference(maskOf(size, [](float x, float) { return x == 20.5F ? 1.0F : 0.0F; }));
    check(alphaAt(gone, 20, 20) == 0.0F, QStringLiteral("a thin line shrinks away"));
    const QImage half = offsetChain(-6.0F).applyReference(maskOf(size, [](float x, float) { return x < 30.0F ? 1.0F : 0.0F; }));
    check(alphaAt(half, 0, 0) == 1.0F && alphaAt(half, 23, 20) == 1.0F && alphaAt(half, 24, 20) == 0.0F,
          QStringLiteral("a mask cut by the frame shrinks at its own edge only"));
    const QImage single = offsetChain(9.0F).applyReference(maskOf({1, 1}, [](float, float) { return 1.0F; }));
    check(alphaAt(single, 0, 0) == 1.0F, QStringLiteral("a picture of one pixel"));
    EffectChain wide;
    require(MaskOffset::append(&wide, 1e9F, 1e9F), QStringLiteral("clamped"));
    check(wide.passes().back().parameters[0] == MaskOffset::Maximum, QStringLiteral("the offset is clamped"));
}

// Shapes that know their distance: the same edge as a shape of the other size.
void testShapes() {
    const QSize size(400, 300);
    QImage black(size, QImage::Format_RGBA32FPx4);
    black.fill(Qt::black);
    const auto alone = [&](const char* id, const std::vector<std::pair<const char*, float>>& values) {
        EffectStack stack;
        wire(stack, add(stack, id, values), EffectStack::MediaOut);
        const EffectChain chain = chainOf(stack, size);
        check(chain.passes().size() == 1, QStringLiteral("%1: the offset is no pass of its own").arg(QLatin1String(id)));
        return chain.applyReference(black);
    };
    const auto apart = [&](const QImage& a, const QImage& b) {
        float worst = 0.0F;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                worst = std::max(worst, std::abs(alphaAt(a, x, y) - alphaAt(b, x, y)));
            }
        }
        return worst;
    };
    // 20 px less on every side of 200 x 150, but for the feather around the corners;
    // a disc of radius 75 as one of 95.
    const QImage shrunkBox = alone("mask.rectangle", {{"feather", 8.0F}, {"offset", -20.0F}});
    const QImage smallBox = alone("mask.rectangle", {{"feather", 8.0F}, {"width", 160.0F / 400.0F}, {"height", 110.0F / 300.0F}});
    bool same = true;
    for (int i = 0; i < size.height(); ++i) {
        same = same && std::abs(alphaAt(shrunkBox, 200, i) - alphaAt(smallBox, 200, i)) < 1e-3F &&
               std::abs(alphaAt(shrunkBox, i + 50, 150) - alphaAt(smallBox, i + 50, 150)) < 1e-3F;
    }
    check(same && std::abs(alphaAt(shrunkBox, 121, 95) - alphaAt(smallBox, 121, 95)) < 0.1F,
          QStringLiteral("a rectangle shrinks to a smaller one, its feather stays"));
    check(apart(alone("mask.ellipse", {{"feather", 12.0F}, {"width", 150.0F / 400.0F}, {"offset", 20.0F}}),
                alone("mask.ellipse", {{"feather", 12.0F}, {"width", 190.0F / 400.0F}, {"height", 190.0F / 300.0F}})) < 1e-2F,
          QStringLiteral("a disc grows to a larger one, its feather stays"));
    for (const char* id : {"mask.spline", "mask.bezier"}) {
        const auto areaOf = [&](float offset) {
            const QImage mask = alone(id, {{"feather", 0.0F}, {"offset", offset}});
            double sum = 0.0;
            for (int y = 0; y < size.height(); ++y) {
                for (int x = 0; x < size.width(); ++x) {
                    sum += alphaAt(mask, x, y);
                }
            }
            return sum;
        };
        // Steiner: a convex shape grows by perimeter * d + pi * d^2.
        const double area = areaOf(0.0F);
        const double grown = areaOf(10.0F) - area;
        const double shrunk = area - areaOf(-10.0F);
        check(grown > shrunk && std::abs((grown - shrunk) / (2.0 * Pi * 100.0) - 1.0) < 0.2, QStringLiteral("%1 moves its edge evenly").arg(QLatin1String(id)));
    }
    // Projects from before have no value for it.
    for (const char* id : {"mask.rectangle", "mask.ellipse", "mask.spline", "mask.bezier", "mask.luma", "mask.chroma"}) {
        const EffectDefinition* definition = EffectCatalog::instance().find(QString::fromLatin1(id));
        bool found = false;
        for (const EffectParameter& parameter : definition->parameters()) {
            found = found || (parameter.id == QLatin1String("offset") && parameter.missingValue == 0.0F && parameter.unit == QLatin1String("px"));
        }
        check(found, QStringLiteral("%1 has an offset that older projects lack").arg(QLatin1String(id)));
    }
}

// Light spills over the edge of an object once its mask is grown.
EffectStack glowGraph(float offset, float softness) {
    EffectStack stack;
    const int luma = add(stack, "mask.luma", {{"low", 0.4F}, {"offset", offset}, {"edgeSoftness", softness}});
    const int glow = add(stack, "stylize.glow", {{"threshold", 0.2F}});
    wire(stack, EffectStack::MediaIn, luma);
    wire(stack, EffectStack::MediaIn, glow);
    wire(stack, luma, glow, EffectPorts::Mask);
    wire(stack, glow, EffectStack::MediaOut);
    return stack;
}

QImage lamp(const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const float m = covered(std::hypot(static_cast<float>(x) + 0.5F - 0.5F * static_cast<float>(size.width()),
                                               static_cast<float>(y) + 0.5F - 0.5F * static_cast<float>(size.height())) - 40.0F);
            const float pixel[4] = {4.0F * m, 3.0F * m, m, 1.0F};
            std::copy(pixel, pixel + 4, row + x * 4);
        }
    }
    return image;
}

void testGlow() {
    const QSize size(240, 200);
    const QImage picture = lamp(size);
    const auto red = [&](const QImage& image, int x) { return reinterpret_cast<const float*>(image.constScanLine(100))[x * 4]; };
    const QImage cut = chainOf(glowGraph(0.0F, 0.0F), size).applyReference(picture);
    const QImage spilt = chainOf(glowGraph(30.0F, 20.0F), size).applyReference(picture);
    // The edge of the lamp is at x = 160.
    check(red(cut, 165) < 1e-4F, QStringLiteral("a mask on the object cuts its halo off"));
    check(red(spilt, 165) > 0.01F && red(spilt, 175) > 0.0F && red(spilt, 175) < red(spilt, 165) && red(spilt, 215) < 1e-4F,
          QStringLiteral("a grown mask lets it fade out beyond the edge"));
}

void testGpu() {
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("GPU part skipped: %s\n", qPrintable(error));
        return;
    }
    const QSize size(421, 317); // no multiple of a cell
    fxtest::GpuCheck gpu(maskOf(size, [](float x, float y) {
        return std::max(covered(boxDistance(0.9F * (x - 150.0F) + 0.4359F * (y - 140.0F), 0.9F * (y - 140.0F) - 0.4359F * (x - 150.0F), 80.0F, 31.0F)),
                        covered(std::hypot(x - 300.0F, y - 220.0F) - 44.0F));
    }));
    for (const float offset : {-22.0F, -3.4F, 0.7F, 9.0F, 31.0F, 77.0F, 250.0F}) {
        gpu.compare(qPrintable(QStringLiteral("offset %1").arg(static_cast<double>(offset))), offsetChain(offset, offset > 8.0F ? 14.0F : 0.0F));
    }
    fxtest::GpuCheck scene(lamp({240, 200}));
    scene.compare("glow through a grown mask", chainOf(glowGraph(30.0F, 20.0F), {240, 200}));
    for (const char* id : {"mask.rectangle", "mask.ellipse", "mask.spline", "mask.bezier"}) {
        EffectStack stack;
        wire(stack, add(stack, id, {{"offset", 13.5F}, {"feather", 9.0F}}), EffectStack::MediaOut);
        scene.compare(id, chainOf(stack, {240, 200}));
    }
    // Time: many in a row against none, so transfers cancel out.
    const QSize uhd(3840, 2160);
    ExportComposition frame;
    frame.primary = {nullptr, maskOf(uhd, [](float x, float y) { return covered(std::hypot(x - 1900.0F, y - 1000.0F) - 700.0F); })};
    ExportRenderSettings settings;
    settings.outputSize = uhd;
    settings.outputBits = 32;
    settings.alpha = true;
    VulkanExportRenderer renderer;
    require(renderer.configure(settings, &error), error);
    constexpr int Repeats = 40;
    const auto time = [&](float offset) {
        EffectChain chain;
        for (int i = 0; i < Repeats && offset != 0.0F; ++i) {
            require(MaskOffset::append(&chain, i % 2 == 0 ? offset : -offset, 0.0F), QStringLiteral("a pass"));
        }
        frame.composition.primary.effects = chain;
        double best = 1e30;
        for (int run = 0; run < 4; ++run) {
            QImage image;
            QElapsedTimer timer;
            timer.start();
            require(renderer.render(frame, &image, &error), error);
            best = std::min(best, static_cast<double>(timer.nsecsElapsed()) / 1e6);
        }
        return best;
    };
    const double plain = time(0.0F);
    for (const float offset : {5.0F, 30.0F, 100.0F, 250.0F}) {
        std::printf("3840 x 2160, %3.0f px: %.2f ms\n", static_cast<double>(offset), (time(offset) - plain) / Repeats);
    }
}

// A grown mask on a 3D surface: the picture its cutout, its glow and a projection
// read is the grown one.
void testMaterial() {
    const auto areaOf = [](float offset, int port) {
        EffectStack stack;
        const int mask = add(stack, "mask.ellipse", {{"width", 0.3F}, {"height", 0.3F}, {"feather", 0.0F}, {"offset", offset}});
        const int mesh = add(stack, "scene3d.mesh", {{"alphaMode", 1.0F}});
        const int render = add(stack, "scene3d.render");
        wire(stack, mask, mesh, port);
        wire(stack, mesh, render);
        wire(stack, render, EffectStack::MediaOut);
        const EffectChain chain = chainOf(stack, QSize(320, 180));
        require(chain.media().size() == 1 && chain.media()[0].scene && chain.media()[0].scene->pictures.size() == 1, QStringLiteral("one picture in the scene"));
        const QImage worn = chain.media()[0].scene->pictures[0].chain->applyReference(maskOf(QSize(320, 180), [](float, float) { return 0.0F; }));
        double sum = 0.0;
        for (int y = 0; y < worn.height(); ++y) {
            for (int x = 0; x < worn.width(); ++x) {
                sum += static_cast<double>(reinterpret_cast<const float*>(worn.constScanLine(y))[x * 4 + 3]);
            }
        }
        return sum;
    };
    for (const int port : {EffectPorts::Second, EffectPorts::EmissionMap}) {
        const double before = areaOf(0.0F, port);
        const double grown = areaOf(10.0F, port);
        // Of a convex outline: circumference times the offset, and a disc.
        const double low = 2.0 * std::sqrt(3.14159265 * before) * 10.0;
        check(before > 1000.0 && grown - before > 0.95 * low && grown - before < 1.4 * low + 314.0,
              QStringLiteral("On a 3D material the mask covers %1 px, grown %2").arg(before).arg(grown));
    }
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testDistances();
    testEdgeCases();
    testShapes();
    testGlow();
    testMaterial();
    testGpu();
    return fxtest::finish("mask_offset_tests");
}
