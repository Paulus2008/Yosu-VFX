// The path tracer: the tree rays are followed through, light against numbers worked out
// on the CPU and against the rasteriser where both must agree, glass, area lights, soft
// shadows, light between surfaces, catchers, motion, the denoiser, and that nobody waits
// for it. Everything on the GPU twice: with its own ray queries and with the compute
// shader for GPUs without them. Exits with 0 and a note when no Vulkan device is there.

#include "Support/GraphBuild.h"
#include "Support/SceneStage.h"
#include "Support/TestCheck.h"

#include "backend/RenderCore/PathTracing/PathTracer.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Scene3D/Render/RayTree.h"
#include "backend/Scene3D/Render/SceneMotion.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>

using fxtest::check;
using fxtest::dark;
using fxtest::Pixel;
using fxtest::pixelAt;
using fxtest::require;
using fxtest::Shot;
using fxtest::Stage;

namespace {

constexpr int Size = 128;
constexpr float Pi = 3.14159265358979F;

QString text(const Pixel& p) { return QStringLiteral("(%1, %2, %3, %4)").arg(p[0]).arg(p[1]).arg(p[2]).arg(p[3]); }
bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }

Render3DOptions traced(int samples, int bounces = 0) {
    Render3DOptions options = dark();
    options.engine = Render3DOptions::Engine::Paths;
    options.paths.samples = samples;
    options.paths.bounces = bounces;
    options.paths.denoise = false;
    options.paths.clamp = 0.0F;
    return options;
}

QImage pixelsOf(const PathTracer::Frame& frame) {
    require(frame != nullptr, "a picture");
    if (frame->deviceImage) {
        return frame->deviceImage->readback();
    }
    QImage image(frame->size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < image.height(); ++y) {
        std::memcpy(image.scanLine(y), frame->externalPlanes[0] + static_cast<std::ptrdiff_t>(y) * frame->yStride, static_cast<std::size_t>(image.width()) * 16);
    }
    return image;
}
// The mean of a square around a pixel.
Pixel mean(const QImage& image, int x, int y, int radius) {
    Pixel sum{0, 0, 0, 0};
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const Pixel p = pixelAt(image, x + dx, y + dy);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += p[c] / static_cast<float>((2 * radius + 1) * (2 * radius + 1));
            }
        }
    }
    return sum;
}
double difference(const QImage& a, const QImage& b) { // root of the mean square
    double sum = 0.0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const Pixel p = pixelAt(a, x, y);
            const Pixel q = pixelAt(b, x, y);
            for (std::size_t c = 0; c < 3; ++c) {
                sum += std::pow(static_cast<double>(p[c] - q[c]), 2.0);
            }
        }
    }
    return std::sqrt(sum / (3.0 * a.width() * a.height()));
}

// Both ways to follow rays, and the rasteriser beside them.
class Studio final {
public:
    explicit Studio(const std::shared_ptr<VulkanContext>& context) : stage(context, Size) {
        tracers.push_back({"ray queries", std::make_unique<PathTracer>(context, VulkanContext::Queue::Graphics, nullptr, true)});
        tracers.push_back({"compute", std::make_unique<PathTracer>(context, VulkanContext::Queue::Graphics, nullptr, false)});
    }
    PathTracer::Job job(const Scene3D& scene, const Render3DOptions& options, int width = Size, int height = Size, const SceneMoments& moments = {}) {
        PathTracer::Job made;
        const SceneMotion::Shutter shutter = moments.next ? SceneMotion::shutterOf(options) : SceneMotion::Shutter{};
        for (int i = 0; i < (shutter.isOpen() ? options.motionSamples : 1); ++i) {
            SceneMoments moment = moments;
            moment.later = shutter.isOpen() ? shutter.moment(i, options.motionSamples) : 0.0F;
            const Scene3D there = shutter.isOpen() ? SceneMotion::sceneAt(scene, *moments.next, moment.later) : scene;
            buildFrameData(there, evaluateWorld(there), options, CameraOptics{}, width, height, &made.path.moments.emplace_back(), moment);
        }
        made.path.pictures = stage.rows;
        made.path.background = options.background;
        made.path.paths = options.paths;
        made.path.precision = Render3DOptions::Precision::Float;
        made.identity = ++serial;
        made.node = 1;
        return made;
    }
    struct Way {
        const char* name;
        std::unique_ptr<PathTracer> tracer;
    };
    QImage shoot(const Way& way, const Scene3D& scene, const Render3DOptions& options, const SceneMoments& moments = {}) {
        std::string reason;
        require(scene.validate(&reason), QString::fromStdString(reason));
        const PathTracer::Result result = way.tracer->render(job(scene, options, Size, Size, moments));
        require(result.frame != nullptr, QStringLiteral("%1: %2").arg(QLatin1String(way.name), result.error));
        return pixelsOf(result.frame);
    }
    // `look` for both ways.
    template <typename Look>
    void both(const Scene3D& scene, const Render3DOptions& options, Look look, const SceneMoments& moments = {}) {
        for (const Way& way : tracers) {
            look(shoot(way, scene, options, moments), QLatin1String(way.name));
        }
    }

    Stage stage;
    std::vector<Way> tracers;
    std::uint64_t serial = 0;
};

MeshHandle quad() { return MeshPrimitives::grid(1, 1); } // 1 m, faces +Z
SurfaceMaterial matt(float r, float g, float b) {
    SurfaceMaterial material;
    material.baseColor = {r, g, b};
    material.roughness = 1.0F;
    return material;
}
SurfaceMaterial unlit(float r, float g, float b) {
    SurfaceMaterial material = matt(r, g, b);
    material.shading = SurfaceShading::Unlit;
    return material;
}
SurfaceMaterial glass(float r, float g, float b) {
    SurfaceMaterial material;
    material.baseColor = {r, g, b};
    material.roughness = 0.0F;
    material.transmission = 1.0F;
    return material;
}

// As scene3d_pbr_tests: GGX, height-correlated Smith, Schlick; times pi and the cosine.
float reflectance(const SurfaceMaterial& m, const Vec3& n, const Vec3& v, const Vec3& l) {
    const Vec3 h = normalized(l + v);
    const float nl = dot(n, l);
    const float nv = dot(n, v);
    if (nl <= 0.0F || nv <= 0.0F) {
        return 0.0F;
    }
    const float a2 = std::pow(m.roughness, 4.0F);
    const float d = a2 / (Pi * std::pow(dot(n, h) * dot(n, h) * (a2 - 1.0F) + 1.0F, 2.0F));
    const auto lambda = [a2](float c) { return (-1.0F + std::sqrt(1.0F + a2 * (1.0F - c * c) / (c * c))) / 2.0F; };
    const float g = 1.0F / (1.0F + lambda(nl) + lambda(nv));
    const float f0 = 0.04F * (1.0F - m.metallic) + m.baseColor[0] * m.metallic;
    const float f = f0 + (1.0F - f0) * std::pow(1.0F - dot(v, h), 5.0F);
    return ((1.0F - f) * (1.0F - m.metallic) * m.baseColor[0] / Pi + d * g * f / (4.0F * nl * nv)) * nl * Pi;
}

void checkTree(const std::vector<RayTree::Box>& boxes, int leaf, int most, const char* what) {
    const RayTree tree = RayTree::build(boxes, leaf, most);
    std::vector<int> seen(boxes.size(), 0);
    bool inside = true;
    const std::function<void(std::int32_t, const RayTree::Box&)> visit = [&](std::int32_t at, const RayTree::Box& around) {
        const auto within = [&](const RayTree::Box& box) {
            for (std::size_t a = 0; a < 3; ++a) {
                inside = inside && box.low[a] >= around.low[a] && box.high[a] <= around.high[a];
            }
        };
        if (at < 0) {
            const auto value = static_cast<std::uint32_t>(~at);
            for (std::uint32_t i = value >> 3; i <= (value >> 3) + (value & 7U); ++i) {
                ++seen[tree.order[i]];
                within(boxes[tree.order[i]]);
            }
            return;
        }
        const RayTree::Node& node = tree.nodes[static_cast<std::size_t>(at)];
        if (node.low0[0] < 1e30F) {
            visit(node.child0, {node.low0, node.high0});
        }
        if (node.low1[0] < 1e30F) {
            visit(node.child1, {node.low1, node.high1});
        }
    };
    if (!tree.nodes.empty()) {
        constexpr float Far = 1e38F;
        visit(0, {{-Far, -Far, -Far}, {Far, Far, Far}});
    }
    check(inside, QStringLiteral("%1: every box holds what is below it").arg(QLatin1String(what)));
    check(std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }), QStringLiteral("%1: everything is in it once").arg(QLatin1String(what)));
    check(tree.depth() <= most, QStringLiteral("%1: depth %2").arg(QLatin1String(what)).arg(tree.depth()));
}

void testTree() {
    std::mt19937 random(7);
    std::uniform_real_distribution<float> place(-10.0F, 10.0F);
    std::vector<RayTree::Box> boxes;
    checkTree(boxes, 4, RayTree::MostDepthOfTriangles, "nothing");
    const auto at = [](float x, float y, float z, float s) { return RayTree::Box{{x, y, z}, {x + s, y + s, z + s}}; };
    boxes.push_back(at(0, 0, 0, 1));
    checkTree(boxes, 4, RayTree::MostDepthOfTriangles, "one");
    checkTree(boxes, 1, RayTree::MostDepthOfBodies, "one body");
    boxes.assign(100000, at(1, 2, 3, 1));
    checkTree(boxes, 4, RayTree::MostDepthOfTriangles, "all in one place");
    boxes.clear();
    for (int i = 0; i < 5000; ++i) { // each split takes a single one off
        boxes.push_back(at(std::pow(1.02F, static_cast<float>(i % 3000)), 0, 0, 1e-3F));
    }
    checkTree(boxes, 4, RayTree::MostDepthOfTriangles, "ever farther");
    checkTree(boxes, 1, RayTree::MostDepthOfBodies, "ever farther bodies");
    boxes.clear();
    for (int i = 0; i < 1000000; ++i) {
        boxes.push_back(at(place(random), place(random), place(random), 0.05F));
    }
    QElapsedTimer timer;
    timer.start();
    const RayTree tree = RayTree::build(boxes, 4, RayTree::MostDepthOfTriangles);
    std::printf("tree of a million boxes: %.0f ms, depth %d\n", static_cast<double>(timer.nsecsElapsed()) / 1e6, tree.depth());
    checkTree(boxes, 4, RayTree::MostDepthOfTriangles, "a million");
}

