// Lens flares: the lights a picture holds, where the elements of a lens lie, tracked and
// 3D lights, dust, size independence. Morph cut: interviews cut hard (far, brighter, the
// mouth open) without ghosts, tears or jumps. The GPU against the CPU reference; times.

#include "Support/GpuComposition.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Composition/TransitionProgram.h"
#include "backend/Effects/Kernels/LensFlare.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"

#include <QDir>
#include <QGuiApplication>

#include <functional>
#include <map>

using fxtest::check;
using fxtest::floatPixel;
using fxtest::GpuComposition;
using fxtest::pictureDifference;
using fxtest::require;

namespace {

using Colour = std::array<float, 4>;

// `colour` of a place in picture heights.
QImage picture(const QSize& size, const std::function<Colour(double, double)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const Colour value = colour((x + 0.5) / size.height(), (y + 0.5) / size.height());
            std::copy(value.begin(), value.end(), row + x * 4);
        }
    }
    return image;
}

void save(const QImage& image, const QString& file) {
    if (const QString directory = qEnvironmentVariable("FX_UI_GRAB"); !directory.isEmpty()) {
        image.convertToFormat(QImage::Format_RGB32).save(QDir(directory).filePath(file));
    }
}

// --- flares -------------------------------------------------------------------

struct Lamp {
    double x, y, radius;
    std::array<float, 3> colour;
};

QImage night(const QSize& size, const std::vector<Lamp>& lamps) {
    return picture(size, [&](double x, double y) -> Colour {
        Colour value{0.02F, 0.025F, 0.04F, 1.0F};
        for (const Lamp& lamp : lamps) {
            const double d = std::hypot(x - lamp.x, y - lamp.y) / lamp.radius;
            const auto light = static_cast<float>(1.0 / (1.0 + std::exp(12.0 * (d - 1.0))));
            for (std::size_t c = 0; c < 3; ++c) {
                value[c] += light * lamp.colour[c];
            }
        }
        return value;
    });
}

int add(EffectStack& stack, const char* id, const std::map<QString, float>& values = {}) {
    EffectInstance node;
    node.effectId = QString::fromLatin1(id);
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    require(definition != nullptr, QStringLiteral("no node ") + node.effectId);
    node.values = definition->defaultValues();
    std::size_t at = 0;
    std::size_t known = 0;
    for (const EffectParameter& parameter : definition->parameters()) {
        if (const auto value = values.find(parameter.id); value != values.end()) {
            node.values[at] = value->second;
            ++known;
        }
        at += static_cast<std::size_t>(parameter.floatCount());
    }
    require(known == values.size(), QStringLiteral("a value of %1 has another name").arg(node.effectId));
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(node)))].nodeId;
}

EffectStack flareStack(const std::map<QString, float>& values) {
    EffectStack stack;
    const int flare = add(stack, "stylize.lensflare", values);
    require(stack.connect(EffectStack::MediaIn, flare) && stack.connect(flare, EffectStack::MediaOut), QStringLiteral("the flare cannot be wired"));
    return stack;
}

// Only the light, on black.
QImage flareOf(const QImage& image, std::map<QString, float> values) {
    values.emplace(QStringLiteral("output"), 1.0F);
    EffectContext context;
    context.pictureSize = image.size();
    context.pictureAspect = static_cast<float>(image.width()) / static_cast<float>(image.height());
    return flareStack(values).chain(context).applyReference(image);
}

std::array<float, 3> light(const QImage& flare, double x, double y) {
    const int px = std::clamp(static_cast<int>(x * flare.height()), 0, flare.width() - 1);
    const int py = std::clamp(static_cast<int>(y * flare.height()), 0, flare.height() - 1);
    const float* p = floatPixel(flare, px, py);
    return {p[0] * p[3], p[1] * p[3], p[2] * p[3]};
}
float peak(const std::array<float, 3>& c) { return std::max({c[0], c[1], c[2]}); }

// Nothing but the elements of `values`.
std::map<QString, float> only(std::map<QString, float> values) {
    for (const char* element : {"ghosts", "streak", "glow", "star", "halo", "dirt"}) {
        values.emplace(QString::fromLatin1(element), 0.0F);
    }
    return values;
}

