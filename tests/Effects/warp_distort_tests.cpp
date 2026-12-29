// LensDistort and GridWarp: the lens there and back, the overscan of the raster
// and of the file, the STMap, the bicubic mesh, all on the CPU reference and
// (with a Vulkan device) on the GPU against it.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Warp/WarpGrid.h"
#include "backend/Effects/Warp/WarpProgram.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::contextOf;
using fxtest::GpuCheck;
using fxtest::require;
using fxtest::wire;

namespace {

using Values = std::vector<std::pair<const char*, float>>;

// Smooth, so a resampled picture can be compared with where it came from.
std::array<float, 4> smooth(double u, double v) {
    return {static_cast<float>(0.5 + 0.4 * std::sin(9.0 * u + 2.0 * v)), static_cast<float>(0.5 + 0.4 * std::cos(7.0 * v - 3.0 * u)),
            static_cast<float>(0.3 + 0.5 * u), 1.0F};
}

QImage pictureOf(const QSize& size, const std::function<std::array<float, 4>(double, double)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x, p += 4) {
            const std::array<float, 4> value = colour((x + 0.5) / size.width(), (y + 0.5) / size.height());
            std::copy(value.begin(), value.end(), p);
        }
    }
    return image;
}

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

// The largest difference of two pictures, `border` pixels from the edge on.
float difference(const QImage& a, const QImage& b, int border = 0) {
    require(a.size() == b.size(), "pictures of one size");
    float worst = 0.0F;
    for (int y = border; y < a.height() - border; ++y) {
        for (int x = border; x < a.width() - border; ++x) {
            for (int c = 0; c < 4; ++c) {
                worst = std::max(worst, std::abs(at(a, x, y)[c] - at(b, x, y)[c]));
            }
        }
    }
    return worst;
}

// Nodes one behind the other from Media In to Media Out.
EffectStack lineOf(const std::vector<std::pair<const char*, Values>>& nodes) {
    EffectStack stack;
    int last = EffectStack::MediaIn;
    for (const auto& [id, values] : nodes) {
        const int node = add(stack, id, values);
        wire(stack, last, node);
        last = node;
    }
    wire(stack, last, EffectStack::MediaOut);
    return stack;
}

// The graph on a clip of `size` pixels, in the raster it asks for.
FrameComposition compositionOf(const EffectStack& stack, const QSize& size) {
    FrameComposition composition;
    composition.canvas = size;
    composition.primary.effects = chainOf(stack, size);
    composition.primary.look.overscan = stack.overscan(contextOf(size));
    return composition;
}

const Values Barrel{{"k1", -0.16F}, {"k2", 0.02F}, {"k3", -0.004F}, {"p1", 0.004F}, {"p2", -0.003F}, {"centerX", 0.52F}, {"centerY", 0.47F}};

Values with(Values values, const Values& more) {
    values.insert(values.end(), more.begin(), more.end());
    return values;
}

void testModel() {
    const LensModel lens{-0.16, 0.02, -0.004, 0.004, -0.003};
    const double limit = lens.foldRadius2();
    double worst = 0.0;
    for (double y = -0.9; y <= 0.9; y += 0.1) {
        for (double x = -0.9; x <= 0.9; x += 0.1) {
            const LensModel::Point there = lens.distort(x, y);
            const auto back = lens.undistort(there.x, there.y, limit);
            require(back.has_value(), "a position inside the picture has a ray");
            worst = std::max({worst, std::abs(back->x - x), std::abs(back->y - y)});
        }
    }
    check(worst < 1e-9, QStringLiteral("undistort is the inverse of distort (%1)").arg(worst));
    const LensModel strong{-0.6, 0.0, 0.0, 0.0, 0.0};
    const double fold = strong.foldRadius2();
    check(std::abs(fold - 1.0 / 1.8) < 1e-6, QStringLiteral("the lens folds at r2 = 1 / (3 |k1|): %1").arg(fold));
    check(!strong.undistort(0.9, 0.0, fold), "beyond the fold is no picture");
    check(LensModel{0.1, 0.01, 0.0, 0.0, 0.0}.foldRadius2() == LensModel::NoLimit, "pincushion never folds");
}