// Hard lights without light between surfaces: what the rasteriser shows.
void testDirectLight(Studio& studio) {
    Scene3D scene;
    SurfaceMaterial body = matt(0.9F, 0.5F, 0.1F);
    body.roughness = 0.4F;
    scene.addMesh("ball", MeshPrimitives::sphere(96, 48), body, translation({-0.7F, 0, 0}) * scaling({1.4F, 1.4F, 1.4F}));
    body.metallic = 1.0F;
    scene.addMesh("box", MeshPrimitives::cube(), body, translation({0.9F, 0, 0}) * axisRotation(1, 35.0F) * scaling({-1.0F, 1.2F, 0.8F})); // mirrored
    scene.addMesh("wall", quad(), matt(0.8F, 0.8F, 0.8F), translation({0, 0, -1.5F}) * scaling({6, 6, 1}));
    SceneLight light;
    light.shadow.enabled = true;
    light.shadow.filter = ShadowFilter::Hard;
    light.shadow.resolution = 4096;
    scene.addLight("sun", light, axisRotation(1, 30.0F) * axisRotation(0, -20.0F));
    light.kind = LightKind::Spot;
    light.intensity = 12.0F;
    light.color = {0.2F, 0.5F, 1.0F};
    scene.addLight("spot", light, lookAtWorld({-2, 2, 3}, {0, 0, 0}, {0, 1, 0}));
    const Shot raster = studio.stage.shoot(scene);
    studio.both(scene, traced(64), [&](const QImage& image, const QString& way) {
        int off = 0;
        for (int y = 0; y < Size; ++y) {
            for (int x = 0; x < Size; ++x) {
                const Pixel a = pixelAt(image, x, y);
                const Pixel b = raster.at(x, y);
                off += near(a[0], b[0], 0.03F + 0.03F * b[0]) && near(a[1], b[1], 0.03F + 0.03F * b[1]) && near(a[2], b[2], 0.03F + 0.03F * b[2]) && near(a[3], b[3], 0.3F) ? 0 : 1;
            }
        }
        // Edges of shapes and shadows are sampled otherwise.
        check(off < Size * Size / 20, QStringLiteral("%1: direct light as the rasteriser: %2 of %3 pixels differ").arg(way).arg(off).arg(Size * Size));
    });
    Render3DOptions head = traced(16);
    head.headlight = true;
    Scene3D plain;
    plain.addMesh("ball", MeshPrimitives::sphere(96, 48), matt(0.5F, 0.5F, 0.5F), scaling({3, 3, 3}));
    Render3DOptions rastered = dark();
    rastered.headlight = true;
    const Pixel expected = studio.stage.shoot(plain, rastered).at(64, 40);
    studio.both(plain, head, [&](const QImage& image, const QString& way) {
        check(near(mean(image, 64, 40, 0)[0], expected[0], 0.01F), way + ": headlight " + text(mean(image, 64, 40, 0)) + ", rasterised " + text(expected));
    });
}

// Everything around sends 1: nothing may look brighter, white hardly darker.
void testFurnace(Studio& studio) {
    const std::int32_t white = studio.stage.picture(64, 32, [](float, float) { return Pixel{1, 1, 1, 1}; });
    SceneLight sky;
    sky.kind = LightKind::Environment;
    sky.texture = white;
    sky.shadow.enabled = true;
    const auto look = [&](const SurfaceMaterial& material, float least, float most, const char* what, bool shadows = true) {
        Scene3D scene;
        scene.addMesh("ball", MeshPrimitives::sphere(64, 32), material, scaling({3, 3, 3}));
        SceneLight light = sky;
        light.shadow.enabled = shadows;
        scene.addLight("sky", light, Mat4::identity());
        studio.both(scene, traced(256, 8), [&](const QImage& image, const QString& way) {
            for (const auto& [x, y] : {std::pair{64, 64}, std::pair{40, 64}, std::pair{64, 36}}) {
                const Pixel p = mean(image, x, y, 4);
                check(p[0] >= least && p[0] <= most && near(p[3], 1.0F, 1e-4F), QStringLiteral("%1: %2 in a white room: %3").arg(way, QLatin1String(what), text(p)));
            }
        });
    };
    look(matt(1, 1, 1), 0.93F, 1.01F, "white");
    look(matt(1, 1, 1), 0.93F, 1.01F, "white, without shadows", false);
    SurfaceMaterial metal = matt(1, 1, 1);
    metal.metallic = 1.0F;
    metal.roughness = 0.3F;
    look(metal, 0.96F, 1.01F, "metal");
    metal.roughness = 0.0F;
    look(metal, 0.98F, 1.01F, "a mirror");
    look(glass(1, 1, 1), 0.95F, 1.02F, "glass");
    SurfaceMaterial frosted = glass(1, 1, 1);
    frosted.roughness = 0.5F;
    look(frosted, 0.75F, 1.02F, "frosted glass");

    // The same sum whether the sky is aimed at or found: a small sun in it.
    const std::int32_t sun = studio.stage.picture(256, 128, [](float u, float v) {
        return std::abs(u - 0.5F) < 0.03F && std::abs(v - 0.25F) < 0.04F ? Pixel{100, 100, 100, 1} : Pixel{0.1F, 0.1F, 0.1F, 1};
    });
    Scene3D scene;
    SurfaceMaterial half = matt(0.5F, 0.5F, 0.5F);
    half.roughness = 0.3F;
    scene.addMesh("quad", quad(), half, axisRotation(0, -45.0F) * scaling({8, 8, 1}));
    sky.texture = sun;
    sky.shadow.enabled = false;
    scene.addLight("sky", sky, Mat4::identity());
    const Pixel aimed = mean(studio.shoot(studio.tracers[0], scene, traced(1024)), 64, 64, 6);
    scene.lights.back().shadow.enabled = true;
    studio.both(scene, traced(1024), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 6);
        check(near(p[0], aimed[0], 0.02F * aimed[0]), QStringLiteral("%1: a sun in the sky: %2 and %3").arg(way).arg(p[0]).arg(aimed[0]));
    });
}

// A rectangle over a plane, against the integral; and the same as a mesh that glows.
void testAreaLight(Studio& studio) {
    SurfaceMaterial floor = matt(0.6F, 0.6F, 0.6F);
    floor.roughness = 0.6F;
    SceneLight area;
    area.kind = LightKind::Area;
    area.width = 1.6F;
    area.height = 0.8F;
    area.intensity = 5.0F;
    constexpr float Height = 1.0F;
    double sum = 0.0;
    constexpr int Steps = 200;
    for (int i = 0; i < Steps; ++i) {
        for (int j = 0; j < Steps; ++j) {
            const Vec3 to{area.width * ((static_cast<float>(i) + 0.5F) / Steps - 0.5F), area.height * ((static_cast<float>(j) + 0.5F) / Steps - 0.5F), Height};
            const float away = length(to);
            const Vec3 l = to * (1.0F / away);
            sum += static_cast<double>(reflectance(floor, {0, 0, 1}, {0, 0, 1}, l) * l.z / (away * away)) / (Steps * Steps);
        }
    }
    const float expected = static_cast<float>(sum) * area.intensity;
    for (const bool shadows : {true, false}) {
        Scene3D scene;
        scene.addMesh("floor", quad(), floor, scaling({6, 6, 1}));
        area.shadow.enabled = shadows;
        // It shines along its -Z.
        scene.addLight("area", area, translation({0, 0, Height}));
        studio.both(scene, traced(512), [&](const QImage& image, const QString& way) {
            const Pixel p = mean(image, 64, 64, 1);
            check(near(p[0], expected, 0.03F * expected), QStringLiteral("%1: area light, shadows %2: %3, expected %4").arg(way).arg(shadows).arg(p[0]).arg(expected));
        });
        const Pixel raster = studio.stage.shoot(scene).at(64, 64);
        check(near(raster[0], expected, 0.25F * expected), QStringLiteral("area light rasterised: %1, expected %2").arg(raster[0]).arg(expected));
    }
    // Radiance I / A times pi, as a surface that sends it.
    Scene3D glowing;
    glowing.addMesh("floor", quad(), floor, scaling({6, 6, 1}));
    SurfaceMaterial lamp = matt(0, 0, 0);
    const float bright = area.intensity * Pi / (area.width * area.height);
    lamp.emission = {bright, bright, bright};
    glowing.addMesh("lamp", quad(), lamp, translation({0, 0, Height}) * scaling({-area.width, area.height, 1}) * axisRotation(1, 180.0F));
    glowing.materials.back().culling = CullingMode::Backface; // the camera looks through it
    glowing.parts.back() = {glowing.materials.back()};
    studio.both(glowing, traced(512), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 1);
        check(near(p[0], expected, 0.04F * expected), QStringLiteral("%1: a mesh that glows: %2, expected %3").arg(way).arg(p[0]).arg(expected));
    });
}