void testLights() {
    std::printf("== the lights of a picture\n");
    const QSize size(320, 180);
    using namespace EffectKernels;
    const auto found = [](const QImage& image, float count) {
        const Frame source(image);
        const auto pass = [](const QSize& to, const auto& kernel) {
            Frame out(to.width(), to.height());
            for (int y = 0; y < to.height(); ++y) {
                for (int x = 0; x < to.width(); ++x) {
                    out.at(x, y) = kernel(x, y);
                }
            }
            return out;
        };
        const Frame tiles = pass(FlareProgram::TilesSize, [&](int x, int y) { return flareTiles({1.0F, 0.5F}, source, x, y); });
        const Frame gathered = pass(FlareProgram::TilesSize, [&](int x, int y) { return flareGather(tiles, x, y); });
        return pass(FlareProgram::LightsSize, [&](int x, int y) { return flareLights({count}, gathered, x, y); });
    };
    const Lamp strong{0.5, 0.3, 0.05, {8.0F, 6.0F, 4.0F}};
    const Lamp weak{1.31, 0.62, 0.03, {2.0F, 3.0F, 6.0F}};
    const Frame two = found(night(size, {weak, strong}), 4.0F);
    const double aspect = 320.0 / 180.0;
    std::printf("   (%.4f, %.4f) and (%.4f, %.4f), then weight %.1e\n", two.fetch(0, 0)[0], two.fetch(0, 0)[1], two.fetch(2, 0)[0], two.fetch(2, 0)[1], two.fetch(4, 0)[2]);
    check(std::abs(two.fetch(0, 0)[0] - 0.5 / aspect) < 2e-3 && std::abs(two.fetch(0, 0)[1] - 0.3) < 2e-3, QStringLiteral("the strongest light is somewhere else"));
    check(std::abs(two.fetch(2, 0)[0] - 1.31 / aspect) < 3e-3 && std::abs(two.fetch(2, 0)[1] - 0.62) < 3e-3, QStringLiteral("the second light is somewhere else"));
    check(two.fetch(4, 0)[2] == 0.0F && two.fetch(1, 0)[0] > two.fetch(1, 0)[2] && two.fetch(3, 0)[2] > two.fetch(3, 0)[0],
          QStringLiteral("a light has the wrong colour, or there are too many"));
    // A lamp that wanders over the tiles is one light of even strength.
    float least = 1e9F;
    float most = 0.0F;
    for (int step = 0; step <= 24; ++step) {
        const Lamp moving{0.70 + 0.006 * step, 0.41 + 0.003 * step, 0.02, {6.0F, 6.0F, 6.0F}};
        const Frame lights = found(night(size, {moving}), 4.0F);
        least = std::min(least, lights.fetch(1, 0)[1]);
        most = std::max(most, lights.fetch(1, 0)[1]);
        check(lights.fetch(2, 0)[2] == 0.0F, QStringLiteral("a moving lamp falls into two lights"));
    }
    std::printf("   a moving lamp: %.4f .. %.4f\n", least, most);
    check(least > 0.93F * most, QStringLiteral("a moving lamp flickers"));
    // One light too many: the last one leaves softly instead of jumping.
    const auto rest = [&](float brightness) {
        Lamp other = weak;
        other.colour = {brightness, brightness, brightness};
        return found(night(size, {strong, {1.0, 0.8, 0.03, {3.0F, 3.0F, 3.0F}}, other}), 2.0F);
    };
    const float below = rest(2.97F).fetch(3, 0)[0];
    const float above = rest(3.03F).fetch(3, 0)[0];
    std::printf("   two equal lights for one place: %.4f, %.4f\n", below, above);
    check(std::abs(below - above) < 0.02F && below < 0.05F, QStringLiteral("lights jump when they change their rank"));
    check(found(night(size, {}), 4.0F).fetch(0, 0)[2] == 0.0F, QStringLiteral("a dark picture has a light"));
}

