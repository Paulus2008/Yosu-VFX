// ZDefocus: what depth values mean, the shapes of the bokeh, no bleeding across
// the focus, where the depth comes from; the CPU reference and (with a Vulkan
// device) the GPU against it, and what a frame costs there.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Defocus/DefocusProgram.h"
#include "backend/Effects/Defocus/FocusProbe.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>

using fxtest::add;
using fxtest::check;
using fxtest::GpuCheck;
using fxtest::require;
using fxtest::wire;

namespace {

using Settings = DefocusProgram::Settings;
using Colour = std::array<float, 4>;

QImage pictureOf(const QSize& size, const std::function<Colour(int, int)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x, p += 4) {
            const Colour value = colour(x, y);
            std::copy(value.begin(), value.end(), p);
        }
    }
    return image;
}

QImage depthOf(const QSize& size, const std::function<float(int, int)>& z) {
    return pictureOf(size, [&](int x, int y) {
        const float value = z(x, y);
        return Colour{value, value, value, 1.0F};
    });
}

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

using Values = std::vector<std::pair<const char*, float>>;

// Media In with the depth of a second file.
EffectChain chainOf(const Values& values, const QSize& size) {
    EffectStack stack;
    EffectInstance media = EffectStack::instanceOf(QStringLiteral("composite.media"));
    media.media = QStringLiteral("C:/shots/depth.exr");
    const int depth = stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(media)))].nodeId;
    const int node = add(stack, "blur.zdefocus", values);
    wire(stack, EffectStack::MediaIn, node);
    wire(stack, depth, node, EffectPorts::Second);
    wire(stack, node, EffectStack::MediaOut);
    return fxtest::chainOf(stack, size);
}

QImage defocused(const Values& values, const QImage& picture, const QImage& depth) {
    return chainOf(values, picture.size()).applyReference(picture, {depth});
}

float largestDifference(const QImage& a, const QImage& b) {
    float worst = 0.0F;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width() * 4; ++x) {
            worst = std::max(worst, std::abs(at(a, 0, y)[x] - at(b, 0, y)[x]));
        }
    }
    return worst;
}

void testDepth() {
    using DefocusProgram::Depth;
    using DefocusProgram::distanceOf;
    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float Inf = std::numeric_limits<float>::infinity();
    check(distanceOf(4.0F, Depth::Distance, 0, 0) == 4.0F && distanceOf(0.25F, Depth::Inverse, 0, 0) == 4.0F &&
              std::abs(distanceOf(0.5F, Depth::Normalized, 2.0F, 6.0F) - 4.0F) < 1e-6F,
          "Z, 1/Z and 0..1 mean one distance");
    for (const Depth depth : {Depth::Distance, Depth::Inverse}) {
        for (const float nothing : {0.0F, -3.0F, NaN, Inf}) {
            check(std::isinf(distanceOf(nothing, depth, 0, 0)), QStringLiteral("%1 is no depth").arg(nothing));
        }
    }
    const QSize size(96, 64);
    const QImage picture = pictureOf(size, [](int x, int y) {
        return Colour{(x / 4 + y / 4) % 2 ? 0.9F : 0.1F, 0.01F * static_cast<float>(x), 0.3F, 1.0F};
    });
    const auto z = [](int x, int) { return 2.0F + 0.08F * static_cast<float>(x); };
    const Values look{{"focalPlane", 5.0F}, {"maximumBlur", 9.0F}, {"size", 1.0F}};
    const auto with = [&look](Values more) {
        more.insert(more.end(), look.begin(), look.end());
        return more;
    };
    const QImage direct = defocused(look, picture, depthOf(size, z));
    const QImage inverse = defocused(with({{"convention", 1.0F}}), picture, depthOf(size, [&](int x, int y) { return 1.0F / z(x, y); }));
    const QImage normal = defocused(with({{"convention", 2.0F}, {"near", 1.0F}, {"far", 11.0F}}), picture,
                                    depthOf(size, [&](int x, int y) { return (z(x, y) - 1.0F) / 10.0F; }));
    check(largestDifference(direct, inverse) < 2e-3F && largestDifference(direct, normal) < 2e-3F, "the conventions give one picture");
    check(largestDifference(direct, picture) > 0.1F, "and a blurred one");
    // The zone in focus is untouched, to the bit.
    const QImage zone = defocused(with({{"depthOfField", 4.0F}}), picture, depthOf(size, z));
    bool same = true;
    for (int x = 0; x < size.width(); ++x) {
        if (std::abs(z(x, 0) - 5.0F) < 1.9F && x > 24 && x < 58) {
            same = same && std::equal(at(zone, x, 30), at(zone, x, 30) + 4, at(picture, x, 30));
        }
    }
    check(same, "the depth of field is sharp");
    // Broken values blur like the far end and spoil nothing.
    const QImage broken = defocused(look, picture, depthOf(size, [&](int x, int y) {
        return x % 7 == 0 ? NaN : (y % 11 == 0 ? -Inf : z(x, y));
    }));
    bool finite = true;
    for (int y = 0; y < size.height(); ++y) {
        finite = finite && std::all_of(at(broken, 0, y), at(broken, 0, y) + size.width() * 4, [](float v) { return std::isfinite(v); });
    }
    check(finite, "NaN and infinity in the depth stay out of the picture");
}