void testSoftShadow(Studio& studio) {
    Scene3D scene;
    scene.addMesh("floor", quad(), matt(0.8F, 0.8F, 0.8F), scaling({6, 6, 1}));
    // Half of the light is behind its edge at x = 0.
    scene.addMesh("edge", quad(), matt(0, 0, 0), translation({2.0F, 0, 1}) * scaling({4, 8, 1}));
    scene.materials.back().culling = CullingMode::Backface;
    scene.parts.back() = {scene.materials.back()};
    SceneLight point;
    point.kind = LightKind::Point;
    point.intensity = 4.0F;
    point.shadow.enabled = true;
    point.shadow.softness = 0.2F;
    scene.addLight("lamp", point, translation({0, 0, 2}));
    // Seen from below the edge: the camera must not meet it.
    CameraOptics optics;
    const std::int32_t camera = scene.addCamera("camera", optics, lookAtWorld({-1.0F, 0, 0.9F}, {0, 0, 0}, {0, 0, 1}));
    scene.activeCamera = camera;
    const Shot shot = studio.stage.shoot(scene);
    scene.lights.back().shadow.enabled = false;
    const QImage open = studio.shoot(studio.tracers[0], scene, traced(256));
    scene.lights.back().shadow.enabled = true;
    studio.both(scene, traced(512), [&](const QImage& image, const QString& way) {
        const auto share = [&](float x) {
            const QPointF at = shot.pixelOf({x, 0, 0});
            return mean(image, static_cast<int>(at.x()), static_cast<int>(at.y()), 0)[0] / mean(open, static_cast<int>(at.x()), static_cast<int>(at.y()), 0)[0];
        };
        check(near(share(0.0F), 0.5F, 0.12F), QStringLiteral("%1: half of the lamp is seen: %2").arg(way).arg(share(0.0F)));
        check(share(-0.35F) > 0.97F && share(0.4F) < 0.03F, QStringLiteral("%1: beside the half shadow: %2, %3").arg(way).arg(share(-0.35F)).arg(share(0.4F)));
    });
}

// Inside a ball that glows with 1 and gives half of the light back: 1 + 1/2 + 1/4 ...
void testBounces(Studio& studio) {
    Scene3D scene;
    SurfaceMaterial wall = matt(0.5F, 0.5F, 0.5F);
    wall.emission = {1, 1, 1};
    scene.addMesh("room", MeshPrimitives::sphere(64, 32), wall, scaling({20, 20, 20}));
    float before = 0.0F;
    for (const int bounces : {0, 1, 32}) {
        studio.both(scene, traced(128, bounces), [&](const QImage& image, const QString& way) {
            const float p = mean(image, 64, 64, 10)[0];
            const float least = bounces == 0 ? 1.45F : bounces == 1 ? 1.7F : 1.93F;
            const float most = bounces == 0 ? 1.56F : bounces == 1 ? 1.86F : 2.3F;
            check(p > least && p < most, QStringLiteral("%1: %2 bounces in a glowing room: %3").arg(way).arg(bounces).arg(p));
            before = std::max(before, p);
        });
    }
    // Light from around reaches a corner less than open ground.
    Scene3D corner;
    corner.addMesh("floor", quad(), matt(0.8F, 0.8F, 0.8F), axisRotation(0, -90.0F) * scaling({8, 8, 1}));
    corner.addMesh("wall", quad(), matt(0.8F, 0.8F, 0.8F), translation({0, 4, -1}) * scaling({8, 8, 1}));
    corner.activeCamera = corner.addCamera("camera", CameraOptics{}, lookAtWorld({0, 2, 4}, {0, 0, 0}, {0, 1, 0}));
    Render3DOptions ambient = traced(256, 0);
    ambient.ambient = 1.0F;
    const Shot shot = studio.stage.shoot(corner);
    studio.both(corner, ambient, [&](const QImage& image, const QString& way) {
        const auto at = [&](float z) {
            const QPointF p = shot.pixelOf({0, 0, z});
            return mean(image, static_cast<int>(p.x()), static_cast<int>(p.y()), 1)[0];
        };
        // What a wall of 8 m leaves of the sky, and 0.82 of it for a matt surface.
        const auto open = [](float away) { return 0.82F * 0.5F * (1.0F + away / std::hypot(away, 8.0F)); };
        check(near(at(-0.93F), open(0.07F), 0.03F) && near(at(1.2F), open(2.2F), 0.04F), QStringLiteral("%1: ambient light in a corner %2 of %3, before it %4 of %5").arg(way).arg(at(-0.93F)).arg(open(0.07F)).arg(at(1.2F)).arg(open(2.2F)));
    });
}

void testGlass(Studio& studio) {
    // Two sides of a pane before a grey wall.
    Scene3D pane;
    pane.addMesh("wall", quad(), unlit(0.5F, 0.5F, 0.5F), translation({0, 0, -2}) * scaling({12, 12, 1}));
    pane.addMesh("pane", MeshPrimitives::cube(), glass(0.25F, 1.0F, 1.0F), scaling({2, 2, 0.1F}));
    studio.both(pane, traced(256, 4), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 4);
        // (1 - r) / (1 + r) of 0.04 at both sides; the tint is that of the whole body.
        check(near(p[1], 0.5F * 0.923F, 0.012F) && near(p[0], 0.5F * 0.25F * 0.923F, 0.01F) && near(p[3], 1.0F, 1e-4F), way + ": through a pane " + text(p));
    });
    // A ball turns what is behind it around.
    const std::int32_t sides = studio.stage.picture(64, 64, [](float u, float) { return u < 0.5F ? Pixel{1, 0, 0, 1} : Pixel{0, 1, 0, 1}; });
    Scene3D ball;
    SurfaceMaterial wall = unlit(1, 1, 1);
    wall.texture(TextureSlot::BaseColor) = sides;
    ball.addMesh("wall", quad(), wall, translation({0, 0, -3}) * scaling({8, 8, 1}));
    ball.addMesh("ball", MeshPrimitives::sphere(96, 48), glass(1, 1, 1), scaling({2, 2, 2}));
    studio.both(ball, traced(64, 4), [&](const QImage& image, const QString& way) {
        const Pixel left = mean(image, 54, 64, 2);
        const Pixel outside = mean(image, 10, 64, 2);
        check(outside[0] > 0.99F && left[1] > 0.7F && left[0] < 0.2F, way + ": a ball of glass turns the picture: " + text(left) + ", beside it " + text(outside));
    });
    // Its shadow is as light as the glass.
    Scene3D shade;
    shade.addMesh("floor", quad(), matt(0.8F, 0.8F, 0.8F), scaling({12, 12, 1}));
    shade.addMesh("pane", MeshPrimitives::cube(), glass(0.25F, 1.0F, 1.0F), translation({3, 0, 3}) * scaling({3, 3, 0.05F}));
    SceneLight sun;
    sun.shadow.enabled = true;
    sun.shadow.filter = ShadowFilter::Hard;
    shade.addLight("sun", sun, axisRotation(1, 45.0F));
    const Pixel plain = [&] {
        Scene3D open = shade;
        open.lights.back().shadow.enabled = false;
        return mean(studio.shoot(studio.tracers[0], open, traced(16)), 64, 64, 2);
    }();
    studio.both(shade, traced(64), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 2);
        check(near(p[1] / plain[1], 0.9F, 0.05F) && near(p[0] / plain[0], 0.225F, 0.03F), way + ": light through a pane " + text(p) + " of " + text(plain));
    });
}

SurfaceMaterial water(float r, float g, float b, float depth) {
    SurfaceMaterial material = glass(r, g, b);
    material.ior = 1.333F;
    material.water.depth = depth;
    material.alpha = SurfaceAlpha::Blend;
    return material;
}
// 8 m wide, from 0.2 m below z = 0 to `top` with waves of `height`.
MeshHandle pool(float top, float height, float number) {
    constexpr int N = 128;
    auto mesh = std::make_shared<MeshData>();
    const auto vertex = [&](Vec3 p, Vec3 n) {
        n = normalized(n);
        mesh->positions.insert(mesh->positions.end(), {p.x, p.y, p.z});
        mesh->normals.insert(mesh->normals.end(), {n.x, n.y, n.z});
        mesh->uvs.insert(mesh->uvs.end(), {0.0F, 0.0F});
        return static_cast<std::uint32_t>(mesh->vertexCount() - 1);
    };
    const auto quadOf = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) { mesh->indices.insert(mesh->indices.end(), {a, b, c, a, c, d}); };
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const float x = 8.0F * static_cast<float>(i) / N - 4.0F;
            const float y = 8.0F * static_cast<float>(j) / N - 4.0F;
            const float w = number * 2.0F * Pi / 8.0F;
            const float px = w * (x + 4.0F);
            const float py = w * (y + 4.0F);
            vertex({x, y, top + height * std::sin(px) * std::sin(py)}, {-height * w * std::cos(px) * std::sin(py), -height * w * std::sin(px) * std::cos(py), 1.0F});
            if (i < N && j < N) {
                const auto a = static_cast<std::uint32_t>(j * (N + 1) + i);
                quadOf(a, a + 1, a + N + 2, a + N + 1);
            }
        }
    }
    const auto face = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
        const Vec3 n = cross(b - a, c - a);
        const std::uint32_t first = vertex(a, n);
        vertex(b, n);
        vertex(c, n);
        vertex(d, n);
        quadOf(first, first + 1, first + 2, first + 3);
    };
    const float low = -0.2F;
    face({-4, 4, low}, {4, 4, low}, {4, -4, low}, {-4, -4, low});
    face({-4, -4, low}, {4, -4, low}, {4, -4, top}, {-4, -4, top});
    face({4, -4, low}, {4, 4, low}, {4, 4, top}, {4, -4, top});
    face({4, 4, low}, {-4, 4, low}, {-4, 4, top}, {4, 4, top});
    face({-4, 4, low}, {-4, -4, low}, {-4, -4, top}, {-4, 4, top});
    mesh->finalize();
    return mesh;
}