void testRoundTrip() {
    const QSize size(320, 180);
    const QImage source = pictureOf(size, smooth);
    const auto graph = [](float overscan) {
        return lineOf({{"transform.lensdistort", with(Barrel, {{"mode", 0.0F}, {"overscan", overscan}})},
                       {"transform.lensdistort", with(Barrel, {{"mode", 1.0F}})}});
    };
    const EffectStack kept = graph(1.0F);
    const EffectStack cut = graph(0.0F);
    const FrameComposition whole = compositionOf(kept, size);
    check(whole.primary.look.overscan > 0.0F && compositionOf(cut, size).primary.look.overscan == 0.0F,
          "Undistort asks for overscan, unless it is switched off");
    const QImage back = whole.composeReference(source);
    check(back.size() == size, "the canvas keeps the format");
    const float inside = difference(back, source, 3);
    check(inside < 2e-3F, QStringLiteral("undistort, redistort: the picture again (%1)").arg(inside));
    // Also the corners, which lie outside the format in between.
    check(at(back, 2, 2)[3] > 0.99F && at(back, size.width() - 3, size.height() - 3)[3] > 0.99F, "the corners survive in the overscan");
    const QImage lost = compositionOf(cut, size).composeReference(source);
    check(at(lost, 1, 1)[3] < 0.5F, "without overscan the corners are gone");
    const QImage bent = compositionOf(lineOf({{"transform.lensdistort", Barrel}}), size).composeReference(source);
    check(difference(bent, source, 3) > 0.05F, "the lens does move the picture");
    std::printf("lens round trip: %.6f inside, overscan %.4f\n", static_cast<double>(inside),
                static_cast<double>(whole.primary.look.overscan));
}

void testStMap() {
    const QSize size(256, 144);
    const QImage source = pictureOf(size, smooth);
    const auto chain = [&](const Values& more) { return chainOf(lineOf({{"transform.lensdistort", with(Barrel, more)}}), size); };
    for (const float direction : {0.0F, 1.0F}) {
        const QImage map = chain({{"mode", 2.0F}, {"map", direction}}).applyReference(source);
        const QImage direct = chain({{"mode", direction}, {"filter", 0.0F}, {"overscan", 0.0F}}).applyReference(source);
        // Reading the smooth picture at the shares of the map is the warp itself.
        float worst = 0.0F;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                const float* st = at(map, x, y);
                if (st[0] < 0.01F || st[0] > 0.99F || st[1] < 0.01F || st[1] > 0.99F) {
                    continue;
                }
                const std::array<float, 4> expected = smooth(st[0], 1.0 - st[1]);
                for (int c = 0; c < 3; ++c) {
                    worst = std::max(worst, std::abs(expected[static_cast<std::size_t>(c)] - at(direct, x, y)[c]));
                }
            }
        }
        check(worst < 2e-3F, QStringLiteral("STMap %1 holds the positions the lens reads (%2)").arg(direction).arg(worst));
        check(at(map, 9, 9)[2] == 0.0F && at(map, 9, 9)[3] == 1.0F, "red and green, opaque");
    }
    const Values none{{"mode", 2.0F}};
    const QImage plain = chainOf(lineOf({{"transform.lensdistort", none}}), size).applyReference(source);
    check(std::abs(at(plain, 0, 0)[0] - 0.5F / 256.0F) < 1e-5F && std::abs(at(plain, 0, 0)[1] - (1.0F - 0.5F / 144.0F)) < 1e-5F,
          "without a lens the map is the regular one, green upwards");
}