// One bright point behind the focus: the disc it becomes.
struct Disc {
    double energy = 0.0;
    int width = 0;
    int height = 0;
    double area = 0.0; // px above half of the middle
    QImage picture;
};

Disc discOf(const Values& bokeh, float radius, QPoint point = {128, 128}) {
    const QSize size(256, 256);
    const QImage picture = pictureOf(size, [&](int x, int y) {
        const float v = QPoint(x, y) == point ? 1000.0F : 0.0F;
        return Colour{v, v, v, 1.0F};
    });
    Values values{{"focalPlane", 1.0F}, {"size", 1.0F}, {"maximumBlur", radius}};
    values.insert(values.end(), bokeh.begin(), bokeh.end());
    Disc disc;
    disc.picture = defocused(values, picture, depthOf(size, [](int, int) { return std::numeric_limits<float>::infinity(); }));
    const float level = 0.5F * at(disc.picture, point.x(), point.y())[0];
    int left = size.width(), right = 0, top = size.height(), bottom = 0;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float v = at(disc.picture, x, y)[0];
            disc.energy += static_cast<double>(v) / 1000.0;
            if (v > level) {
                disc.area += 1.0;
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    disc.width = right - left + 1;
    disc.height = bottom - top + 1;
    return disc;
}

void testBokeh() {
    constexpr double Pi = 3.14159265358979;
    for (const float radius : {5.0F, 16.0F, 31.0F, 64.0F}) {
        const Disc disc = discOf({}, radius);
        check(std::abs(disc.energy - 1.0) < 0.06, QStringLiteral("radius %1 keeps the light: %2").arg(radius).arg(disc.energy));
        check(std::abs(disc.width - 2.0F * radius) <= 0.12F * radius + 2.0F && std::abs(disc.width - disc.height) <= 2,
              QStringLiteral("radius %1 is a circle of %2 x %3").arg(radius).arg(disc.width).arg(disc.height));
    }
    const Disc wide = discOf({{"squeeze", 2.0F}}, 32.0F);
    check(std::abs(static_cast<double>(wide.height) / wide.width - 2.0) < 0.15 && std::abs(wide.energy - 1.0) < 0.08,
          QStringLiteral("squeeze 2: %1 x %2, light %3").arg(wide.width).arg(wide.height).arg(wide.energy));
    for (int blades = 5; blades <= 9; ++blades) {
        const auto count = static_cast<float>(blades);
        const double circle = Pi * 32.0 * 32.0;
        const Disc straight = discOf({{"shape", 1.0F}, {"blades", count}, {"curvature", 0.0F}}, 32.0F);
        const double expected = 0.5 * blades * std::sin(2.0 * Pi / blades) / Pi;
        check(std::abs(straight.area / circle - expected) < 0.07 && std::abs(straight.energy - 1.0) < 0.08,
              QStringLiteral("%1 blades: area %2 of %3, light %4").arg(blades).arg(straight.area / circle).arg(expected).arg(straight.energy));
        const Disc round = discOf({{"shape", 1.0F}, {"blades", count}, {"curvature", 1.0F}}, 32.0F);
        check(std::abs(round.area / circle - 1.0) < 0.08, QStringLiteral("%1 blades fully curved are a circle").arg(blades));
    }
    // Six blades have a corner to the side, turned by 30 degrees above.
    const Values iris{{"shape", 1.0F}, {"blades", 6.0F}, {"curvature", 0.0F}};
    const Disc straight = discOf(iris, 32.0F);
    Values turned = iris;
    turned.push_back({"rotation", 30.0F});
    const Disc rotated = discOf(turned, 32.0F);
    check(std::abs(straight.width - straight.height) >= 5 && std::abs(straight.width - rotated.height) <= 3 &&
              std::abs(straight.height - rotated.width) <= 3,
          QStringLiteral("rotation turns the iris: %1 x %2, %3 x %4").arg(straight.width).arg(straight.height).arg(rotated.width).arg(rotated.height));
    // The cat's eye narrows towards the corner, across the way there.
    const Disc middle = discOf({{"catsEye", 1.0F}}, 24.0F);
    const Disc corner = discOf({{"catsEye", 1.0F}}, 24.0F, {214, 214});
    check(corner.area < 0.75 * middle.area, QStringLiteral("cat's eye: %1 px in the corner, %2 in the middle").arg(corner.area).arg(middle.area));
    // The gain lifts what is above the threshold and out of focus only.
    const Disc gained = discOf({{"gain", 1.0F}}, 16.0F);
    check(std::abs(gained.energy - 2.0) < 0.1, QStringLiteral("specular gain 1 doubles highlights: %1").arg(gained.energy));
    const Disc below = discOf({{"gain", 1.0F}, {"threshold", 100.0F}}, 16.0F);
    check(below.energy > 1.7 && below.energy < 2.0, "only the part above the threshold");
}

void testEdges() {
    const QSize size(240, 120);
    constexpr int Edge = 120;
    constexpr float InFocus = 5.0F;
    const Values look{{"focalPlane", InFocus}, {"size", 1.0F}, {"maximumBlur", 40.0F}};
    const auto step = [&](float left, float right) { return depthOf(size, [=](int x, int) { return x < Edge ? left : right; }); };
    const auto split = [&](float left, float right) {
        return pictureOf(size, [=](int x, int) {
            const float v = x < Edge ? left : right;
            return Colour{v, v, v, 1.0F};
        });
    };
    // One colour over any depth stays that colour: no dark or light seams.
    const QImage grey = split(0.5F, 0.5F);
    for (const auto& [name, depth] : {std::pair{"near over focus", step(1.0F, InFocus)}, std::pair{"focus over far", step(InFocus, 100.0F)},
                                      std::pair{"near over far", step(1.0F, 100.0F)},
                                      std::pair{"a ramp", depthOf(size, [](int x, int y) { return 1.0F + 0.1F * static_cast<float>(x + y / 9); })},
                                      std::pair{"scattered", depthOf(size, [](int x, int y) { return static_cast<float>(1 + (x * 7919 + y * 104729) % 13); })}}) {
        const float off = largestDifference(defocused(look, grey, depth), grey);
        check(off < 2e-3F, QStringLiteral("%1: a plain colour changes by %2").arg(QLatin1String(name)).arg(off));
    }
    // A white object in focus before black: sharp, and no halo behind it.
    const QImage focus = defocused(look, split(1.0F, 0.0F), step(InFocus, 100.0F));
    float halo = 0.0F;
    float lost = 0.0F;
    for (int x = 0; x < size.width(); ++x) {
        (x < Edge ? lost : halo) = std::max(x < Edge ? lost : halo, std::abs(at(focus, x, 60)[0] - (x < Edge ? 1.0F : 0.0F)));
    }
    check(lost < 1e-6F && halo < 0.02F, QStringLiteral("focus over far: %1 lost, halo %2").arg(lost).arg(halo));
    // A white object close to the lens: it spills softly over the black in focus.
    const QImage near = defocused(look, split(1.0F, 0.0F), step(1.0F, InFocus));
    bool falls = true;
    for (int x = 1; x < size.width(); ++x) {
        falls = falls && at(near, x, 60)[0] <= at(near, x - 1, 60)[0] + 0.02F;
    }
    check(falls && at(near, Edge + 10, 60)[0] > 0.1F && at(near, Edge + 10, 60)[0] < 0.6F && at(near, Edge + 45, 60)[0] < 1e-3F &&
              at(near, Edge - 10, 60)[0] < 0.95F && at(near, 40, 60)[0] > 0.99F,
          QStringLiteral("near over focus: %1 before, %2 behind the edge").arg(at(near, Edge - 10, 60)[0]).arg(at(near, Edge + 10, 60)[0]));
    check(std::abs(at(near, Edge, 60)[0] - at(near, Edge - 1, 60)[0]) < 0.08F, "no step at the edge");
}

void testSources() {
    const QSize size(64, 36);
    // Open Depth port: the layer of the picture's own file.
    EffectStack own;
    EffectInstance instance = EffectStack::instanceOf(QStringLiteral("blur.zdefocus"));
    check(instance.text == QLatin1String("depth.Z"), "depth.Z is the default");
    const int node = own.instances()[static_cast<std::size_t>(own.addUnconnected(instance))].nodeId;
    wire(own, EffectStack::MediaIn, node);
    wire(own, node, EffectStack::MediaOut);
    EffectContext context = fxtest::contextOf(size);
    context.clip = QStringLiteral("C:/shots/a.%04d.exr");
    context.sourceFrame = 7;
    const EffectChain chain = own.chain(context);
    check(chain.media().size() == 1 && MediaAddress::parse(chain.media().front().media).layer == QLatin1String("depth") &&
              chain.media().front().ofClip && chain.media().front().frame == 7,
          "without a wire the depth layer of the clip");
    // A 3D render: its picture and its distances, out of one render.
    EffectStack scene;
    const int cube = add(scene, "scene3d.mesh");
    const int render = add(scene, "scene3d.render");
    const int blur = add(scene, "blur.zdefocus");
    wire(scene, cube, render);
    wire(scene, render, blur);
    wire(scene, blur, EffectStack::MediaOut);
    const EffectChain rendered = scene.chain(context);
    int pictures = 0;
    int distances = 0;
    bool together = true;
    for (const EffectMediaRequest& request : rendered.media()) {
        (request.sceneLayer == SceneLayer::Depth ? distances : pictures) += 1;
        together = together && request.scene && request.sceneLayers == (sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Depth)) &&
                   request.scene->hash == rendered.media().front().scene->hash;
    }
    check(pictures == 1 && distances == 1 && together, QStringLiteral("Render 3D: %1 picture, %2 depth").arg(pictures).arg(distances));
    // No size: nothing happens, to the bit.
    const QImage picture = pictureOf(size, [](int x, int y) { return Colour{0.1F * static_cast<float>(x), 0.2F, 0.03F * static_cast<float>(y), 0.7F}; });
    check(largestDifference(defocused({{"size", 0.0F}}, picture, depthOf(size, [](int, int) { return 1.0F; })), picture) == 0.0F, "size 0 changes nothing");
}