void testWater(Studio& studio) {
    constexpr float Index = 1.333F;
    const auto through = [](float cosine) { // the coat of the renderer (Schlick), from the side of the air
        const float f0 = std::pow((Index - 1.0F) / (Index + 1.0F), 2.0F);
        return 1.0F - (f0 + (1.0F - f0) * std::pow(1.0F - cosine, 5.0F));
    };
    // Light of the sun at 40 degrees in a flat pool, 1 m deep: refracted, swallowed on its way
    // down and up. What comes out of water spreads by the square of the index.
    SceneLight sun;
    sun.shadow.enabled = true;
    sun.shadow.filter = ShadowFilter::Hard;
    const float slope = 40.0F * Pi / 180.0F;
    Scene3D dry;
    dry.addMesh("floor", quad(), matt(0.5F, 0.5F, 0.5F), scaling({7, 7, 1}));
    dry.addLight("sun", sun, axisRotation(1, 40.0F));
    const Pixel plain = mean(studio.shoot(studio.tracers[0], dry, traced(16)), 64, 64, 2);
    Scene3D flat = dry;
    flat.addMesh("water", pool(1.0F, 0.0F, 1.0F), water(0.5F, 1.0F, 1.0F, 1.0F), Mat4::identity());
    const float inside = std::cos(std::asin(std::sin(slope) / Index));
    const float open = through(std::cos(slope)) * through(1.0F) / (Index * Index);
    studio.both(flat, traced(256), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 2);
        const float red = std::pow(0.5F, 1.0F / inside + 1.0F);
        check(near(p[1] / plain[1], open, 0.02F * open) && near(p[0] / plain[0], open * red, 0.03F * open * red),
              way + QStringLiteral(": the floor of a pool: %1 and %2 of the light, by the book %3 and %4").arg(p[1] / plain[1]).arg(p[0] / plain[0]).arg(open).arg(open * red));
    });
    // Waves only move light: lines, but on the whole as much of it.
    Scene3D waves = dry;
    // Seen from within, two waves of 8 / 6 m wide.
    CameraOptics wide;
    wide.focalLengthMm = 0.8F * 18.0F / (8.0F / 6.0F);
    wide.nearClip = 0.01F;
    waves.activeCamera = waves.addCamera("camera", wide, translation({0, 0, 0.8F}));
    waves.addMesh("water", pool(1.0F, 0.06F, 6.0F), water(1.0F, 1.0F, 1.0F, 1.0F), Mat4::identity());
    std::vector<QImage> made;
    studio.both(waves, traced(256), [&](const QImage& image, const QString& way) {
        const Pixel all = mean(image, 63, 63, 63);
        float most = 0.0F;
        float least = 1e9F;
        for (int y = 2; y < 126; y += 2) {
            for (int x = 2; x < 126; x += 2) {
                const float here = mean(image, x, y, 1)[1] / all[1];
                most = std::max(most, here);
                least = std::min(least, here);
            }
        }
        check(near(all[1] / plain[1], through(std::cos(slope)), 0.04F), way + QStringLiteral(": waves keep the light: %1 of %2").arg(all[1] / plain[1]).arg(through(std::cos(slope))));
        check(most > 1.8F && least < 0.7F, way + QStringLiteral(": and gather it: %1 to %2 times").arg(least).arg(most));
        made.push_back(image);
    });
    std::printf("  caustics, both ways apart: %.4f\n", difference(made[0], made[1]));
    // Below a ball of water: the way that is searched against paths that find the lamp
    // themselves, as a ball that shines.
    const auto below = [&](bool lamp, bool ball) {
        Scene3D scene;
        scene.addMesh("floor", quad(), matt(0.5F, 0.5F, 0.5F), scaling({7, 7, 1}));
        if (ball) {
            scene.addMesh("ball", MeshPrimitives::sphere(128, 64), water(1, 1, 1, 1), translation({0, 0, 0.8F}));
        }
        if (lamp) {
            SceneLight light;
            light.kind = LightKind::Point;
            light.intensity = 10.0F;
            light.shadow.enabled = true;
            light.shadow.softness = 0.4F;
            scene.addLight("lamp", light, translation({2, 0, 4}));
        } else {
            SurfaceMaterial shines = unlit(1, 1, 1);
            for (float& c : shines.baseColor) {
                c = 10.0F / (0.4F * 0.4F);
            }
            shines.castsShadows = false;
            scene.addMesh("lamp", MeshPrimitives::sphere(64, 32), shines, translation({2, 0, 4}) * scaling({0.8F, 0.8F, 0.8F}));
        }
        const std::int32_t camera = scene.addCamera("camera", CameraOptics{}, lookAtWorld({-1.6F, 0, 3.0F}, {-0.2F, 0, 0}, {0, 1, 0}));
        scene.activeCamera = camera;
        return scene;
    };
    const QImage a = studio.shoot(studio.tracers[0], below(true, true), traced(512, 1));
    const QImage b = studio.shoot(studio.tracers[0], below(false, true), traced(8192, 1));
    const QImage bare = studio.shoot(studio.tracers[0], below(true, false), traced(64));
    const QImage shining = studio.shoot(studio.tracers[0], below(false, false), traced(64, 1));
    float most = 0.0F;
    double sum = 0.0;
    double other = 0.0;
    double apart = 0.0;
    for (int y = 6; y < 122; y += 4) {
        for (int x = 6; x < 60; x += 4) { // the floor before the ball
            const float p = mean(a, x, y, 2)[1] / mean(bare, x, y, 2)[1];
            const float q = mean(b, x, y, 2)[1] / mean(shining, x, y, 2)[1];
            most = std::max(most, q);
            sum += p;
            other += q;
            apart += std::abs(p - q);
        }
    }
    check(most > 1.8F, QStringLiteral("a ball of water is a burning glass: %1 times").arg(most));
    check(std::abs(sum / other - 1.0) < 0.05 && apart / other < 0.08, QStringLiteral("found and searched give the same: %1, apart by %2").arg(sum / other).arg(apart / other));
    // A white floor in clear water in a white room is white: what stays in comes out in the end.
    const std::int32_t white = studio.stage.picture(64, 32, [](float, float) { return Pixel{1, 1, 1, 1}; });
    Scene3D room;
    room.addMesh("floor", quad(), matt(1, 1, 1), scaling({7.9F, 7.9F, 1}));
    room.addMesh("water", pool(0.5F, 0.0F, 1.0F), water(1, 1, 1, 1), Mat4::identity());
    SceneLight sky;
    sky.kind = LightKind::Environment;
    sky.texture = white;
    sky.shadow.enabled = true;
    room.addLight("sky", sky, Mat4::identity());
    studio.both(room, traced(512, 32), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 4);
        check(p[0] > 0.88F && p[0] < 1.02F, way + ": a white pool in a white room " + text(p));
    });
}

// The rasteriser bends what is behind water within the picture and swallows light on the way.
void testWaterDrawn(Studio& studio) {
    const float f0 = std::pow(0.333F / 2.333F, 2.0F);
    Scene3D scene;
    scene.addMesh("wall", quad(), unlit(0.5F, 0.5F, 0.5F), translation({0, 0, -2}) * scaling({12, 12, 1}));
    scene.addMesh("pane", MeshPrimitives::cube(), water(0.25F, 1.0F, 1.0F, 1.0F), scaling({3, 3, 0.5F}));
    const auto drawn = [&](const Scene3D& what) { return studio.stage.shoot(what).layers[0]; };
    QImage image = drawn(scene);
    Pixel p = mean(image, 64, 64, 1);
    check(near(p[1], 0.5F * (1.0F - f0), 0.004F) && near(p[0], 0.5F * (1.0F - f0) * 0.5F, 0.004F) && near(p[3], 1.0F, 1e-3F), "half a metre of water " + text(p));
    // The wall in it: the way ends there.
    Scene3D inside;
    inside.addMesh("wall", quad(), unlit(0.5F, 0.5F, 0.5F), scaling({12, 12, 1}));
    inside.addMesh("water", pool(1.0F, 0.0F, 1.0F), water(0.25F, 1.0F, 1.0F, 1.0F), Mat4::identity());
    p = mean(drawn(inside), 64, 64, 1);
    check(near(p[0], 0.5F * (1.0F - f0) * 0.25F, 0.004F), "a metre down to the floor " + text(p));
    // From within.
    CameraOptics optics;
    optics.nearClip = 0.01F;
    Scene3D diver = inside;
    diver.activeCamera = diver.addCamera("diver", optics, translation({0, 0, 0.5F}));
    p = mean(drawn(diver), 64, 64, 1);
    check(near(p[0], 0.5F * 0.5F, 0.004F) && near(p[1], 0.5F, 0.002F), "half a metre seen by a diver " + text(p));
    // Without anything behind it there is less of it, not black.
    Scene3D alone;
    alone.addMesh("pane", MeshPrimitives::cube(), water(0.25F, 1.0F, 1.0F, 1.0F), scaling({3, 3, 0.5F}));
    p = mean(drawn(alone), 64, 64, 1);
    check(p[3] < 0.05F && p[0] < 0.01F, "water before nothing " + text(p));
    // An edge below slanted water is seen where the light from it goes: as paths see it.
    const std::int32_t sides = studio.stage.picture(64, 64, [](float u, float) { return u < 0.5F ? Pixel{0, 0, 0, 1} : Pixel{1, 1, 1, 1}; });
    SurfaceMaterial edge = unlit(1, 1, 1);
    edge.texture(TextureSlot::BaseColor) = sides;
    Scene3D bent;
    bent.addMesh("floor", quad(), edge, scaling({7, 7, 1}));
    const std::int32_t camera = bent.addCamera("camera", CameraOptics{}, lookAtWorld({-2.5F, 0, 3.0F}, {0, 0, 0}, {0, 1, 0}));
    bent.activeCamera = camera;
    const auto edgeOf = [](const QImage& of) {
        double sum = 0.0;
        for (int x = 40; x < 100; ++x) {
            sum += pixelAt(of, x, 64)[1] < 0.3F ? 1.0 : 0.0;
        }
        return sum;
    };
    const double dry = edgeOf(drawn(bent));
    bent.addMesh("water", pool(0.6F, 0.0F, 1.0F), water(1, 1, 1, 1), Mat4::identity());
    const double wet = edgeOf(drawn(bent));
    const double true_ = edgeOf(studio.shoot(studio.tracers[0], bent, traced(32)));
    check(std::abs(true_ - dry) > 3.5 && std::abs(wet - true_) < 0.35 * std::abs(true_ - dry), QStringLiteral("refraction moves an edge from %1 to %2, for real to %3").arg(dry).arg(wet).arg(true_));
}