// A file with a data window beyond its format.
void testDataWindow() {
    const QSize format(200, 120);
    const PictureShape shape = PictureShape::inFile(QSize(240, 150), QRect(QPoint(20, 10), format));
    check(shape.fileSize() == QSize(240, 150) && shape.margins == std::array<int, 4>{20, 10, 20, 20}, "margins of a data window");
    // Positions of the format, so beyond it they go below 0 and above 1.
    const auto colour = [](double u, double v) {
        return smooth((u * 240.0 - 20.0) / 200.0, (v * 150.0 - 10.0) / 120.0);
    };
    const QImage file = pictureOf(shape.fileSize(), colour);
    FrameComposition composition;
    composition.canvas = format;
    composition.primary.look.margins = shape.marginShares();
    const QImage shown = composition.composeReference(file);
    check(difference(shown, pictureOf(format, smooth)) < 1e-6F, "the canvas shows the format, pixel for pixel");

    // Half a margin to the right: what comes in at the left is in the file.
    const EffectStack moved = lineOf({{"transform.transform", {{"translateX", 10.0F / 120.0F}}}});
    composition.primary.effects = chainOf(moved, format);
    const QImage pulled = composition.composeReference(file);
    const QImage expected = pictureOf(format, [](double u, double v) { return smooth(u - 10.0 / 200.0, v); });
    check(difference(pulled, expected, 1) < 1e-3F, QStringLiteral("pixels beyond the format come in (%1)").arg(difference(pulled, expected, 1)));
    // The same without the margins is empty there.
    FrameComposition bare;
    bare.canvas = format;
    bare.primary.effects = composition.primary.effects;
    check(at(bare.composeReference(pictureOf(format, smooth)), 3, 60)[3] < 0.5F, "a file without them has nothing there");
    // Undistort: they fill the corners.
    const EffectStack lens = lineOf({{"transform.lensdistort", {{"k1", 0.05F}, {"overscan", 1.0F}}}});
    FrameComposition undistorted = compositionOf(lens, format);
    undistorted.primary.look.margins = shape.marginShares();
    const QImage filled = undistorted.composeReference(file);
    check(at(filled, 0, 0)[3] > 0.99F && at(filled, format.width() - 1, format.height() - 1)[3] > 0.99F,
          "the data window fills what the lens pulls in");
}

// Coordinates of every kernel refer to the format, whatever lies around it.
void testFormat() {
    const QSize format(160, 96);
    const QImage source = pictureOf(format, smooth);
    const std::vector<std::pair<const char*, Values>> nodes{
        {"stylize.vignette", {{"amount", 0.8F}, {"start", 0.2F}}},
        {"transform.transform", {{"rotation", 20.0F}, {"scaleX", 0.6F}, {"scaleY", 0.7F}, {"translateX", 0.1F}}},
        {"mask.ellipse", {{"centerX", 0.4F}, {"width", 0.5F}, {"height", 0.6F}, {"rotation", 30.0F}, {"feather", 12.0F}}},
        {"mask.rectangle", {{"centerX", 0.6F}, {"width", 0.3F}, {"height", 0.5F}, {"feather", 4.0F}}},
        {"mask.bezier", {{"feather", 6.0F}}},
        {"mask.spline", {{"feather", 6.0F}}},
        {"transform.lensdistort", {{"mode", 1.0F}, {"k1", 0.2F}, {"centerX", 0.4F}}},
        {"transform.lensdistort", {{"mode", 2.0F}, {"k1", 0.2F}, {"centerX", 0.4F}}}};
    for (const auto& [id, values] : nodes) {
        EffectStack stack;
        const int node = add(stack, id, values);
        if (stack.portsOf(node).front().index == EffectPorts::Main) {
            wire(stack, EffectStack::MediaIn, node);
        }
        wire(stack, node, EffectStack::MediaOut);
        FrameComposition plain;
        plain.canvas = format;
        plain.primary.effects = chainOf(stack, format);
        FrameComposition grown = plain;
        grown.primary.look.overscan = 0.25F;
        const float worst = difference(plain.composeReference(source), grown.composeReference(source));
        check(worst < 2e-4F, QStringLiteral("%1 is the same with overscan around it (%2)").arg(QLatin1String(id)).arg(worst));
    }
}