void testElements() {
    std::printf("== what the lens makes of them\n");
    const QSize size(384, 216);
    const double aspect = 384.0 / 216.0;
    const QImage black = night(size, {});
    const QString x = QStringLiteral("x");
    const QString y = QStringLiteral("y");
    const std::map<QString, float> lamp{{QStringLiteral("source"), 1.0F}, {x, 0.25F}, {y, 0.3F}};
    const double lx = 0.25 * aspect;
    const auto with = [&](std::map<QString, float> values) {
        values.insert(lamp.begin(), lamp.end());
        return flareOf(black, only(std::move(values)));
    };
    // Along the streak there is light, above it none; blue or gold.
    const QImage blue = with({{QStringLiteral("streak"), 1.0F}});
    const QImage gold = with({{QStringLiteral("streak"), 1.0F}, {QStringLiteral("streakLook"), 1.0F}});
    const auto far = light(blue, lx + 0.6, 0.3);
    check(far[2] > 0.02F && far[2] > 2.0F * far[0] && light(gold, lx + 0.6, 0.3)[0] > 2.0F * light(gold, lx + 0.6, 0.3)[2],
          QStringLiteral("the streak has not its colour"));
    check(peak(light(blue, lx + 0.6, 0.4)) < 0.05F * far[2], QStringLiteral("the streak is a blur"));
    // Ghosts lie on the axis through the middle, on the other side as well.
    const QImage ghosts = with({{QStringLiteral("ghosts"), 1.0F}, {QStringLiteral("lens"), 0.0F}});
    double on = 0.0;
    double off = 0.0;
    double moment = 0.0;
    double total = 0.0;
    const double ax = lx - 0.5 * aspect;
    const double ay = 0.3 - 0.5;
    const double length = std::hypot(ax, ay);
    for (int py = 0; py < size.height(); ++py) {
        for (int px = 0; px < size.width(); ++px) {
            const float* p = floatPixel(ghosts, px, py);
            const double value = static_cast<double>(p[1]) * static_cast<double>(p[3]);
            const double qx = (px + 0.5) / size.height() - 0.5 * aspect;
            const double qy = (py + 0.5) / size.height() - 0.5;
            const double across = std::abs(qx * ay - qy * ax) / length;
            (across < 0.19 ? on : off) += value;
            moment += value * (qx * ax + qy * ay) / length;
            total += value;
        }
    }
    std::printf("   ghosts: %.1f along the axis, %.4f beside it, middle %.3f heights from the light's side\n", on, off, moment / total);
    check(on > 100.0 && off < 1e-6 * on, QStringLiteral("ghosts lie beside the axis"));
    check(moment / total < 0.0, QStringLiteral("the ghosts are not opposite the light"));
    // Dispersion parts the colours at a rim, none leaves every ghost in step.
    const auto fringe = [&](float dispersion) {
        const QImage image = with({{QStringLiteral("halo"), 2.0F}, {QStringLiteral("dispersion"), dispersion}});
        const auto rim = light(image, lx + 0.4 * (1.0 + 0.03 * dispersion), 0.3);
        return rim[0] / std::max(rim[2], 1e-3F);
    };
    std::printf("   halo rim, red over blue: %.4f, without dispersion %.4f\n", fringe(2.0F), fringe(0.0F));
    check(fringe(2.0F) > 1.5F * fringe(0.0F) && fringe(0.0F) < 1.6F, QStringLiteral("the lens parts no colours"));
    // Rays: an even iris has one for each blade, an odd one two.
    const auto rays = [&](float blades) {
        const QImage image = with({{QStringLiteral("star"), 2.0F}, {QStringLiteral("starSize"), 0.6F}, {QStringLiteral("blades"), blades}});
        int count = 0;
        std::vector<float> ring;
        for (int i = 0; i < 720; ++i) {
            const double turn = i * 3.14159265 / 360.0;
            ring.push_back(light(image, lx + 0.2 * std::cos(turn), 0.3 + 0.2 * std::sin(turn))[1]);
        }
        const float half = 0.12F * *std::max_element(ring.begin(), ring.end());
        for (std::size_t i = 0; i < ring.size(); ++i) {
            count += ring[i] > half && ring[(i + ring.size() - 1) % ring.size()] <= half ? 1 : 0;
        }
        return count;
    };
    const int six = rays(6.0F);
    const int seven = rays(7.0F);
    std::printf("   rays: 6 blades %d, 7 blades %d\n", six, seven);
    check(six == 6 && seven == 14, QStringLiteral("the star has the wrong number of rays"));
    // Dust shines near the light only.
    const QImage dirt = with({{QStringLiteral("dirt"), 2.0F}});
    const auto around = [&](double cx) {
        double sum = 0.0;
        for (int i = 0; i < 400; ++i) {
            sum += static_cast<double>(light(dirt, cx + 0.01 * (i % 20 - 10), 0.3 + 0.01 * (i / 20 - 10))[1]);
        }
        return sum / 400.0;
    };
    std::printf("   dust: %.4f at the light, %.4f far from it\n", around(lx), around(lx + 1.1));
    check(around(lx) > 5.0 * around(lx + 1.1) && around(lx + 1.1) > 0.0, QStringLiteral("the dust does not follow the light"));

    // The picture keeps its values, light comes on top; at any size the same.
    const QImage street = night(size, {{0.5, 0.35, 0.02, {9.0F, 7.0F, 5.0F}}, {1.3, 0.55, 0.012, {5.0F, 6.0F, 9.0F}}});
    const QImage result = flareStack({}).chain(EffectContext{}).applyReference(street);
    bool darker = false;
    for (int py = 0; py < size.height(); ++py) {
        for (int px = 0; px < size.width() * 4; ++px) {
            darker = darker || floatPixel(result, 0, py)[px] < floatPixel(street, 0, py)[px] - 1e-6F;
        }
    }
    check(!darker, QStringLiteral("a flare takes light away"));
    save(result, QStringLiteral("flare.png"));
    const QImage big = night(size * 2, {{0.5, 0.35, 0.02, {9.0F, 7.0F, 5.0F}}, {1.3, 0.55, 0.012, {5.0F, 6.0F, 9.0F}}});
    const QImage bigFlare = flareOf(big, {});
    const QImage flare = flareOf(street, {});
    double apart = 0.0;
    for (int py = 0; py < size.height(); ++py) {
        for (int px = 0; px < size.width(); ++px) {
            const double fx = (px + 0.5) / size.height();
            const double fy = (py + 0.5) / size.height();
            apart += std::abs(static_cast<double>(light(flare, fx, fy)[1] - light(bigFlare, fx, fy)[1]));
        }
    }
    apart /= size.width() * size.height();
    std::printf("   twice the size: mean difference %.5f\n", apart);
    check(apart < 0.01, QStringLiteral("the flare depends on the size of the picture"));
}