void testAlphaAndCatcher(Studio& studio) {
    // Half there, and with holes, before nothing.
    const std::int32_t holes = studio.stage.picture(64, 64, [](float u, float) { return Pixel{0.2F, 0.6F, 0.9F, u < 0.5F ? 1.0F : 0.0F}; });
    Scene3D scene;
    SurfaceMaterial thin = unlit(0.6F, 0.6F, 0.6F);
    thin.alpha = SurfaceAlpha::Blend;
    thin.opacity = 0.3F;
    scene.addMesh("thin", quad(), thin, translation({-1, 0, 0}) * scaling({1.5F, 1.5F, 1}));
    SurfaceMaterial cut = unlit(1, 1, 1);
    cut.alpha = SurfaceAlpha::Cutout;
    cut.texture(TextureSlot::BaseColor) = holes;
    scene.addMesh("cut", quad(), cut, translation({1, 0, 0}) * scaling({1.5F, 1.5F, 1}));
    const Shot raster = studio.stage.shoot(scene);
    Render3DOptions options = traced(256);
    studio.both(scene, options, [&](const QImage& image, const QString& way) {
        for (const Vec3& at : {Vec3{-1, 0, 0}, Vec3{0.6F, 0, 0}, Vec3{1.4F, 0, 0}, Vec3{0, 1.8F, 0}}) {
            const QPointF p = raster.pixelOf(at);
            const Pixel got = mean(image, static_cast<int>(p.x()), static_cast<int>(p.y()), 0);
            const Pixel expected = raster.at(at);
            check(near(got[3], expected[3], 0.01F) && (expected[3] < 0.01F || near(got[1], expected[1], 0.01F)), way + ": see-through " + text(got) + ", rasterised " + text(expected));
        }
    });
    options.background = {0.1F, 0.2F, 0.3F, 1.0F};
    studio.both(scene, options, [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 10, 0);
        const Pixel through = mean(image, static_cast<int>(raster.pixelOf({-1, 0, 0}).x()), 64, 0);
        check(near(p[2], 0.3F, 1e-4F) && p[3] == 1.0F && near(through[2], 0.3F * 0.6F + 0.7F * 0.3F, 0.01F), way + ": over the background " + text(p) + text(through));
    });

    Scene3D caught;
    SurfaceMaterial catcher = matt(1, 1, 1);
    catcher.shading = SurfaceShading::ShadowCatcher;
    caught.addMesh("floor", quad(), catcher, scaling({6, 6, 1}));
    caught.addMesh("box", MeshPrimitives::cube(), matt(0.5F, 0.5F, 0.5F), translation({1.2F, 0, 1.2F}) * scaling({0.8F, 0.8F, 0.8F}));
    SceneLight sun;
    sun.shadow.enabled = true;
    sun.shadow.filter = ShadowFilter::Hard;
    caught.addLight("sun", sun, axisRotation(1, 45.0F));
    const Shot shown = studio.stage.shoot(caught);
    studio.both(caught, traced(64), [&](const QImage& image, const QString& way) {
        for (const Vec3& at : {Vec3{0, 0, 0}, Vec3{-1.2F, 0, 0}, Vec3{0, 1.2F, 0}}) {
            const QPointF p = shown.pixelOf(at);
            const Pixel got = mean(image, static_cast<int>(p.x()), static_cast<int>(p.y()), 0);
            check(near(got[3], shown.at(at)[3], 0.03F) && got[0] < 0.01F, way + ": caught shadow " + text(got) + ", rasterised " + text(shown.at(at)));
        }
    });
}

// Which side the camera sees, also of what is mirrored.
void testCulling(Studio& studio) {
    for (const CullingMode culling : {CullingMode::DoubleSided, CullingMode::Backface, CullingMode::Frontface}) {
        for (const float turn : {0.0F, 180.0F}) {
            for (const float side : {1.0F, -1.0F}) {
                Scene3D scene;
                SurfaceMaterial material = unlit(1, 1, 1);
                material.culling = culling;
                scene.addMesh("quad", quad(), material, axisRotation(1, turn) * scaling({2.0F * side, 2, 1}));
                const float expected = studio.stage.shoot(scene).at(64, 64)[3];
                studio.both(scene, traced(1), [&](const QImage& image, const QString& way) {
                    check(pixelAt(image, 64, 64)[3] == expected, QStringLiteral("%1: culling %2, turned %3, mirrored %4: %5, rasterised %6")
                                                                     .arg(way).arg(static_cast<int>(culling)).arg(turn).arg(side < 0.0F).arg(pixelAt(image, 64, 64)[3]).arg(expected));
                });
            }
        }
    }
}

void testMotionAndRelief(Studio& studio) {
    Scene3D now;
    now.addMesh("box", quad(), unlit(1, 1, 1), translation({-1, 0, 0}));
    Scene3D next = now;
    next.local[0] = translation({1, 0, 0});
    Render3DOptions options = traced(256);
    options.motionBlur = Render3DOptions::MotionBlur::Samples;
    options.motionSamples = 16;
    options.shutterAngle = 360.0F;
    options.shutterPhase = 0.0F;
    SceneMoments moments;
    moments.next = &next;
    Render3DOptions rastered = options;
    rastered.engine = Render3DOptions::Engine::Raster;
    const Shot blurred = studio.stage.shoot(now, rastered, moments);
    studio.both(now, options, [&](const QImage& image, const QString& way) {
        for (int x = 24; x < 104; x += 8) {
            const float got = mean(image, x, 64, 0)[3];
            check(near(got, blurred.at(x, 64)[3], 0.04F), QStringLiteral("%1: moves at %2: %3, rasterised %4").arg(way).arg(x).arg(got).arg(blurred.at(x, 64)[3]));
        }
    }, moments);

    // A card its depth map bends, its light with it.
    const std::int32_t hill = studio.stage.picture(128, 128, [](float u, float v) {
        const float h = std::exp(-20.0F * ((u - 0.5F) * (u - 0.5F) + (v - 0.4F) * (v - 0.4F)));
        return Pixel{h, h, h, 1};
    }, true);
    Scene3D card;
    SceneCard bent;
    bent.material = matt(0.8F, 0.8F, 0.8F);
    bent.aspect = 1.0F;
    bent.columns = bent.rows = 128;
    bent.depthTexture = hill;
    bent.displacement = 0.5F;
    card.addCard("card", bent, scaling({3, 3, 1}));
    card.addLight("sun", SceneLight{}, axisRotation(1, 50.0F));
    const Shot raster = studio.stage.shoot(card);
    studio.both(card, traced(32), [&](const QImage& image, const QString& way) {
        float worst = 0.0F;
        for (int y = 34; y < 94; y += 6) {
            for (int x = 34; x < 94; x += 6) {
                worst = std::max(worst, std::abs(mean(image, x, y, 1)[0] - mean(raster.layers[0], x, y, 1)[0]));
            }
        }
        check(worst < 0.04F, QStringLiteral("%1: a bent card differs by %2").arg(way).arg(worst));
    });
}

// Pictures of a camera on what it saw, seen from there and from the side.
void testProjection(Studio& studio) {
    const std::int32_t plate = studio.stage.picture(Size, Size, [](float u, float v) { return Pixel{u, v, 0.5F, 1.0F}; });
    for (const bool aside : {false, true}) {
        SurfaceMaterial projected = unlit(0, 0, 0);
        projected.texture(TextureSlot::BaseColor) = plate;
        projected.projection.projector = 0;
        projected.projection.occlusion = true;
        Scene3D scene;
        SceneProjector projector;
        projector.world = translation({0, 0, 5});
        projector.aspect = 1.0F;
        scene.projectors.push_back(projector);
        scene.addMesh("cube", MeshPrimitives::cube(), projected, scaling({1.4F, 1.4F, 1.4F}));
        scene.addMesh("wall", quad(), projected, translation({0, 0, -2}) * scaling({12, 12, 1}));
        scene.activeCamera = scene.addCamera("camera", CameraOptics{}, aside ? axisRotation(1, 40) * translation({0, 0, 7}) : projector.world);
        const Shot raster = studio.stage.shoot(scene);
        studio.both(scene, traced(16), [&](const QImage& image, const QString& way) {
            int off = 0;
            for (int y = 2; y < Size; y += 4) {
                for (int x = 2; x < Size; x += 4) {
                    off += near(pixelAt(image, x, y)[0], raster.at(x, y)[0], 0.02F) && near(pixelAt(image, x, y)[2], raster.at(x, y)[2], 0.02F) ? 0 : 1;
                }
            }
            check(off < (aside ? 32 : 8), QStringLiteral("%1: a projection, aside %2: %3 of 1024 pixels differ").arg(way).arg(aside).arg(off));
        });
    }
}