std::shared_ptr<WarpGrid> pulled(int columns, int rows, float amount) {
    auto grid = std::make_shared<WarpGrid>(columns, rows);
    WarpMesh mesh = grid->destination(0);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            WarpPoint& point = mesh.points[mesh.index(column, row)];
            const float x = point.x;
            const float y = point.y;
            point.x += amount * std::sin(3.14159F * x) * std::cos(5.0F * y);
            point.y += amount * std::sin(3.14159F * y) * std::sin(4.0F * x + 0.5F);
        }
    }
    mesh.smoothHandles();
    grid->setDestination(mesh, 0);
    return grid;
}

EffectStack warpGraph(std::shared_ptr<const WarpGrid> grid, const Values& values = {}) {
    EffectStack stack = lineOf({{"transform.gridwarp", with({{"columns", static_cast<float>(grid->columns())},
                                                            {"rows", static_cast<float>(grid->rows())}},
                                                           values)}});
    stack.setGrid(0, std::move(grid));
    return stack;
}

void testGrid() {
    const QSize size(240, 136);
    const QImage source = pictureOf(size, smooth);
    check(chainOf(lineOf({{"transform.gridwarp", {}}}), size).isEmpty(), "a regular grid costs nothing");

    // Moving all points moves the picture.
    auto shifted = std::make_shared<WarpGrid>(4, 4);
    WarpMesh mesh = shifted->destination(0);
    for (WarpPoint& point : mesh.points) {
        point.x += 0.1F;
        point.y -= 0.05F;
    }
    shifted->setDestination(mesh, 0);
    const QImage moved = chainOf(warpGraph(shifted), size).applyReference(source);
    float worst = 0.0F;
    for (int y = 2; y < size.height() - 12; ++y) {
        for (int x = 28; x < size.width() - 2; ++x) {
            const auto expected = smooth((x + 0.5) / size.width() - 0.1, (y + 0.5) / size.height() + 0.05);
            for (int c = 0; c < 4; ++c) {
                worst = std::max(worst, std::abs(expected[static_cast<std::size_t>(c)] - at(moved, x, y)[c]));
            }
        }
    }
    check(worst < 2e-3F, QStringLiteral("a moved grid moves the picture (%1)").arg(worst));
    check(at(moved, 5, 60)[3] == 0.0F, "nothing beyond the grid");

    // A point of the surface shows what lies at the same parameters of the source.
    for (const int count : {3, 7, 32}) {
        const auto grid = pulled(count, count, 0.06F);
        const QImage warped = chainOf(warpGraph(grid), size).applyReference(source);
        const WarpMesh target = grid->destination(0);
        double error = 0.0;
        for (float t = 0.3F; t < static_cast<float>(count) - 1.3F; t += 0.37F) {
            for (float s = 0.3F; s < static_cast<float>(count) - 1.3F; s += 0.41F) {
                const auto to = target.surface(s, t).at;
                const auto from = grid->source().surface(s, t).at;
                const int x = static_cast<int>(to[0] * size.width());
                const int y = static_cast<int>(to[1] * size.height());
                if (x < 2 || y < 2 || x > size.width() - 3 || y > size.height() - 3) {
                    continue;
                }
                const auto expected = smooth(from[0], from[1]);
                error = std::max(error, static_cast<double>(std::abs(expected[0] - at(warped, x, y)[0])));
            }
        }
        // Half a pixel of rounding times the slope of the picture.
        check(error < 0.03, QStringLiteral("%1 x %1 points carry the picture (%2)").arg(count).arg(error));
    }
    // A denser grid of the same surface gives the same picture.
    const auto coarse = pulled(5, 5, 0.06F);
    auto dense = std::make_shared<WarpGrid>(*coarse);
    dense->resize(9, 9);
    const float refined = difference(chainOf(warpGraph(coarse), size).applyReference(source),
                                     chainOf(warpGraph(dense), size).applyReference(source), 6);
    check(refined < 0.01F, QStringLiteral("more points keep the shape (%1)").arg(refined));
    // Mix.
    const QImage full = chainOf(warpGraph(coarse), size).applyReference(source);
    const QImage half = chainOf(warpGraph(coarse, {{"mix", 0.5F}}), size).applyReference(source);
    const float mixed = std::abs(at(half, 120, 60)[0] - 0.5F * (at(full, 120, 60)[0] + at(source, 120, 60)[0]));
    check(mixed < 1e-5F, "Mix 0.5 is half of each");
}