// The brightest pixel, in shares of the picture.
std::array<double, 2> brightest(const QImage& image) {
    float best = -1.0F;
    std::array<double, 2> at{};
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (const float value = floatPixel(image, x, y)[1] * floatPixel(image, x, y)[3]; value > best) {
                best = value;
                at = {(x + 0.5) / image.width(), (y + 0.5) / image.height()};
            }
        }
    }
    return at;
}

void testCoupling() {
    std::printf("== lights of a tracker and of a 3D scene\n");
    const QSize size(320, 180);
    const QImage black = night(size, {});
    EffectContext context;
    context.pictureSize = size;
    context.pictureAspect = 320.0F / 180.0F;
    const auto wired = [&](const std::map<QString, float>& own, const std::function<void(EffectStack&, int)>& wire) {
        EffectStack stack;
        std::map<QString, float> values = only(own);
        values.emplace(QStringLiteral("output"), 1.0F);
        const int flare = add(stack, "stylize.lensflare", values);
        require(stack.connect(EffectStack::MediaIn, flare) && stack.connect(flare, EffectStack::MediaOut), QStringLiteral("the flare cannot be wired"));
        wire(stack, flare);
        return stack.chain(context).applyReference(black);
    };
    const QImage tracked = wired({{QStringLiteral("source"), 1.0F}, {QStringLiteral("glow"), 1.0F}, {QStringLiteral("x"), 0.5F}, {QStringLiteral("y"), 0.5F}},
                                 [](EffectStack& stack, int flare) {
                                     const int tracker = add(stack, "transform.tracker");
                                     const int row = stack.indexOfNode(tracker);
                                     std::vector<float> values = stack.instances()[static_cast<std::size_t>(row)].values;
                                     values[19] = 0.4F; // Result: tx, ty in heights
                                     values[20] = -0.2F;
                                     stack.setValues(row, values);
                                     check(stack.connect(tracker, flare, EffectPorts::Motion), QStringLiteral("a tracker cannot move the light"));
                                 });
    const auto moved = brightest(tracked);
    std::printf("   tracked to (%.3f, %.3f)\n", moved[0], moved[1]);
    check(std::abs(moved[0] - (0.5 + 0.4 * 180.0 / 320.0)) < 0.01 && std::abs(moved[1] - 0.3) < 0.01, QStringLiteral("the light does not follow the tracker"));

    auto assets = std::make_shared<SceneAssetCache>();
    auto host = std::make_shared<SceneHost>();
    host->evaluate = [assets](const SceneRecipe& recipe) { return evaluateRecipe(recipe, *assets, SceneImportOptions()); };
    SceneHost::setShared(host);
    // The camera without one of its own looks from z = 5; a lamp at (1, 0.5, 0).
    const std::map<QString, float> fromScene{{QStringLiteral("source"), 2.0F}, {QStringLiteral("glow"), 1.0F}};
    const auto lit = [&](float x, float y, float z) {
        return wired(fromScene, [&](EffectStack& stack, int flare) {
            const int lamp = add(stack, "scene3d.light", {{QStringLiteral("type"), 1.0F}, {QStringLiteral("translateX"), x}, {QStringLiteral("translateY"), y}, {QStringLiteral("translateZ"), z}});
            check(stack.connect(lamp, flare, EffectPorts::CameraDock), QStringLiteral("a 3D light cannot be connected"));
        });
    };
    const FrustumSlope slope = frustumSlope(CameraOptics(), 320, 180);
    const auto seen = brightest(lit(1.0F, 0.5F, 0.0F));
    const double expectedX = 0.5 + 0.5 * 0.2 / static_cast<double>(slope.right);
    const double expectedY = 0.5 - 0.5 * 0.1 / static_cast<double>(slope.top);
    std::printf("   3D lamp at (%.3f, %.3f), expected (%.3f, %.3f)\n", seen[0], seen[1], expectedX, expectedY);
    check(std::abs(seen[0] - expectedX) < 0.01 && std::abs(seen[1] - expectedY) < 0.01, QStringLiteral("the light is not where the camera sees it"));
    const QImage behind = lit(0.0F, 0.0F, 8.0F);
    check(floatPixel(behind, 160, 90)[3] == 0.0F, QStringLiteral("a light behind the camera flares"));
    SceneHost::setShared(nullptr);
}