void testDenoiser(Studio& studio) {
    const std::int32_t checks = studio.stage.picture(64, 64, [](float u, float v) {
        const float c = (static_cast<int>(u * 8.0F) + static_cast<int>(v * 8.0F)) % 2 == 0 ? 0.8F : 0.2F;
        return Pixel{c, c, c, 1};
    });
    Scene3D room;
    SurfaceMaterial floor = matt(1, 1, 1);
    floor.texture(TextureSlot::BaseColor) = checks;
    room.addMesh("floor", quad(), floor, translation({0, -1, 0}) * axisRotation(0, -90.0F) * scaling({6, 6, 1}));
    room.addMesh("wall", quad(), matt(0.7F, 0.2F, 0.2F), translation({0, 1, -2}) * scaling({6, 6, 1}));
    room.addMesh("ball", MeshPrimitives::sphere(64, 32), matt(0.8F, 0.8F, 0.8F), translation({0, -0.4F, 0}) * scaling({1.2F, 1.2F, 1.2F}));
    SceneLight area;
    area.kind = LightKind::Area;
    area.intensity = 10.0F;
    area.shadow.enabled = true;
    room.addLight("area", area, translation({1, 2.5F, 0.5F}) * axisRotation(0, -90.0F));
    Render3DOptions options = traced(4096, 4);
    options.ambient = 0.1F;
    const QImage reference = studio.shoot(studio.tracers[0], room, options);
    options.paths.samples = 8;
    const double noisy = difference(studio.shoot(studio.tracers[0], room, options), reference);
    options.paths.denoise = true;
    const QImage smoothed = studio.shoot(studio.tracers[0], room, options);
    const double smooth = difference(smoothed, reference);
    if (qEnvironmentVariableIsSet("FX_SAVE")) {
        options.paths.denoise = false;
        QImage sheet(3 * Size, Size, QImage::Format_RGB32);
        const QImage raw = studio.shoot(studio.tracers[0], room, options);
        for (int x = 0; x < 3 * Size; ++x) {
            for (int y = 0; y < Size; ++y) {
                const Pixel p = pixelAt(x < Size ? raw : x < 2 * Size ? smoothed : reference, x % Size, y);
                const auto v = [&](std::size_t c) { return std::clamp(static_cast<int>(255.0F * std::pow(p[c], 1.0F / 2.2F)), 0, 255); };
                sheet.setPixel(x, y, qRgb(v(0), v(1), v(2)));
            }
        }
        sheet.scaled(9 * Size, 3 * Size).save(qEnvironmentVariable("FX_SAVE"));
        options.paths.denoise = true;
    }
    options.paths.samples = 4096;
    const double done = difference(studio.shoot(studio.tracers[0], room, options), reference);
    std::printf("denoiser: 8 samples are off by %.4f, smoothed by %.4f; 4096 smoothed by %.4f\n", noisy, smooth, done);
    check(smooth < 0.5 * noisy, "smoothing halves the noise");
    check(done < 0.004, "and leaves a finished picture alone");
    // Both ways are the same picture.
    options.paths.samples = 256;
    options.paths.denoise = false;
    const double apart = difference(studio.shoot(studio.tracers[0], room, options), studio.shoot(studio.tracers[1], room, options));
    check(apart < 0.004, QStringLiteral("ray queries and compute are apart by %1").arg(apart));
}

void testNothing(Studio& studio) {
    Scene3D empty;
    Render3DOptions options = traced(4, 2);
    options.background = {0.5F, 0.25F, 0.1F, 0.5F};
    options.paths.denoise = true;
    studio.both(empty, options, [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 64, 64, 3);
        check(near(p[0], 0.5F, 1e-3F) && near(p[3], 0.5F, 1e-3F), way + ": nothing but the background " + text(p));
    });
    for (Studio::Way& way : studio.tracers) {
        PathTracer::Job job = studio.job(empty, options, 0, 0);
        check(!way.tracer->render(job).error.isEmpty(), "a picture without pixels is refused");
        check(way.tracer->render(studio.job(empty, options, 1, 1)).frame != nullptr, "a single pixel");
    }
}

// Whoever does not wait goes on at once, sees pictures early and the newest in the end.
void testWaiting(Studio& studio, const std::shared_ptr<VulkanContext>& context) {
    Scene3D scene;
    scene.addMesh("ball", MeshPrimitives::sphere(64, 32), matt(0.8F, 0.8F, 0.8F), scaling({2, 2, 2}));
    Render3DOptions options = traced(100000, 4);
    options.ambient = 0.5F;
    PathTracer tracer(context, VulkanContext::Queue::Graphics, nullptr);
    std::atomic<int> calls{0};
    const auto ready = [&] { ++calls; };
    QElapsedTimer timer;
    const PathTracer::Job first = studio.job(scene, options, 960, 540);
    timer.start();
    PathTracer::Result result = tracer.start(first, ready);
    double longest = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    check(!result.frame && !result.exact, "nothing is there at once");
    timer.start();
    while (calls < 3 && timer.elapsed() < 20000) {
        QThread::msleep(1);
    }
    check(calls >= 3, "there are pictures before it is done");
    timer.start();
    result = tracer.start(first, ready);
    longest = std::max(longest, static_cast<double>(timer.nsecsElapsed()) / 1e6);
    check(result.frame && !result.exact && result.frame->deviceImage, "the newest so far");
    // A newer wish of the node takes its place.
    options.paths.samples = 64;
    const PathTracer::Job second = studio.job(scene, options, 960, 540);
    timer.start();
    tracer.start(second, ready);
    longest = std::max(longest, static_cast<double>(timer.nsecsElapsed()) / 1e6);
    PathTracer::Result done;
    while (!tracer.find(second.identity, &done) && timer.elapsed() < 20000) {
        QThread::msleep(1);
    }
    require(done.frame != nullptr && done.exact, "the newer one is finished: " + done.error);
    check(tracer.statistics().replaced == 1 && tracer.statistics().finished == 1, "the older one was given up");
    check(longest < 5.0, QStringLiteral("nobody waits: %1 ms").arg(longest));
    const double took = tracer.statistics().milliseconds;
    // Without the picture of the GPU it comes from memory.
    const QImage shown = pixelsOf(done.frame);
    const void* image = done.frame->deviceImage.get();
    done = {};
    result = {};
    options.paths.samples = 1;
    tracer.render(studio.job(scene, options, 64, 64)); // takes its place as the newest
    require(tracer.find(second.identity, &done), "still known");
    check(!done.frame->deviceImage && done.frame->sampleBits == 32 && image != nullptr, "from memory");
    check(difference(shown, pixelsOf(done.frame)) == 0.0, "the same picture");
    std::printf("start(): at most %.3f ms, 960 x 540 with 64 samples in %.0f ms\n", longest, took);
    // Closing in the middle of one.
    options.paths.samples = 16384;
    auto other = std::make_unique<PathTracer>(context, VulkanContext::Queue::Graphics, nullptr);
    calls = 0;
    other->start(studio.job(scene, options, 960, 540), ready);
    timer.start();
    while (calls < 1 && timer.elapsed() < 20000) {
        QThread::msleep(1);
    }
    timer.start();
    other.reset();
    check(timer.elapsed() < 500, QStringLiteral("closing waits for a slice: %1 ms").arg(timer.elapsed()));
}

// More pictures than the memory of its readers holds: old ones make room, none fails.
void testCrowded(Studio& studio, const std::shared_ptr<VulkanContext>& context) {
    Scene3D empty;
    Render3DOptions options = traced(1, 1);
    const auto memory = std::make_shared<VulkanHostFramePool>(context);
    PathTracer tracer(context, VulkanContext::Queue::Graphics, memory);
    const std::size_t each = std::size_t(3840) * 2160 * 16;
    const int most = static_cast<int>(3 * VulkanHostFramePool::DefaultBudgetBytes / each); // its own memory is as large
    for (int i = 0; i < most; ++i) {
        options.background = {static_cast<float>(i) / 64.0F, 0.0F, 0.0F, 1.0F};
        const PathTracer::Result result = tracer.render(studio.job(empty, options, 3840, 2160));
        require(result.frame != nullptr, QStringLiteral("picture %1 of %2: %3").arg(i).arg(most).arg(result.error));
    }
}

// However it is divided, also when the GPU has no memory for some slices: the same bits.
void testSlices(Studio& studio, const std::shared_ptr<VulkanContext>& context) {
    Scene3D scene;
    scene.addMesh("floor", quad(), matt(0.7F, 0.5F, 0.3F), translation({0, -1, 0}) * axisRotation(0, -90.0F) * scaling({8, 8, 1}));
    scene.addMesh("ball", MeshPrimitives::sphere(64, 32), matt(0.8F, 0.8F, 0.8F), scaling({1.5F, 1.5F, 1.5F}));
    scene.addMesh("water", pool(0.5F, 0.06F, 6.0F), water(0.5F, 0.9F, 1.0F, 1.0F), translation({0, -0.4F, 0}) * axisRotation(0, -90.0F));
    SceneLight area;
    area.kind = LightKind::Area;
    area.intensity = 10.0F;
    area.shadow.enabled = true;
    scene.addLight("area", area, translation({1, 2.5F, 0.5F}) * axisRotation(0, -90.0F));
    Render3DOptions options = traced(12, 4);
    options.ambient = 0.2F;
    const PathTracer::Job job = studio.job(scene, options, 1003, 571);
    QImage whole;
    for (const auto& [milliseconds, refused] : {std::pair{1000.0, 0}, std::pair{0.0, 0}, std::pair{2.0, 4}, std::pair{0.02, 0}}) {
        PathTracer tracer(context, VulkanContext::Queue::Graphics, nullptr);
        tracer.setSlices(milliseconds, refused);
        const PathTracer::Result result = tracer.render(job);
        require(result.frame != nullptr, QStringLiteral("slices of %1 ms, %2 refused: %3").arg(milliseconds).arg(refused).arg(result.error));
        const QImage picture = pixelsOf(result.frame);
        whole = whole.isNull() ? picture : whole;
        std::printf("slices of %.2f ms, %d refused: %.0f ms\n", milliseconds, refused, tracer.statistics().milliseconds);
        check(difference(picture, whole) == 0.0, QStringLiteral("slices of %1 ms give the same picture").arg(milliseconds));
    }
    PathTracer tracer(context, VulkanContext::Queue::Graphics, nullptr);
    tracer.setSlices(0.0, 100);
    check(!tracer.render(job).error.isEmpty(), "a GPU that never takes any is an error");
}