// The focus picker: the exact value under the pointer, in every convention.
void testFocusPicker() {
    const QSize size(64, 36);
    EffectStack stack;
    EffectInstance media = EffectStack::instanceOf(QStringLiteral("composite.media"));
    media.media = QStringLiteral("C:/shots/depth.exr");
    const int depth = stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(media)))].nodeId;
    const int node = add(stack, "blur.zdefocus", {{"convention", 1.0F}});
    check(!FocusProbe::of(stack, node, 0) && !FocusProbe::of(stack, depth, 0), "nothing wired, or no ZDefocus: nothing to pick");
    wire(stack, EffectStack::MediaIn, node);
    wire(stack, depth, node, EffectPorts::Second);
    wire(stack, node, EffectStack::MediaOut);
    const auto z = [](int x, int y) { return 1.2345678F + 0.37F * static_cast<float>(x) + 0.011F * static_cast<float>(y); };
    const QImage picture = pictureOf(size, [](int, int) { return Colour{0.5F, 0.5F, 0.5F, 1.0F}; });
    // Alpha 0, and different values in the other channels: only Z counts.
    const QImage values = pictureOf(size, [&](int x, int y) { return Colour{-1.0F, 7.0F, 1.0F / z(x, y), x == 5 ? 0.0F : 1.0F}; });
    std::optional<FocusProbe> probe = FocusProbe::of(stack, node, 0);
    require(probe.has_value(), "a probe of the depth");
    const EffectChain chain = fxtest::chainOf(probe->graph, size);
    require(MediaAddress::parse(chain.media().at(0).media).layer == QLatin1String("depth"), "of the depth layer");
    const QImage shown = chain.applyReference(picture, {values});
    const auto at = [](int x, int y) { return QPointF((x + 0.5) / 64.0, (y + 0.5) / 36.0); };
    const auto near = [](std::optional<float> found, float wanted) { return found && std::abs(*found - wanted) <= 1e-6F * wanted; };
    for (const auto& [x, y] : {std::pair(0, 0), std::pair(40, 21), std::pair(63, 35), std::pair(5, 9)}) {
        const float stored = 1.0F / z(x, y);
        check(near(probe->distanceAt(shown, at(x, y)), DefocusProgram::distanceOf(stored, DefocusProgram::Depth::Inverse, 0.1F, 100.0F)),
              QStringLiteral("1/Z at %1, %2").arg(x).arg(y));
    }
    probe->depth = DefocusProgram::Depth::Distance;
    check(probe->distanceAt(shown, at(40, 21)) == 1.0F / z(40, 21), "Z itself, to the bit");
    probe->depth = DefocusProgram::Depth::Normalized;
    probe->nearest = 2.0F;
    probe->farthest = 10.0F;
    const QImage half = depthOf(size, [](int, int) { return 0.5F; });
    check(near(probe->distanceAt(half, at(3, 3)), 6.0F), "half way from near to far");
    check(!probe->distanceAt(shown, {1.0, 0.5}) && !probe->distanceAt(shown, {-0.01, 0.5}) && !probe->distanceAt(QImage(), {0.5, 0.5}),
          "nothing beside the picture");
    probe->depth = DefocusProgram::Depth::Distance;
    check(!probe->distanceAt(depthOf(size, [](int, int) { return 0.0F; }), at(3, 3)), "nothing where there is no depth");
}