void testFlareGpu(GpuComposition& gpu, const QSize& size) {
    if (!gpu.isAvailable()) {
        return;
    }
    std::printf("== flares on the GPU\n");
    const QImage street = night(size, {{0.5, 0.35, 0.02, {9.0F, 7.0F, 5.0F}}, {1.3, 0.55, 0.012, {5.0F, 6.0F, 9.0F}}, {0.2, 0.9, 0.02, {4.0F, 4.0F, 4.0F}}});
    for (int lens = 0; lens < 4; ++lens) {
        FrameComposition composition;
        composition.primary.effects = flareStack({{QStringLiteral("lens"), static_cast<float>(lens)},
                                                  {QStringLiteral("blades"), 5.0F + static_cast<float>(lens)},
                                                  {QStringLiteral("dirt"), 1.0F},
                                                  {QStringLiteral("star"), 1.0F}}).chain(EffectContext{});
        const auto difference = pictureDifference(gpu.render(composition, street), composition.primary.effects.applyReference(street));
        std::printf("   lens %d: largest %.1e, %.4f %% of the pixels apart, %.2f ms\n", lens, difference.largest, 100.0 * difference.apart,
                    gpu.cost(composition, street));
        check(difference.apart < 1e-4, QStringLiteral("the flare is another on the GPU"));
    }
}

// --- morph cut ----------------------------------------------------------------

// Somebody in front of a shelf, `shift` further right, `gain` as bright, the mouth open.
struct Take {
    double shift = 0.0;
    double gain = 1.0;
    double mouth = 0.0;
};
QImage interview(const QSize& size, const Take& take) {
    return picture(size, [take](double x, double y) -> Colour {
        const auto edge = [](double inside) { return 1.0 / (1.0 + std::exp(-inside)); };
        const double shelf = 0.20 + 0.05 * std::sin(23.0 * x) * std::sin(19.0 * y) + 0.10 * edge(150.0 * (std::sin(8.0 * x) - 0.8)) +
                             0.06 * edge(150.0 * (std::sin(13.0 * y) - 0.85));
        const double dx = x - 0.80 - take.shift;
        const double dy = y - 0.42 - 0.2 * take.shift;
        const double head = edge(140.0 * (0.21 - std::hypot(1.25 * dx, dy)));
        const double coat = edge(120.0 * (0.36 - std::hypot(dx, dy - 0.60)));
        const double eyes = edge(200.0 * (0.025 - std::hypot(std::abs(dx) - 0.07, dy + 0.04)));
        const double lips = edge(200.0 * (0.012 + 0.03 * take.mouth - std::hypot(0.35 * dx, dy - 0.10)));
        const double skin = 0.60 + 0.06 * std::sin(41.0 * dx) * std::cos(37.0 * dy) + 0.05 * std::sin(17.0 * dx + 11.0 * dy);
        const double cloth = 0.12 + 0.05 * std::sin(70.0 * dx) * std::sin(64.0 * dy);
        double value = shelf + (cloth - shelf) * coat;
        value += (skin - value) * head;
        value += (0.06 - value) * std::max(eyes, 0.8 * lips);
        value *= take.gain;
        return {static_cast<float>(value), static_cast<float>(0.8 * value), static_cast<float>(0.62 * value), 1.0F};
    });
}