// From the node to the picture.
void testGraph(const std::shared_ptr<VulkanContext>& context) {
    SceneFrameSource source(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr), VulkanContext::Queue::Graphics, context);
    SceneFrameSource::Settings settings;
    settings.renderSize = {160, 90};
    source.setSettings(settings);
    const auto chainOf = [&](float engine, const char* what) {
        EffectStack stack;
        const int mesh = fxtest::add(stack, what);
        const int render = fxtest::add(stack, "scene3d.render", {{"engine", engine}, {"pathSamples", 32.0F}});
        fxtest::wire(stack, mesh, render);
        fxtest::wire(stack, render, EffectStack::MediaOut);
        return stack.chain(fxtest::contextOf(settings.renderSize));
    };
    const EffectChain paths = chainOf(1.0F, "scene3d.mesh");
    require(paths.media().size() == 1 && paths.media()[0].isScene() && paths.media()[0].scene->render.tracesPaths(), "a scene of paths");
    const auto shown = source.frame(paths.media()[0]);
    require(shown != nullptr, source.lastError());
    const Pixel p = pixelAt(pixelsOf(shown), 80, 45);
    check(p[3] > 0.99F && p[0] > 0.05F, "the cube is there: " + text(p));
    const auto renders = source.statistics().renders;
    check(source.frame(paths.media()[0]) != nullptr && source.statistics().renders == renders, "known the next time");
    EffectMediaRequest depth = paths.media()[0];
    depth.sceneLayer = SceneLayer::Depth;
    const auto distance = source.frame(depth);
    check(distance && pixelAt(distance->deviceImage->readback(), 80, 45)[0] > 1.0F, "its distances are rasterised");
    source.setSettings([&] {
        SceneFrameSource::Settings other = settings;
        other.defaultCamera.focalLengthMm = 80.0F;
        return other;
    }());
    source.frame(paths.media()[0]);
    check(source.statistics().renders > renders + 1, "another default camera is another picture");
    // Fog by its node; a Math node gives its falloff.
    EffectStack misty;
    const int air = fxtest::add(misty, "scene3d.fog", {{"density", 50.0F}, {"falloff", 20.0F}});
    const int cube = fxtest::add(misty, "scene3d.mesh");
    const int merge = fxtest::add(misty, "scene3d.merge");
    const int view = fxtest::add(misty, "scene3d.render", {{"engine", 1.0F}, {"pathSamples", 16.0F}});
    fxtest::wire(misty, cube, merge);
    fxtest::wire(misty, air, merge, EffectPorts::Second);
    fxtest::wire(misty, merge, view);
    fxtest::wire(misty, view, EffectStack::MediaOut);
    const auto fogOf = [&] {
        const EffectChain chain = misty.chain(fxtest::contextOf(settings.renderSize));
        require(chain.media().size() == 1 && chain.media()[0].isScene(), "a scene with fog");
        const auto picture = source.frame(chain.media()[0]);
        check(picture && pixelAt(pixelsOf(picture), 2, 85)[3] > 0.05F, "its fog is seen beside the cube: " + source.lastError());
        for (const SceneRecipeNode& row : chain.media()[0].scene->nodes) {
            if (row.op == SceneOp::Fog) {
                return row.values;
            }
        }
        return std::vector<float>{};
    };
    constexpr std::size_t Up = SceneValues::FogFloats;
    constexpr std::size_t Out = Up + 1 + SceneFog::Knots; // whether there is a curve, then its knots
    std::vector<float> row = fogOf();
    require(row.size() == Out + 1 + SceneFog::Knots, "a row of fog");
    check(row[Up] == 0.0F && row[Out] == 0.0F, "without curves it is exponential");
    const int curve = fxtest::add(misty, "mask.math", {{"function", 2.0F}});
    fxtest::wire(misty, curve, air, EffectPorts::FogUp);
    row = fogOf();
    check(row[Up] == 1.0F && near(row[Up + 1], 1.0F, 1e-4F) && near(row[Out - 1], 0.0F, 1e-4F) && row[Out] == 0.0F, "Vertical Falloff of a Math node: all on the ground, none at the top");
    fxtest::wire(misty, curve, air, EffectPorts::FogOut);
    std::vector<float> values = misty.instances()[static_cast<std::size_t>(misty.indexOfNode(air))].values;
    values[SceneValues::FogAlong] = 2.0F;
    misty.setValues(misty.indexOfNode(air), values);
    row = fogOf();
    check(row[Out] == 1.0F && near(row[Out + 1], 0.0F, 1e-4F) && near(row.back(), 1.0F, 1e-4F) && std::is_sorted(row.begin() + static_cast<std::ptrdiff_t>(Out + 1), row.end()),
          "Horizontal Falloff: none at the camera, all of it far away");
    // Particles and smoke too (more in multiscatter_twoway_coupling_tests).
    EffectStack sparks;
    const int subnet = fxtest::add(sparks, "simulation.subnet"); // with an emitter in it
    const int render = fxtest::add(sparks, "scene3d.render", {{"engine", 1.0F}, {"pathSamples", 16.0F}});
    fxtest::wire(sparks, subnet, render);
    fxtest::wire(sparks, render, EffectStack::MediaOut);
    const EffectChain particles = sparks.chain(fxtest::contextOf(settings.renderSize));
    require(particles.media().size() == 1 && particles.media()[0].isScene(), "a scene of particles");
    check(source.frame(particles.media()[0]) != nullptr && source.lastError().isEmpty(), "particles are traced: " + source.lastError());
    // Without them the scene is empty: what is left of it is another picture.
    std::vector<float> options = sparks.instances()[static_cast<std::size_t>(sparks.indexOfNode(render))].values;
    require(options.size() > SceneValues::RenderPathParticles && options[SceneValues::RenderPathParticles] == 1.0F, "particles are traced unless told otherwise");
    options[SceneValues::RenderPathParticles] = 0.0F;
    sparks.setValues(sparks.indexOfNode(render), options);
    const EffectChain without = sparks.chain(fxtest::contextOf(settings.renderSize));
    require(without.media().size() == 1, "still a scene");
    check(!(without.media()[0] == particles.media()[0]) && source.frame(without.media()[0]) != nullptr && source.lastError().isEmpty(), "Particles off is a picture of its own: " + source.lastError());
}

// Fog against the integral of its density, summed in small steps: drawn, and traced both ways.
// Rock and ripples finer than the mesh: light and shadow where there was none, the same for
// both ways to render; from far away, too small to be seen, the light on the whole stays.
void testDetail(Studio& studio) {
    const auto spreadOf = [](const QImage& image) { // mean and variation of the middle
        double sum = 0.0;
        double squares = 0.0;
        int count = 0;
        for (int y = 24; y < 104; y += 2) {
            for (int x = 24; x < 104; x += 2) {
                const auto v = static_cast<double>(mean(image, x, y, 0)[1]);
                sum += v;
                squares += v * v;
                ++count;
            }
        }
        const double middle = sum / count;
        return std::pair(middle, std::sqrt(std::max(squares / count - middle * middle, 0.0)) / std::max(middle, 1e-6));
    };
    const auto sceneOf = [](float detail, float away) {
        SurfaceMaterial rock;
        rock.baseColor = {0.5F, 0.5F, 0.5F};
        rock.roughness = 0.9F;
        rock.rock.strength = detail;
        rock.rock.size = 2.0F;
        Scene3D scene;
        scene.addMesh("rock", quad(), rock, translation({0, 0, -away}) * scaling({2.0F * away, 2.0F * away, 1}));
        SceneLight sun;
        sun.kind = LightKind::Directional;
        sun.intensity = 3.0F;
        scene.addLight("sun", sun, axisRotation(1, 55.0F));
        return scene;
    };
    const auto each = [&](const Scene3D& scene, const std::function<void(double, double, const QString&)>& look) {
        const auto seen = [&](const QImage& image, const QString& way) {
            const auto [middle, spread] = spreadOf(image);
            look(middle, spread, way);
        };
        seen(studio.stage.shoot(scene, dark()).layers[0], QStringLiteral("drawn"));
        studio.both(scene, traced(64), seen);
    };
    double plain = 0.0;
    each(sceneOf(0.0F, 4.0F), [&](double middle, double spread, const QString& way) {
        plain = middle;
        check(spread < 0.02, QStringLiteral("%1: even without rock, %2").arg(way).arg(spread));
    });
    each(sceneOf(1.0F, 4.0F), [&](double middle, double spread, const QString& way) {
        std::printf("  rock, %s: %.3f of %.3f, spread %.2f\n", qPrintable(way), middle, plain, spread);
        check(spread > 0.15 && spread < 1.2, QStringLiteral("%1: rock has light and shadow, %2").arg(way).arg(spread));
        check(middle > 0.45 * plain && middle < 1.4 * plain, QStringLiteral("%1: and is as bright, %2 of %3").arg(way).arg(middle).arg(plain));
    });
    each(sceneOf(1.0F, 4000.0F), [&](double middle, double spread, const QString& way) {
        check(spread < 0.05 && middle > 0.7 * plain && middle < 1.3 * plain, QStringLiteral("%1: no noise from afar, %2 of %3, spread %4").arg(way).arg(middle).arg(plain).arg(spread));
    });
}

// Light that turns once in a deep sea under a sun straight above, seen from there: known exactly.
// A sun of 1 makes a white surface 1 bright, so pi arrive.
void testSeaScatters(Studio& studio) {
    SurfaceMaterial sea = water(0.4F, 0.8F, 0.9F, 10.0F);
    sea.water.scatter = 0.02F;
    Scene3D scene;
    scene.addMesh("sea", MeshPrimitives::cube(), sea, translation({0, -2000, 0}) * scaling({4000, 4000, 4000}));
    SceneLight sun;
    sun.kind = LightKind::Directional;
    sun.intensity = 200.0F;
    scene.addLight("sun", sun, axisRotation(0, -90.0F));
    scene.activeCamera = scene.addCamera("camera", CameraOptics{}, translation({0, 50, 0}) * axisRotation(0, -90.0F));
    const float f0 = std::pow(0.333F / 2.333F, 2.0F);
    const auto wanted = [&](float colour) {
        const float thick = -std::log(colour) / 10.0F + sea.water.scatter;
        return Pi * 200.0F * (1.0F - f0) * (1.0F - f0) * sea.water.scatter / (8.0F * Pi * thick) / (1.333F * 1.333F);
    };
    Pixel black{};
    sea.water.scatter = 0.0F;
    Scene3D clear = scene;
    clear.materials.front() = sea;
    studio.both(clear, traced(64), [&](const QImage& image, const QString&) { black = mean(image, 40, 40, 6); });
    sea.water.scatter = 0.02F;
    studio.both(scene, traced(1024), [&](const QImage& image, const QString& way) {
        const Pixel p = mean(image, 40, 40, 6);
        for (const auto& [channel, colour] : {std::pair<std::size_t, float>{0, 0.4F}, {1, 0.8F}, {2, 0.9F}}) {
            check(near(p[channel] - black[channel], wanted(colour), 0.06F * wanted(colour)),
                  QStringLiteral("%1: channel %2 of a sea that scatters: %3, not %4").arg(way).arg(channel).arg(wanted(colour)).arg(p[channel] - black[channel]));
        }
    });
}