void testKeys() {
    WarpGrid grid(4, 3);
    WarpMesh mesh = grid.destination(0);
    grid.toggleKey(10);
    mesh.points[5].x = 0.5F;
    grid.setDestination(mesh, 20);
    mesh.points[5].x = 0.9F;
    grid.setDestination(mesh, 40);
    check(grid.keys().size() == 3 && grid.isAnimated() && grid.hasKey(20) && !grid.hasKey(21), "an edit away from a key sets one");
    const float start = grid.destination(0).points[5].x;
    check(start == grid.destination(10).points[5].x && grid.destination(20).points[5].x == 0.5F && grid.destination(99).points[5].x == 0.9F,
          "keys hold before the first and after the last");
    float before = start;
    bool rising = true;
    for (int frame = 11; frame <= 40; ++frame) {
        const float now = grid.destination(frame).points[5].x;
        rising = rising && now >= before && now <= 0.9F;
        before = now;
    }
    check(rising, "between keys it moves one way, without overshoot");
    const auto read = WarpGrid::fromJson(grid.toJson());
    check(read && *read == grid, "saved and read again");
    check(!WarpGrid::fromJson(QJsonObject{{QStringLiteral("columns"), 4}}), "no grid from broken data");
    EffectStack stack = warpGraph(std::make_shared<const WarpGrid>(grid));
    check(EffectStack::fromJson(stack.toJson()) == stack && stack.isTimeDependent(), "the node saves it and follows the keys");
    const EffectStack slower = stack.rescaled(FrameRate{24, 1}, FrameRate{48, 1});
    check(slower.instances().front().grid->keys()[1].frame == 40, "another timeline rate moves the keys");
    grid.toggleKey(20);
    check(grid.keys().size() == 2, "a key goes again");
}

// Displace of `picture` by the media `map`.
EffectStack displaceGraph(const Values& values) {
    EffectStack stack;
    const int node = add(stack, "transform.displace", values);
    const int map = add(stack, "composite.media");
    stack.setMedia(stack.indexOfNode(map), QStringLiteral("map"));
    wire(stack, EffectStack::MediaIn, node);
    wire(stack, map, node, EffectPorts::Second);
    wire(stack, node, EffectStack::MediaOut);
    return stack;
}