FrameComposition joined(TransitionKind kind, float progress) {
    FrameComposition composition;
    composition.hasSecondary = true;
    composition.secondaryIncoming = true;
    composition.secondaryWeight = progress;
    composition.transition = TransitionStyle(kind);
    composition.transitionStep = 1.0F / 24.0F;
    return composition;
}

// Share of the pixels that are visibly wrong, and the mean error.
struct Fault {
    double seen = 0.0;
    double mean = 0.0;
};
Fault faultOf(const QImage& image, const QImage& truth) {
    Fault fault;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const double error = std::abs(static_cast<double>(floatPixel(image, x, y)[0] - floatPixel(truth, x, y)[0]));
            fault.seen += error > 0.06 ? 1.0 : 0.0;
            fault.mean += error;
        }
    }
    const double pixels = static_cast<double>(image.width()) * image.height();
    return {fault.seen / pixels, fault.mean / pixels};
}

void testMorph(GpuComposition& gpu, const QSize& size) {
    std::printf("== jump cuts in an interview\n");
    struct Case {
        const char* name;
        Take after;
        double most; // share of visibly wrong pixels
    };
    const Case cases[] = {{"a little", {0.05, 1.0, 0.0}, 0.002},
                          {"far", {0.16, 1.0, 0.0}, 0.012},
                          {"brighter", {0.05, 1.25, 0.0}, 0.002},
                          {"talking", {0.04, 1.0, 1.0}, 0.005},
                          {"all of it", {0.12, 1.2, 1.0}, 0.011}};
    const QImage before = interview(size, {});
    for (const Case& cut : cases) {
        const QImage after = interview(size, cut.after);
        double worst = 0.0;
        double fade = 0.0;
        double jump = 0.0;
        QImage last = before;
        for (int step = 1; step <= 11; ++step) {
            const float t = static_cast<float>(step) / 12.0F;
            const double s = static_cast<double>(t);
            const QImage truth = interview(size, {cut.after.shift * s, 1.0 + (cut.after.gain - 1.0) * s, cut.after.mouth * s});
            const QImage morph = FrameComposition::mixReference(before, after, joined(TransitionKind::MorphCut, t).mixParameters());
            worst = std::max(worst, faultOf(morph, truth).seen);
            fade = std::max(fade, faultOf(FrameComposition::mixReference(before, after, joined(TransitionKind::CrossDissolve, t).mixParameters()), truth).seen);
            jump = std::max(jump, pictureDifference(morph, last).mean);
            last = morph;
            if (step == 6) {
                save(morph, QStringLiteral("morph-%1.png").arg(QString::fromLatin1(cut.name)));
            }
        }
        jump = std::max(jump, pictureDifference(after, last).mean);
        const double even = pictureDifference(before, after).mean / 12.0;
        std::printf("   %-10s wrong %.2f %% (a dissolve %.2f %%), largest step %.4f (even: %.4f)\n", cut.name, 100.0 * worst, 100.0 * fade, jump, even);
        check(worst < cut.most, QStringLiteral("ghosts or tears in the morph cut: %1").arg(QString::fromLatin1(cut.name)));
        check(jump < 4.0 * even, QStringLiteral("the morph cut jumps: %1").arg(QString::fromLatin1(cut.name)));
        if (gpu.isAvailable()) {
            FrameComposition composition = joined(TransitionKind::MorphCut, 0.4F);
            const QImage drawn = gpu.render(composition, before, after);
            composition.canvas = size;
            const auto difference = pictureDifference(drawn, composition.composeReference(before, after));
            std::printf("              GPU: mean %.2e, %.2f %% apart\n", difference.mean, 100.0 * difference.apart);
            // The rounding of 8 warps shows where a head left the wall free.
            check(difference.mean < 1e-3 && difference.apart < 0.1, QStringLiteral("the morph cut is another on the GPU: %1").arg(QString::fromLatin1(cut.name)));
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    const QGuiApplication application(argc, argv);
    const QSize size(320, 180);
    GpuComposition gpu(size);
    testLights();
    testElements();
    testCoupling();
    testFlareGpu(gpu, size);
    testMorph(gpu, size);
    return fxtest::finish("lensflare_morph_tests");
}