void testGpu() {
    const QSize size(257, 145);
    GpuCheck gpu(pictureOf(size, [](int x, int y) {
        const float u = static_cast<float>(x) * 0.13F;
        return Colour{(x * 31 + y * 17) % 97 == 0 ? 20.0F : 0.4F + 0.3F * std::sin(u), (x / 9 + y / 7) % 2 ? 0.9F : 0.05F, 0.3F,
                      0.6F + 0.4F * std::cos(0.05F * static_cast<float>(y))};
    }));
    const QImage depth = depthOf(size, [](int x, int y) {
        return x > 90 && x < 130 && y > 30 ? 1.2F : (y < 50 ? 5.0F : 3.0F + 0.1F * static_cast<float>(x));
    });
    gpu.compare("circle", chainOf({{"maximumBlur", 14.0F}, {"size", 1.0F}}, size), {depth});
    gpu.compare("iris, squeeze, cat's eye, gain",
                chainOf({{"maximumBlur", 50.0F}, {"size", 1.0F}, {"shape", 1.0F}, {"blades", 7.0F}, {"curvature", 0.3F}, {"rotation", 20.0F},
                         {"squeeze", 1.5F}, {"catsEye", 0.7F}, {"gain", 2.0F}}, size), {depth});
    gpu.compare("the largest radius", chainOf({{"maximumBlur", 512.0F}, {"size", 4.0F}}, size), {depth});
}