void testDisplace() {
    std::printf("== Displace\n");
    const QSize size(200, 120);
    const QImage picture = pictureOf(size, smooth);
    const auto moved = [&](const Values& values, const std::function<std::array<float, 4>(double, double)>& map) {
        return chainOf(displaceGraph(values), size).applyReference(picture, {pictureOf(size, map)});
    };
    const auto flat = [](double, double) { return std::array<float, 4>{0.75F, 0.25F, 0.0F, 1.0F}; };
    const Values offsets{{"map", 1.0F}, {"channelX", 0.0F}, {"channelY", 1.0F}, {"middle", 0.5F}, {"scaleX", 40.0F}, {"scaleY", 40.0F}, {"smooth", 0.0F}};
    // +0.25 x 40 to the right, -0.25 x 40 up: 10 down.
    const QImage shifted = moved(offsets, flat);
    float worst = 0.0F;
    for (int y = 20; y < 110; ++y) {
        for (int x = 20; x < 190; ++x) {
            worst = std::max(worst, std::abs(at(shifted, x, y)[0] - at(picture, x - 10, y - 10)[0]));
        }
    }
    check(worst < 1e-5F, QStringLiteral("a flat map moves the whole picture: %1").arg(worst));
    // What comes in at the edge.
    const QImage wrapped = moved(with(offsets, {{"edge", 3.0F}}), flat);
    check(std::abs(at(wrapped, 2, 50)[0] - at(picture, 192, 40)[0]) < 1e-5F && std::abs(at(wrapped, 50, 3)[1] - at(picture, 40, 113)[1]) < 1e-5F, "Wrap: from the other side");
    check(at(moved(with(offsets, {{"edge", 0.0F}}), flat), 2, 50)[3] == 0.0F && std::abs(at(shifted, 2, 50)[0] - at(picture, 0, 40)[0]) < 1e-5F, "Transparent and Clamp");
    // Never further than allowed, whatever the map holds.
    const QImage held = moved(with(offsets, {{"limit", 5.0F}}), [](double, double) { return std::array<float, 4>{1e30F, std::nanf(""), 0.0F, 1.0F}; });
    check(std::isfinite(at(held, 60, 60)[0]) && std::abs(at(held, 60, 60)[0] - at(picture, 55, 65)[0]) < 1e-4F, "the largest shift holds");
    // A slope refracts evenly, a plateau not at all.
    const Values relief{{"scaleX", 100.0F}, {"scaleY", 100.0F}, {"smooth", 0.0F}};
    const QImage slope = moved(relief, [](double u, double) { const auto h = static_cast<float>(u); return std::array<float, 4>{h, h, h, 1.0F}; });
    // 1 / 200 per pixel x 100 x 10 x (120 / 1080 at this size)
    const float expected = 100.0F * 10.0F / 200.0F * contextOf(size).pixelScale;
    const auto sampled = [&](float x, int y) { const int i = static_cast<int>(std::floor(x)); return at(picture, i, y)[0] + (at(picture, i + 1, y)[0] - at(picture, i, y)[0]) * (x - static_cast<float>(i)); };
    check(std::abs(at(slope, 100, 60)[0] - sampled(100.0F - expected, 60)) < 2e-3F, QStringLiteral("a slope refracts by %1 px").arg(expected));
    check(difference(moved(relief, [](double, double) { return std::array<float, 4>{0.7F, 0.7F, 0.7F, 1.0F}; }), picture) < 1e-6F, "a plate refracts nothing");
    check(difference(moved(with(offsets, {{"scaleX", 0.0F}, {"scaleY", 0.0F}}), flat), picture) == 0.0F, "no scale: the picture");
    EffectStack open = lineOf({{"transform.displace", {}}});
    check(difference(chainOf(open, size).applyReference(picture), picture) == 0.0F, "without a map: the picture");
}