void testFog(Studio& studio) {
    SceneFog fog;
    fog.color = {0.8F, 0.6F, 0.4F};
    fog.density = 0.02F;
    fog.ground = -4.0F;
    fog.falloff = 10.0F;
    const auto densityAt = [](const SceneFog& of, double y) {
        const double up = (y - static_cast<double>(of.ground)) / static_cast<double>(of.falloff);
        return static_cast<double>(of.density) * (!of.vertical ? 1.0 : of.up.empty() ? std::exp(-std::max(up, 0.0)) : std::clamp(1.0 - up, 0.0, 1.0)); // `up` below
    };
    const auto hides = [&](const SceneFog& of, double y, double rise, double far) {
        double sum = 0.0;
        constexpr int Steps = 200000;
        for (int i = 0; i < Steps; ++i) {
            const double t = far * (i + 0.5) / Steps;
            const double away = of.out.empty() ? 1.0 : std::min(t * std::sqrt(1.0 - rise * rise) / static_cast<double>(of.distance), 1.0); // `out` below
            sum += t < static_cast<double>(of.start) ? 0.0 : densityAt(of, y + rise * t) * away * far / Steps;
        }
        return static_cast<float>((1.0 - std::exp(-sum)) * static_cast<double>(of.opacity));
    };
    Render3DOptions options = traced(1024);
    options.ambient = 1.0F;
    Render3DOptions drawn = dark();
    drawn.ambient = 1.0F;
    const auto each = [&](const Scene3D& scene, const std::function<void(const Pixel&, const QString&)>& look) {
        look(mean(studio.stage.shoot(scene, drawn).layers[0], 64, 64, 1), QStringLiteral("drawn"));
        studio.both(scene, options, [&](const QImage& image, const QString& way) { look(mean(image, 64, 64, 1), way); });
    };
    const auto sceneOf = [](const SceneFog& of, float degrees) { // from 2 m up, so many degrees up
        Scene3D scene;
        scene.fog = of;
        scene.activeCamera = scene.addCamera("camera", CameraOptics{}, translation({0, 2, 0}) * axisRotation(0, degrees));
        return scene;
    };
    for (int kind = 0; kind < 5; ++kind) {
        SceneFog of = fog;
        if (kind == 1) { // thinner in a straight line, by a curve
            for (int k = 0; k < SceneFog::Knots; ++k) {
                of.up.push_back(1.0F - static_cast<float>(k) / static_cast<float>(SceneFog::Knots - 1));
            }
        } else if (kind >= 3) { // thicker the farther away, also with the height or by itself
            of.vertical = kind == 3;
            of.distance = 30.0F;
            of.density = 0.05F;
            for (int k = 0; k < SceneFog::Knots; ++k) {
                of.out.push_back(static_cast<float>(k) / static_cast<float>(SceneFog::Knots - 1));
            }
        } else if (kind == 2) {
            of.start = 15.0F;
            of.opacity = 0.7F;
        }
        for (const float degrees : {-5.0F, 0.0F, 20.0F}) {
            const double rise = std::sin(static_cast<double>(degrees * Pi) / 180.0);
            Scene3D scene = sceneOf(of, degrees);
            const Mat4 ahead = translation({0, 2, 0}) * axisRotation(0, degrees);
            scene.addMesh("wall", quad(), unlit(0, 0, 0), ahead * translation({0, 0, -40}) * scaling({60, 60, 1}));
            const float wanted = hides(of, 2.0, rise, 40.0);
            each(scene, [&](const Pixel& p, const QString& way) {
                check(near(p[0], 0.8F * wanted, 0.006F) && near(p[2], 0.4F * wanted, 0.004F) && p[3] > 0.99F,
                      QStringLiteral("%1: fog %2 at %3 degrees hides %4, seen ").arg(way).arg(kind).arg(degrees).arg(wanted) + text(p));
            });
            // Something see-through half way; it does not shine: fog would show that light.
            SurfaceMaterial half = unlit(0, 0, 0);
            half.opacity = 0.5F;
            half.alpha = SurfaceAlpha::Blend;
            scene.addMesh("card", quad(), half, ahead * translation({0, 0, -20}) * scaling({60, 60, 1}));
            const float first = hides(of, 2.0, rise, 20.0);
            const float layered = 0.8F * first + 0.5F * 0.8F * (wanted - first);
            each(scene, [&](const Pixel& p, const QString& way) {
                check(near(p[0], layered, 0.01F), QStringLiteral("%1: fog %2 before and behind a card: %3, seen ").arg(way).arg(kind).arg(layered) + text(p));
            });
        }
        // Before nothing it is what is there of the picture.
        const float sky = hides(of, 2.0, std::sin(30.0 * static_cast<double>(Pi) / 180.0), 400.0);
        each(sceneOf(of, 30.0F), [&](const Pixel& p, const QString& way) {
            check(near(p[3], sky, 0.01F), QStringLiteral("%1: fog %2 before nothing hides %3, seen ").arg(way).arg(kind).arg(sky) + text(p));
        });
    }
    // A sun lights it by its phase, and a roof over half of the way takes that light: a shaft.
    options.ambient = drawn.ambient = 0.0F;
    double seen[2][3] = {};
    for (int roofed = 0; roofed < 2; ++roofed) {
        SceneFog of = fog;
        of.anisotropy = 0.5F;
        of.chunks = 32;
        Scene3D scene = sceneOf(of, 0.0F);
        scene.addMesh("wall", quad(), unlit(0, 0, 0), translation({0, 2, -40}) * scaling({60, 60, 1}));
        SceneLight sun;
        sun.shadow.enabled = true;
        sun.shadow.filter = ShadowFilter::Hard;
        sun.shadow.resolution = 4096;
        scene.addLight("sun", sun, axisRotation(0, -90.0F)); // from above
        if (roofed == 1) {
            scene.addMesh("roof", quad(), matt(0.5F, 0.5F, 0.5F), translation({0, 12, -10}) * axisRotation(0, -90.0F) * scaling({20, 20, 1}));
        }
        int which = 0;
        each(scene, [&](const Pixel& p, const QString&) { seen[roofed][which++] = static_cast<double>(p[0]); });
    }
    const double phase = 0.75 / (4.0 * std::pow(1.25, 1.5)); // times pi: across the light
    const double all = static_cast<double>(0.8F * hides(fog, 2.0, 0.0, 40.0)) * phase;
    const double beyond = all - static_cast<double>(0.8F * hides(fog, 2.0, 0.0, 20.0)) * phase;
    std::printf("fog in the sun %.4f: %.4f drawn, %.4f and %.4f traced; behind a roof %.4f: %.4f, %.4f, %.4f\n", all, seen[0][0], seen[0][1], seen[0][2], beyond, seen[1][0], seen[1][1], seen[1][2]);
    for (int way = 0; way < 3; ++way) {
        check(std::abs(seen[0][way] / all - 1.0) < 0.05, "fog scatters the sun");
        check(std::abs(seen[1][way] / beyond - 1.0) < 0.12, "and has shadows in it");
    }
}

void measure(Studio& studio) {
    Scene3D scene;
    scene.addMesh("floor", quad(), matt(0.6F, 0.6F, 0.6F), translation({0, -1, 0}) * axisRotation(0, -90.0F) * scaling({30, 30, 1}));
    for (int i = 0; i < 64; ++i) {
        SurfaceMaterial material = i % 4 == 0 ? glass(0.9F, 1.0F, 0.95F) : matt(0.7F, 0.5F, 0.3F);
        material.metallic = i % 4 == 1 ? 1.0F : 0.0F;
        material.roughness = 0.05F + 0.1F * static_cast<float>(i % 5);
        scene.addMesh("ball" + std::to_string(i), MeshPrimitives::sphere(128, 64), material,
                      translation({static_cast<float>(i % 8) * 1.1F - 3.8F, -0.5F, -static_cast<float>(i / 8) * 1.1F}));
    }
    SceneLight area;
    area.kind = LightKind::Area;
    area.intensity = 20.0F;
    area.shadow.enabled = true;
    scene.addLight("area", area, translation({2, 4, 0}) * axisRotation(0, -90.0F));
    Render3DOptions options = traced(16, 4);
    options.ambient = 0.2F;
    options.paths.denoise = true;
    for (const Studio::Way& way : studio.tracers) {
        way.tracer->render(studio.job(scene, options, 64, 64)); // meshes and programs
        require(way.tracer->render(studio.job(scene, options, 1920, 1080)).frame != nullptr, "1920 x 1080");
        std::printf("%s: 1920 x 1080, a million triangles, 16 samples, 4 bounces: %.0f ms\n", way.name, way.tracer->statistics().milliseconds);
    }
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testTree();
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("pathtracing_render_tests skipped: %s\n", qPrintable(error));
        return fxtest::finish("pathtracing_render_tests");
    }
    std::printf("%s follows rays %s\n", qPrintable(context->deviceName()), context->hasRayQueries() ? "itself" : "in a shader");
    Studio studio(context);
    testNothing(studio);
    testDirectLight(studio);
    testFurnace(studio);
    testAreaLight(studio);
    testSoftShadow(studio);
    testBounces(studio);
    testGlass(studio);
    testWater(studio);
    testWaterDrawn(studio);
    testDetail(studio);
    testSeaScatters(studio);
    testFog(studio);
    testAlphaAndCatcher(studio);
    testCulling(studio);
    testMotionAndRelief(studio);
    testProjection(studio);
    testDenoiser(studio);
    testWaiting(studio, context);
    testCrowded(studio, context);
    testSlices(studio, context);
    testGraph(context);
    measure(studio);
    return fxtest::finish("pathtracing_render_tests");
}