// What a frame costs at UHD and 8K DCI, everything out of focus.
void measure(const VulkanContext& context) {
    for (const QSize& size : {QSize(3840, 2160), QSize(8192, 4320)}) {
        const std::uint64_t needed = static_cast<std::uint64_t>(size.width()) * static_cast<std::uint64_t>(size.height()) * 16 * 10;
        if (context.availableDeviceMemory() < needed) {
            std::printf("%d x %d skipped: too little free device memory\n", size.width(), size.height());
            continue;
        }
        const QSize small = size / 4;
        VulkanExportRenderer renderer;
        ExportRenderSettings settings;
        settings.outputSize = size;
        settings.outputBits = 8;
        QString error;
        require(renderer.configure(settings, &error), error);
        ExportComposition frame;
        frame.primary = {nullptr, pictureOf(small, [](int x, int y) { return Colour{(x / 16 + y / 16) % 2 ? 0.9F : 0.1F, 0.4F, 0.2F, 1.0F}; })};
        frame.primaryMedia.push_back({nullptr, depthOf(small, [&](int x, int) { return 1.0F + 20.0F * static_cast<float>(x) / static_cast<float>(small.width()); })});
        frame.composition.canvas = size;
        frame.composition.effectsOnCanvas = true;
        const auto time = [&] {
            qint64 best = std::numeric_limits<qint64>::max();
            for (int i = 0; i < 3; ++i) {
                QImage image;
                QElapsedTimer timer;
                timer.start();
                require(renderer.render(frame, &image, &error), error);
                best = std::min(best, timer.elapsed());
            }
            return best;
        };
        const qint64 plain = time();
        for (const float radius : {20.0F, 100.0F, 500.0F}) {
            frame.composition.primary.effects = chainOf({{"maximumBlur", radius}, {"size", 2.0F}, {"focalPlane", 6.0F}}, size);
            std::printf("%d x %d, radius %3.0f px: %lld ms (%lld ms without the node)\n", size.width(), size.height(),
                        static_cast<double>(radius), static_cast<long long>(time()), static_cast<long long>(plain));
            std::fflush(stdout);
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testDepth();
    testBokeh();
    testEdges();
    testSources();
    testFocusPicker();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        testGpu();
        measure(*context);
    } else {
        std::printf("the GPU part is skipped: %s\n", qPrintable(error));
    }
    return fxtest::finish("zdefocus_tests");
}