void testGpu(GpuCheck& gpu) {
    for (const float edge : {0.0F, 1.0F, 2.0F, 3.0F}) {
        for (const float filter : {0.0F, 1.0F, 2.0F}) {
            for (const float map : {0.0F, 1.0F}) {
                EffectStack stack;
                const int node = add(stack, "transform.displace", {{"map", map}, {"channelX", 0.0F}, {"channelY", map > 0.5F ? 4.0F : 3.0F}, {"middle", 0.4F}, {"scaleX", 45.0F}, {"scaleY", -30.0F}, {"edge", edge}, {"filter", filter}});
                const int soft = add(stack, "blur.gaussian", {{"radius", 12.0F}});
                wire(stack, EffectStack::MediaIn, soft);
                wire(stack, EffectStack::MediaIn, node);
                wire(stack, soft, node, EffectPorts::Second);
                wire(stack, node, EffectStack::MediaOut);
                gpu.compare(qPrintable(QStringLiteral("displace map %1 edge %2 filter %3").arg(map).arg(edge).arg(filter)), chainOf(stack, gpu.picture().size()));
            }
        }
    }
    const QSize size = gpu.picture().size();
    for (const float filter : {0.0F, 1.0F, 2.0F}) {
        for (const float mode : {0.0F, 1.0F, 2.0F}) {
            const EffectStack stack = lineOf({{"transform.lensdistort", with(Barrel, {{"mode", mode}, {"filter", filter}, {"squeeze", 1.6F}})}});
            gpu.compare(qPrintable(QStringLiteral("lens mode %1 filter %2").arg(mode).arg(filter)), compositionOf(stack, size), size);
        }
        for (const int count : {3, 9, 32}) {
            gpu.compare(qPrintable(QStringLiteral("grid %1 filter %2").arg(count).arg(filter)),
                        compositionOf(warpGraph(pulled(count, count, 0.05F), {{"filter", filter}, {"mix", 0.8F}, {"outside", 1.0F}}), size), size);
        }
    }
    const EffectStack both = lineOf({{"transform.lensdistort", Barrel},
                                     {"stylize.vignette", {{"amount", 0.6F}}},
                                     {"transform.transform", {{"rotation", 3.0F}}},
                                     {"transform.lensdistort", with(Barrel, {{"mode", 1.0F}})}});
    gpu.compare("undistort, work, redistort", compositionOf(both, size), size);
}

// At UHD on the GPU: what a frame costs.
void measure() {
    const QSize size(3840, 2160);
    GpuCheck gpu(pictureOf(size, smooth));
    EffectStack heat;
    const int haze = add(heat, "transform.displace", {{"smooth", 8.0F}});
    wire(heat, EffectStack::MediaIn, haze);
    wire(heat, EffectStack::MediaIn, haze, EffectPorts::Second);
    wire(heat, haze, EffectStack::MediaOut);
    for (const auto& [name, stack] : {std::pair{"displace", heat}, std::pair{"lens", lineOf({{"transform.lensdistort", Barrel}})},
                                      std::pair{"grid 32 x 32", warpGraph(pulled(32, 32, 0.05F))}}) {
        ExportComposition frame;
        frame.primary = {nullptr, gpu.picture()};
        gpu.render(frame, size);
        QElapsedTimer timer;
        timer.start();
        gpu.render(frame, size);
        const qint64 plain = timer.elapsed();
        QElapsedTimer build;
        build.start();
        frame.composition = compositionOf(stack, size);
        const double built = static_cast<double>(build.nsecsElapsed()) / 1e6;
        gpu.render(frame, size);
        timer.restart();
        gpu.render(frame, size);
        std::printf("UHD %s: %lld ms with upload and download (%lld ms without the node), chain built in %.2f ms\n", name,
                    static_cast<long long>(timer.elapsed()), static_cast<long long>(plain), built);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testModel();
    testRoundTrip();
    testStMap();
    testDataWindow();
    testFormat();
    testGrid();
    testKeys();
    testDisplace();
    QString error;
    if (VulkanContext::shared(&error)) {
        GpuCheck gpu(pictureOf(QSize(257, 145), [](double u, double v) {
            std::array<float, 4> colour = smooth(u, v);
            colour[0] = u > 0.5 && u < 0.52 ? 12.0F : colour[0] - 0.6F;
            colour[3] = static_cast<float>(std::clamp(1.4 - 1.6 * u * v, 0.0, 1.0));
            return colour;
        }));
        testGpu(gpu);
        measure();
    } else {
        std::printf("the GPU part is skipped: %s\n", qPrintable(error));
    }
    return fxtest::finish("warp_distort_tests");
}
