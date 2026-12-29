// The studio side of the 3D renderer on the GPU, against numbers worked out on
// the CPU: Cook-Torrance and its pictures, alpha, culling, shadows, environment
// light, the layers (AOVs), cards that cross and bend, camera projection and
// animated USD files. Exits with 0 and a note when no Vulkan device is there.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/SceneStage.h"
#include "Support/TestCheck.h"

#include "backend/Effects/Channels/LayerTap.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/RenderCore/Scene3D/VulkanSceneRenderer.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <tuple>

using fxtest::check;
using fxtest::require;

namespace {

constexpr int Size = 128;
constexpr float Pi = 3.14159265358979F;
constexpr unsigned AllLayers = 0x3F; // without the deep samples

using fxtest::dark;
using fxtest::Pixel;
using fxtest::pixelAt;
using fxtest::Shot;
using fxtest::Stage;

QString text(const Pixel& p) { return QStringLiteral("(%1, %2, %3, %4)").arg(p[0]).arg(p[1]).arg(p[2]).arg(p[3]); }
bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
bool near(const Pixel& a, const Pixel& b, float tolerance) {
    return near(a[0], b[0], tolerance) && near(a[1], b[1], tolerance) && near(a[2], b[2], tolerance) &&
           near(a[3], b[3], tolerance);
}

// A quad of 1 m that faces the default camera (z = 5, looking down -Z).
MeshHandle quad() { return MeshPrimitives::grid(1, 1); }

SurfaceMaterial unlit(float r, float g, float b) {
    SurfaceMaterial material;
    material.baseColor = {r, g, b};
    material.shading = SurfaceShading::Unlit;
    return material;
}

// The reflection model once more, from the papers: GGX (Walter 2007), height-
// correlated Smith (Heitz 2014), Schlick.
Pixel reflectance(const SurfaceMaterial& m, const Vec3& n, const Vec3& v, const Vec3& l) {
    const auto dotOf = [](const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const Vec3 h = normalized(l + v);
    const float nl = dotOf(n, l);
    const float nv = dotOf(n, v);
    const float nh = dotOf(n, h);
    const float vh = dotOf(v, h);
    const float a = m.roughness * m.roughness;
    const float a2 = a * a;
    const float d = a2 / (Pi * std::pow(nh * nh * (a2 - 1.0F) + 1.0F, 2.0F));
    const auto lambda = [a2](float c) { return (-1.0F + std::sqrt(1.0F + a2 * (1.0F - c * c) / (c * c))) / 2.0F; };
    const float g = 1.0F / (1.0F + lambda(nl) + lambda(nv));
    Pixel out{0, 0, 0, 1};
    for (std::size_t c = 0; c < 3; ++c) {
        const float f0 = 0.04F * (1.0F - m.metallic) + m.baseColor[c] * m.metallic;
        const float f = f0 + (1.0F - f0) * std::pow(1.0F - vh, 5.0F);
        const float diffuse = (1.0F - f) * (1.0F - m.metallic) * m.baseColor[c] / Pi;
        out[c] = (diffuse + d * g * f / (4.0F * nl * nv)) * nl * Pi;
    }
    return out;
}

void testReflection(Stage& stage) {
    const struct {
        float metallic, roughness, angle;
    } cases[] = {{0.0F, 0.5F, 30.0F}, {1.0F, 0.3F, 20.0F}, {0.5F, 0.8F, 60.0F}, {0.0F, 0.15F, 5.0F}};
    for (const auto& c : cases) {
        SurfaceMaterial material;
        material.baseColor = {0.9F, 0.5F, 0.1F};
        material.metallic = c.metallic;
        material.roughness = c.roughness;
        Scene3D scene;
        scene.addMesh("quad", quad(), material, scaling({4, 4, 1}));
        const Mat4 turn = axisRotation(1, c.angle);
        scene.addLight("key", SceneLight{}, turn);
        const Shot shot = stage.shoot(scene);
        // The pixel right of and below the centre: its ray is known.
        const QPointF origin = shot.pixelOf({0, 0, 0});
        const QPointF metre = shot.pixelOf({1, -1, 0});
        const float offset = static_cast<float>(0.5 / (metre.x() - origin.x()));
        const Vec3 view = normalized(Vec3{-offset, offset, 5.0F});
        const Pixel expected = reflectance(material, {0, 0, 1}, view, normalized(transformVector(turn, {0, 0, 1})));
        const Pixel got = shot.at(Size / 2, Size / 2);
        check(near(got, expected, 2e-3F * std::max(1.0F, expected[0])),
              QStringLiteral("metallic %1, roughness %2, light at %3 degrees: %4, expected %5")
                  .arg(c.metallic).arg(c.roughness).arg(c.angle).arg(text(got), text(expected)));
    }
    // HDR emission, unlit, and light that is not clamped.
    Scene3D bright;
    SurfaceMaterial glow;
    glow.emission = {12.0F, 0.5F, 0.0F};
    glow.baseColor = {0, 0, 0};
    glow.metallic = 1.0F;
    bright.addMesh("quad", quad(), glow, scaling({4, 4, 1}));
    check(near(stage.shoot(bright).at(64, 64), {12.0F, 0.5F, 0.0F, 1.0F}, 1e-4F), "emission above 1 arrives as it is");
    SceneLight point;
    point.kind = LightKind::Point;
    point.intensity = 8.0F;
    Scene3D falloff;
    SurfaceMaterial white;
    white.baseColor = {1, 1, 1};
    white.roughness = 1.0F;
    falloff.addMesh("quad", quad(), white, scaling({4, 4, 1}));
    falloff.addLight("point", point, translation({0, 0, 2}));
    const Pixel lit = stage.shoot(falloff).at(64, 64);
    const Pixel facing = reflectance(white, {0, 0, 1}, {0, 0, 1}, {0, 0, 1});
    check(near(lit[0], facing[0] * 8.0F / 4.0F, 5e-3F), QStringLiteral("inverse square: %1").arg(lit[0]));
    // A lamp in chrome is brighter than a half can be: it stays a number, with room for a gain.
    SurfaceMaterial chrome;
    chrome.baseColor = {0.95F, 0.95F, 1.0F};
    chrome.metallic = 1.0F;
    chrome.roughness = 0.05F;
    SceneLight lamp;
    lamp.intensity = 200.0F;
    Scene3D mirror;
    mirror.addMesh("quad", quad(), chrome, scaling({4, 4, 1}));
    mirror.addLight("lamp", lamp, axisRotation(1, 5.0F));
    const Shot shining = stage.shoot(mirror);
    float brightest = 0.0F;
    bool numbers = true;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            const float value = shining.at(x, y)[0];
            numbers = numbers && std::isfinite(value) && value >= 0.0F;
            brightest = std::max(brightest, value);
        }
    }
    check(numbers && brightest == 32000.0F, QStringLiteral("a lamp in chrome: %1").arg(brightest));
    // A spot: nothing outside its cone.
    SceneLight spot = point;
    spot.kind = LightKind::Spot;
    spot.coneAngle = 30.0F;
    Scene3D cone;
    cone.addMesh("quad", quad(), white, scaling({4, 4, 1}));
    cone.addLight("spot", spot, translation({0, 0, 2}));
    const Shot spotted = stage.shoot(cone);
    check(near(spotted.at(64, 64)[0], lit[0], 1e-3F) && spotted.at(Vec3{1.2F, 0, 0})[0] == 0.0F,
          "a spot light ends at its cone");
}

void testTextures(Stage& stage) {
    // Red on the left, blue at the bottom right: orientation and the edges.
    const std::int32_t corners = stage.picture(64, 64, [](float u, float v) {
        return Pixel{u < 0.5F ? 1.0F : 0.0F, v < 0.5F ? 1.0F : 0.0F, 4.0F * (u > 0.5F && v > 0.5F ? 1.0F : 0.0F), 1.0F};
    });
    SurfaceMaterial textured = unlit(1, 1, 1);
    textured.texture(TextureSlot::BaseColor) = corners;
    Scene3D scene;
    scene.addMesh("quad", quad(), textured, scaling({4, 4, 1}));
    const Shot shot = stage.shoot(scene);
    check(near(shot.at(Vec3{-1, 1, 0}), {1, 1, 0, 1}, 1e-3F) && near(shot.at(Vec3{1, 1, 0}), {0, 1, 0, 1}, 1e-3F) &&
              near(shot.at(Vec3{-1, -1, 0}), {1, 0, 0, 1}, 1e-3F) && near(shot.at(Vec3{1, -1, 0}), {0, 0, 4, 1}, 1e-3F),
          "a picture lies the right way round and keeps values above 1");

    // Metallic from blue, roughness from green: as if the values were set.
    const std::int32_t packed = stage.picture(8, 8, [](float, float) { return Pixel{0.0F, 0.4F, 0.75F, 1.0F}; }, true);
    SurfaceMaterial numbers;
    numbers.baseColor = {0.9F, 0.5F, 0.1F};
    numbers.metallic = 0.75F;
    numbers.roughness = 0.4F;
    SurfaceMaterial maps = numbers;
    maps.metallic = maps.roughness = 1.0F;
    maps.texture(TextureSlot::Metallic) = maps.texture(TextureSlot::Roughness) = packed;
    const auto litBy = [&](const SurfaceMaterial& material, float angle, MeshHandle mesh = quad()) {
        Scene3D s;
        s.addMesh("quad", std::move(mesh), material, scaling({4, 4, 1}));
        s.addLight("key", SceneLight{}, axisRotation(1, angle));
        return stage.shoot(s, dark(), {}, sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Normal));
    };
    check(near(litBy(numbers, 25).at(64, 64), litBy(maps, 25).at(64, 64), 1e-3F), "metallic and roughness maps");

    // A normal that leans 0.6 along +u: the layer shows it, light from there is brighter.
    const std::int32_t leaning = stage.picture(8, 8, [](float, float) { return Pixel{0.8F, 0.5F, 0.9F, 1.0F}; }, true);
    const std::int32_t upward = stage.picture(8, 8, [](float, float) { return Pixel{0.5F, 0.8F, 0.9F, 1.0F}; }, true);
    SurfaceMaterial bumped = numbers;
    bumped.texture(TextureSlot::Normal) = leaning;
    const MeshHandle tangential = withTangents(quad());
    const Shot bump = litBy(bumped, 30, tangential);
    check(near(bump.at(64, 64, SceneLayer::Normal), {0.6F, 0, 0.8F, 1}, 2e-3F),
          "normal map along u: " + text(bump.at(64, 64, SceneLayer::Normal)));
    check(bump.at(64, 64)[0] > litBy(bumped, -30, tangential).at(64, 64)[0] * 1.5F, "light from where the bump looks is brighter");
    bumped.texture(TextureSlot::Normal) = upward;
    check(near(litBy(bumped, 30, tangential).at(64, 64, SceneLayer::Normal), {0, 0.6F, 0.8F, 1}, 2e-3F),
          "green up is up");
    // Two draws of one scene do not build a picture twice.
    const std::uint64_t builds = stage.renderer->statistics().textureBuilds;
    stage.shoot(scene);
    check(stage.renderer->statistics().textureBuilds == builds, "pictures stay on the GPU between renders");

    // Finished textures look the same, take a fifth of the memory, and the picture may go.
    for (const auto& [row, isData] : {std::pair(maps.texture(TextureSlot::BaseColor), false), std::pair(maps.texture(TextureSlot::Roughness), true)}) {
        if (row < 0) {
            continue;
        }
        const Shot before = litBy(maps, 25);
        ScenePicture& worn = stage.rows[static_cast<std::size_t>(row)];
        const std::uint64_t full = worn.image->byteSize();
        QString error;
        const std::shared_ptr<const DeviceImage> texture = stage.renderer->texture(worn, &error);
        require(texture != nullptr, error);
        check(texture->size() == worn.image->size() && texture->byteSize() < std::max<std::uint64_t>(full, 65536) + 65536, "a finished texture is small");
        worn = {texture, worn.identity + 1000, isData, true};
        const std::uint64_t held = stage.renderer->statistics().textureBytes;
        const Shot after = litBy(maps, 25);
        check(near(before.at(64, 64), after.at(64, 64), 6e-3F), "a finished texture looks like its picture: " + text(before.at(64, 64)) + " " + text(after.at(64, 64)));
        check(stage.renderer->statistics().textureBytes == held, "and is not kept twice");
    }
}

void testAlphaAndCulling(Stage& stage) {
    const std::int32_t halves = stage.picture(64, 64, [](float u, float) {
        return Pixel{0.8F, 0.4F, 0.2F, u < 0.5F ? 0.25F : 0.75F};
    });
    SurfaceMaterial material = unlit(1, 1, 1);
    material.texture(TextureSlot::BaseColor) = halves;
    const auto shoot = [&](SurfaceAlpha alpha, float threshold) {
        material.alpha = alpha;
        material.alphaThreshold = threshold;
        Scene3D scene;
        scene.addMesh("back", quad(), unlit(0, 0, 1), translation({0, 0, -1}) * scaling({6, 6, 1}));
        scene.addMesh("quad", quad(), material, scaling({4, 4, 1}));
        return stage.shoot(scene, dark(), {}, sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Depth));
    };
    const Vec3 left{-1, 0, 0};
    const Vec3 right{1, 0, 0};
    const Shot opaque = shoot(SurfaceAlpha::Opaque, 0.5F);
    check(near(opaque.at(left), {0.8F, 0.4F, 0.2F, 1}, 1e-3F), "opaque ignores alpha: " + text(opaque.at(left)));
    const Shot cutout = shoot(SurfaceAlpha::Cutout, 0.5F);
    check(near(cutout.at(left), {0, 0, 1, 1}, 1e-3F) && near(cutout.at(right), {0.8F, 0.4F, 0.2F, 1}, 1e-3F),
          "a cutout shows what is behind its holes: " + text(cutout.at(left)));
    check(near(cutout.at(left, SceneLayer::Depth)[0], 6.0F, 1e-3F) && near(cutout.at(right, SceneLayer::Depth)[0], 5.0F, 1e-3F),
          "and so does its depth");
    check(near(shoot(SurfaceAlpha::Cutout, 0.2F).at(left), {0.8F, 0.4F, 0.2F, 1}, 1e-3F), "the threshold decides");
    const Shot blend = shoot(SurfaceAlpha::Blend, 0.5F);
    check(near(blend.at(left), {0.2F, 0.1F, 0.05F + 0.75F, 1}, 2e-3F) &&
              near(blend.at(right), {0.6F, 0.3F, 0.15F + 0.25F, 1}, 2e-3F),
          "a blend is the exact Over: " + text(blend.at(left)));

    const auto culled = [&](CullingMode mode, float turn, const Vec3& scale) {
        SurfaceMaterial sided = unlit(1, 0, 0);
        sided.culling = mode;
        Scene3D scene;
        scene.addMesh("quad", quad(), sided, axisRotation(1, turn) * scaling(scale));
        return stage.shoot(scene).at(64, 64)[3] > 0.5F;
    };
    for (const bool mirrored : {false, true}) {
        const Vec3 scale{mirrored ? -4.0F : 4.0F, 4, 1};
        check(culled(CullingMode::Backface, 0, scale) && !culled(CullingMode::Backface, 180, scale), "backfaces are left out");
        check(!culled(CullingMode::Frontface, 0, scale) && culled(CullingMode::Frontface, 180, scale), "front faces are left out");
        check(culled(CullingMode::DoubleSided, 0, scale) && culled(CullingMode::DoubleSided, 180, scale), "both sides");
    }
}

// A floor seen from the front and above, a cube over it, light from above.
void testShadows(Stage& stage) {
    const auto scene = [](SceneLight light, const Mat4& place, SurfaceShading floor) {
        Scene3D s;
        const Mat4 seenFromAbove = axisRotation(0, 90.0F); // the floor's +Y looks at the camera
        SurfaceMaterial white;
        white.baseColor = {1, 1, 1};
        white.roughness = 1.0F;
        white.shading = floor;
        const std::int32_t root = s.addGroup("room", seenFromAbove);
        s.addMesh("floor", MeshPrimitives::plane(), white, scaling({6, 1, 6}), root);
        // Beside the line of sight, so its shadow on the floor can be seen.
        SurfaceMaterial blocker = white;
        blocker.shading = SurfaceShading::Pbr;
        s.addMesh("cube", MeshPrimitives::cube(), blocker, translation({-1.0F, 1.0F, 0}) * scaling({0.5F, 0.5F, 0.5F}), root);
        light.shadow.enabled = true;
        s.addLight("light", light, place);
        return s;
    };
    SceneLight sun;
    sun.shadow.softness = 0.02F;
    // Travels right and away from the camera: the shadow falls 1 m to the right.
    const Mat4 slanted = axisRotation(1, -45.0F);
    const Vec3 inShadow{0.0F, 0, 0};
    const Vec3 inLight{1.3F, 0, 0};
    for (const ShadowFilter filter : {ShadowFilter::Hard, ShadowFilter::Pcf, ShadowFilter::Pcss}) {
        sun.shadow.filter = filter;
        const Shot shot = stage.shoot(scene(sun, slanted, SurfaceShading::Pbr));
        check(shot.at(inShadow)[0] < 0.02F && shot.at(inLight)[0] > 0.5F,
              QStringLiteral("shadow filter %1: %2 in the shadow, %3 beside it")
                  .arg(static_cast<int>(filter)).arg(shot.at(inShadow)[0]).arg(shot.at(inLight)[0]));
        // No acne: the lit floor is even.
        float darkest = 10.0F;
        for (int i = 0; i < 20; ++i) {
            darkest = std::min(darkest, shot.at(Vec3{1.2F, -1.0F + 0.1F * static_cast<float>(i), 0})[0]);
        }
        check(darkest > 0.6F * shot.at(inLight)[0], QStringLiteral("no shadow on itself (%1)").arg(darkest));
        const Shot matte = stage.shoot(scene(sun, slanted, SurfaceShading::ShadowCatcher));
        check(matte.at(inShadow)[3] > 0.97F && matte.at(inShadow)[0] == 0.0F && matte.at(inLight)[3] < 0.01F,
              QStringLiteral("a shadow catcher is the shadow alone (%1, %2)").arg(matte.at(inShadow)[3]).arg(matte.at(inLight)[3]));
    }
    for (const LightKind kind : {LightKind::Point, LightKind::Spot}) {
        SceneLight lamp = sun;
        lamp.kind = kind;
        lamp.coneAngle = 100.0F;
        lamp.intensity = 20.0F;
        // On the line through the cube to the point in the shadow.
        const Shot shot = stage.shoot(scene(lamp, translation({-2, 0, 2}) * slanted, SurfaceShading::Pbr));
        check(shot.at(inShadow)[0] < 0.05F && shot.at(inLight)[0] > 0.1F,
              QStringLiteral("light %1 casts too: %2, %3").arg(static_cast<int>(kind)).arg(shot.at(inShadow)[0]).arg(shot.at(inLight)[0]));
    }
    // A larger light: a wider edge.
    const auto edge = [&](float softness) {
        sun.shadow.filter = ShadowFilter::Pcss;
        sun.shadow.softness = softness;
        const Shot shot = stage.shoot(scene(sun, slanted, SurfaceShading::ShadowCatcher));
        int between = 0;
        for (int x = 64; x < Size; ++x) {
            const float a = shot.at(x, 64)[3];
            between += a > 0.05F && a < 0.95F ? 1 : 0;
        }
        return between;
    };
    const int tight = edge(0.01F);
    const int wide = edge(0.25F);
    check(wide > tight + 4, QStringLiteral("softness widens the penumbra: %1 and %2 pixels").arg(tight).arg(wide));
    // The maps are kept while nothing moves.
    const std::uint64_t passes = stage.renderer->statistics().shadowPasses;
    edge(0.25F);
    check(stage.renderer->statistics().shadowPasses == passes, "shadow maps are kept while nothing moves");
}

void testEnvironment(Stage& stage) {
    const std::int32_t even = stage.picture(64, 32, [](float, float) { return Pixel{0.5F, 0.5F, 0.5F, 1.0F}; });
    // Bright where +X is.
    const std::int32_t side = stage.picture(256, 128, [](float u, float) {
        return Pixel{std::abs(u - 0.75F) < 0.1F ? 10.0F : 0.0F, 0.0F, 0.0F, 1.0F};
    });
    const auto ball = [&](std::int32_t picture, float metallic, float roughness) {
        SurfaceMaterial material;
        material.baseColor = {1, 1, 1};
        material.metallic = metallic;
        material.roughness = roughness;
        SceneLight sky;
        sky.kind = LightKind::Environment;
        sky.texture = picture;
        Scene3D scene;
        scene.addMesh("ball", MeshPrimitives::sphere(64, 32), material, scaling({3, 3, 3}));
        scene.addLight("sky", sky, Mat4::identity());
        return stage.shoot(scene);
    };
    for (const float metallic : {0.0F, 1.0F}) {
        for (const float roughness : {0.1F, 0.5F}) {
            const float got = ball(even, metallic, roughness).at(64, 64)[0];
            check(near(got, 0.5F, 0.05F), QStringLiteral("white in an even surrounding of 0.5 (metallic %1, roughness %2): %3")
                                              .arg(metallic).arg(roughness).arg(got));
        }
    }
    const Shot lit = ball(side, 0.0F, 0.9F);
    check(lit.at(Vec3{1.2F, 0, 0.8F})[0] > 4.0F * lit.at(Vec3{-1.2F, 0, 0.8F})[0], "the picture lights from its own side");
}

// The shadows of the environment: what a ball over a floor takes away is known.
void testEnvironmentShadows(Stage& stage) {
    const auto over = [&](std::int32_t picture, SurfaceShading floor, bool shadows, const Vec3& ball) {
        SurfaceMaterial white;
        white.baseColor = {1, 1, 1};
        white.roughness = 1.0F;
        SurfaceMaterial ground = white;
        ground.shading = floor;
        SceneLight sky;
        sky.kind = LightKind::Environment;
        sky.texture = picture;
        sky.shadow.enabled = shadows;
        Scene3D scene;
        scene.addMesh("floor", MeshPrimitives::plane(), ground, translation({0, -1, 0}) * scaling({12, 1, 12}));
        scene.addMesh("ball", MeshPrimitives::sphere(64, 32), white, translation(ball));
        scene.addLight("sky", sky, Mat4::identity());
        return stage.shoot(scene);
    };
    const std::int32_t even = stage.picture(64, 32, [](float, float) { return Pixel{1.0F, 1.0F, 1.0F, 1.0F}; });
    // Under a ball of radius r whose middle is d above a floor, (r / d)^2 of an even sky is gone.
    const Vec3 middle{0, 0, 0};
    const Vec3 below{0, -1, 0};
    // Beside it: (r / d)^2 * cos(slant).
    const Vec3 beside{1.0F, -1, 0};
    const auto meanAround = [](const Shot& shot, const Vec3& point, std::size_t channel) {
        float sum = 0.0F;
        const QPointF p = shot.pixelOf(point);
        for (int y = -1; y <= 1; ++y) {
            for (int x = -2; x <= 2; ++x) {
                sum += shot.at(static_cast<int>(p.x()) + x, static_cast<int>(p.y()) + y)[channel] / 15.0F;
            }
        }
        return sum;
    };
    const Shot open = over(even, SurfaceShading::Pbr, false, middle);
    const Shot shaded = over(even, SurfaceShading::Pbr, true, middle);
    const Shot matte = over(even, SurfaceShading::ShadowCatcher, true, middle);
    const float taken[3] = {1.0F - meanAround(shaded, below, 0) / meanAround(open, below, 0), meanAround(matte, below, 3), meanAround(matte, beside, 3)};
    std::printf("environment shadow under a ball: %.3f on a floor, %.3f caught (0.250), %.3f beside it (0.088)\n", taken[0], taken[1], taken[2]);
    check(near(taken[0], 0.25F, 0.04F) && near(taken[1], 0.25F, 0.04F), "an even sky leaves the share that is known");
    check(near(taken[2], 0.088F, 0.03F), "and beside the ball");
    check(matte.at(Vec3{4.0F, -1, -3.0F})[3] < 0.02F, "far from it the floor is open");
    check(over(even, SurfaceShading::ShadowCatcher, false, middle).at(below)[3] == 0.0F, "without its shadows the environment leaves none");

    // A sun of one pixel in a dim sky, 45 degrees up on the side of -X: its shadow is sharp and in its place.
    const std::int32_t sun = stage.picture(512, 256, [](float u, float v) {
        const bool there = std::abs(u - 128.5F / 512.0F) < 0.1F / 512.0F && std::abs(v - 64.5F / 256.0F) < 0.1F / 256.0F;
        return there ? Pixel{60000.0F, 60000.0F, 60000.0F, 1.0F} : Pixel{0.05F, 0.05F, 0.05F, 1.0F};
    });
    const Shot sunny = over(sun, SurfaceShading::ShadowCatcher, true, middle);
    const float inside = sunny.at(Vec3{1.0F, -1, 0})[3];
    const float outside = sunny.at(Vec3{2.1F, -1, 0})[3];
    const float other = sunny.at(Vec3{-1.4F, -1, 0})[3];
    check(inside > 0.85F && outside < 0.06F && other < 0.06F,
          QStringLiteral("the sun of a picture casts where it stands: %1, beside %2 and %3").arg(inside).arg(outside).arg(other));
    int soft = 0;
    const int row = static_cast<int>(sunny.pixelOf({1.0F, -1, 0}).y());
    for (int x = 64; x < Size; ++x) {
        const float a = sunny.at(x, row)[3];
        soft += a > 0.15F && a < 0.75F ? 1 : 0;
    }
    check(soft <= 6, QStringLiteral("with a narrow edge (%1 pixels)").arg(soft));
    const std::uint64_t passes = stage.renderer->statistics().shadowPasses;
    over(sun, SurfaceShading::Pbr, true, middle);
    over(sun, SurfaceShading::Pbr, true, middle);
    check(stage.renderer->statistics().shadowPasses == passes + 1, "its maps are kept while nothing moves");
}

// A polished floor shows what stands on it: at the pixel where the mirrored point is seen.
void testScreenReflections(Stage& stage) {
    Render3DOptions mirror = dark();
    mirror.reflections = Render3DOptions::Reflections::ScreenSpace;
    const std::int32_t blue = stage.picture(64, 32, [](float, float) { return Pixel{0.0F, 0.0F, 0.2F, 1.0F}; });
    const auto room = [&](float roughness, SurfaceAlpha alpha, float height) {
        SurfaceMaterial floor;
        floor.baseColor = {1, 1, 1};
        floor.metallic = 1.0F;
        floor.roughness = roughness;
        floor.alpha = alpha;
        SceneLight sky;
        sky.kind = LightKind::Environment;
        sky.texture = blue;
        Scene3D scene;
        scene.addMesh("floor", MeshPrimitives::plane(), floor, translation({0, -1, 0}) * scaling({12, 1, 12}));
        // Red below, green above.
        scene.addMesh("low", MeshPrimitives::cube(), unlit(1, 0, 0), translation({0, height - 0.25F, 0}) * scaling({1.0F, 0.5F, 1.0F}));
        scene.addMesh("high", MeshPrimitives::cube(), unlit(0, 1, 0), translation({0, height + 0.25F, 0}) * scaling({1.0F, 0.5F, 1.0F}));
        scene.addLight("sky", sky, Mat4::identity());
        return scene;
    };
    const Vec3 eye{0, 0, 5};
    // Where the floor shows `point`.
    const auto seenAt = [&](const Vec3& point) {
        const Vec3 below{point.x, -2.0F - point.y, point.z};
        return eye + (below - eye) * ((-1.0F - eye.y) / (below.y - eye.y));
    };
    const Scene3D scene = room(0.02F, SurfaceAlpha::Opaque, -0.5F);
    const Shot plain = stage.shoot(scene);
    const Shot shown = stage.shoot(scene, mirror);
    const Vec3 red = seenAt({0.1F, -0.7F, 0.5F});
    const Vec3 green = seenAt({0.1F, -0.25F, 0.5F});
    const Vec3 past = seenAt({1.5F, -0.5F, 0.5F});
    check(near(plain.at(red), {0, 0, 0.2F, 1}, 0.03F), QStringLiteral("the surroundings alone: %1").arg(text(plain.at(red))));
    check(near(shown.at(red), {1, 0, 0, 1}, 0.05F) && near(shown.at(green), {0, 1, 0, 1}, 0.05F),
          QStringLiteral("the floor shows the cubes: %1 %2").arg(text(shown.at(red))).arg(text(shown.at(green))));
    check(near(shown.at(past), plain.at(past), 0.01F), QStringLiteral("beside them the surroundings stay: %1").arg(text(shown.at(past))));
    // Everywhere the picture that is known, but for a pixel at the edges.
    int wrong = 0;
    int judged = 0;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            const Pixel is = shown.at(x, y);
            const Pixel was = plain.at(x, y);
            const bool floor = was[3] > 0.99F && near(was, {0, 0, 0.2F, 1}, 0.03F);
            judged += floor ? 1 : 0;
            // Pure colours only: nothing between, nothing darker.
            wrong += floor && !near(is, {1, 0, 0, 1}, 0.06F) && !near(is, {0, 1, 0, 1}, 0.06F) && !near(is, was, 0.06F) ? 1 : 0;
        }
    }
    check(judged > 1000 && wrong < judged / 20, QStringLiteral("the reflection has no holes: %1 of %2 pixels are something between").arg(wrong).arg(judged));
    // With the shadows of the sky as well: what is shown is not darkened by them.
    Scene3D shaded = scene;
    shaded.lights.back().shadow.enabled = true;
    const Shot both = stage.shoot(shaded, mirror);
    check(near(both.at(red), {1, 0, 0, 1}, 0.05F) && near(both.at(green), {0, 1, 0, 1}, 0.05F),
          QStringLiteral("nor does the shadow of the sky darken what it shows: %1 %2").arg(text(both.at(red))).arg(text(both.at(green))));
    // A rough floor blurs them, with the same light.
    const Shot rough = stage.shoot(room(0.3F, SurfaceAlpha::Opaque, -0.5F), mirror);
    // What it should show: the cubes and the sky over all micro facets (many rays on the CPU).
    const auto truth = [&](const Vec3& at) {
        constexpr int Rays = 20000;
        constexpr float A = 0.3F * 0.3F;
        const Vec3 view = normalized(eye - at);
        std::array<double, 3> sum{};
        for (int i = 0; i < Rays; ++i) {
            const float u = (static_cast<float>(i) + 0.5F) / Rays;
            const float phi = 2.39996323F * static_cast<float>(i);
            const float cosine = std::sqrt((1.0F - u) / (1.0F + (A * A - 1.0F) * u));
            const float sine = std::sqrt(1.0F - cosine * cosine);
            const Vec3 half{sine * std::cos(phi), cosine, sine * std::sin(phi)};
            const float vh = dot(view, half);
            const Vec3 way = half * (2.0F * vh) - view;
            if (vh <= 0.0F || way.y <= 0.0F) {
                continue;
            }
            const float v = way.y * std::sqrt(view.y * view.y * (1.0F - A * A) + A * A);
            const float l = view.y * std::sqrt(way.y * way.y * (1.0F - A * A) + A * A);
            const double weight = 4.0 * 0.5 / static_cast<double>(v + l) * way.y * vh / cosine / Rays;
            // The front of the cubes is all of them the camera sees.
            const float t = (0.5F - at.z) / way.z;
            const Vec3 met = at + way * t;
            const bool hit = t > 0.0F && std::abs(met.x) < 0.5F && met.y > -1.0F && met.y < 0.0F;
            sum[hit ? (met.y < -0.5F ? 0 : 1) : 2] += weight * (hit ? 1.0 : 0.2);
        }
        return sum;
    };
    for (const Vec3& point : {red, green, seenAt({0.45F, -0.5F, 0.5F})}) {
        const std::array<double, 3> known = truth(point);
        std::array<double, 3> soft{};
        const QPointF p = rough.pixelOf(point);
        for (int y = -2; y <= 2; ++y) {
            for (int x = -2; x <= 2; ++x) {
                for (std::size_t c = 0; c < 3; ++c) {
                    soft[c] += rough.at(static_cast<int>(p.x()) + x, static_cast<int>(p.y()) + y)[c] / 25.0;
                }
            }
        }
        std::printf("rough reflection: %.3f %.3f %.3f, known %.3f %.3f %.3f\n", soft[0], soft[1], soft[2], known[0], known[1], known[2]);
        for (std::size_t c = 0; c < 3; ++c) {
            check(std::abs(soft[c] - known[c]) < 0.1, QStringLiteral("a rough floor blurs them as it should (%1 for %2)").arg(soft[c]).arg(known[c]));
        }
    }
    // A see-through one does it as well.
    const Shot pane = stage.shoot(room(0.02F, SurfaceAlpha::Blend, -0.5F), mirror);
    check(near(pane.at(red), {1, 0, 0, 1}, 0.05F), QStringLiteral("a see-through surface reflects too: %1").arg(text(pane.at(red))));
    // Nothing to reflect: the same picture.
    Scene3D ball;
    ball.addMesh("ball", MeshPrimitives::sphere(64, 32), scene.materials[0], Mat4::identity());
    ball.addLight("sky", scene.lights[0], Mat4::identity());
    const Shot alone = stage.shoot(ball);
    const Shot same = stage.shoot(ball, mirror);
    float most = 0.0F;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            for (std::size_t c = 0; c < 4; ++c) {
                most = std::max(most, std::abs(alone.at(x, y)[c] - same.at(x, y)[c]));
            }
        }
    }
    // At the rim a pixel holds too much depth to tell its own surface apart.
    check(most < 0.01F, QStringLiteral("a ball alone does not reflect itself (%1)").arg(most));
}

void testLayers(Stage& stage) {
    Scene3D scene;
    SurfaceMaterial glass = unlit(1, 0.5F, 0.25F);
    glass.alpha = SurfaceAlpha::Blend;
    glass.opacity = 0.25F;
    scene.addMesh("glass", quad(), glass, translation({0.3F, 0.2F, -2}) * axisRotation(1, 30) * scaling({2, 2, 1}));
    CameraOptics optics;
    scene.activeCamera = scene.addCamera("camera", optics, translation({0, 0, 5}));
    Scene3D next = scene;
    next.local[0] = translation({0.4F, 0.25F, -2}) * axisRotation(1, 33) * scaling({2, 2, 1});
    next.local[1] = translation({0.05F, 0, 4.9F}) * axisRotation(1, 0.5F);
    SceneMoments moments;
    moments.next = &next;
    const Shot shot = stage.shoot(scene, dark(), moments, AllLayers);
    // Every pixel inside: the ray through its centre meets the plane where the
    // layers say.
    const Mat4 world = scene.local[0];
    const Vec3 normal = normalized(transformVector(axisRotation(1, 30), {0, 0, 1}));
    const Vec3 centre = transformPoint(world, {0, 0, 0});
    const FrustumSlope slope = frustumSlope(optics, Size, Size);
    Mat4 nextProjection;
    std::copy(std::begin(shot.data.camera.nextViewProjection), std::end(shot.data.camera.nextViewProjection), nextProjection.m.begin());
    float worstDepth = 0, worstPosition = 0, worstNormal = 0, worstVelocity = 0;
    int inside = 0;
    int edges = 0;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            const Pixel depth = shot.at(x, y, SceneLayer::Depth);
            const Pixel alpha = shot.at(x, y);
            if (depth[3] == 0.0F) {
                check(depth[0] == 0.0F && shot.at(x, y, SceneLayer::Velocity)[0] == 0.0F && alpha[3] == 0.0F, "nothing is nothing");
                continue;
            }
            edges += alpha[3] < 0.249F ? 1 : 0;
            const Vec3 eye{0, 0, 5};
            const Vec3 ray{((static_cast<float>(x) + 0.5F) / Size * 2 - 1) * slope.right,
                           (1 - (static_cast<float>(y) + 0.5F) / Size * 2) * slope.top, -1};
            const Vec3 toPlane = centre - eye;
            const float t = dot(toPlane, normal) / dot(ray, normal);
            const Vec3 hit = eye + ray * t;
            const Pixel position = shot.at(x, y, SceneLayer::Position);
            if (alpha[3] < 0.249F) {
                continue; // a corner of the pixel: a sample beside the centre
            }
            ++inside;
            worstDepth = std::max(worstDepth, std::abs(depth[0] - t));
            worstPosition = std::max({worstPosition, std::abs(position[0] - hit.x), std::abs(position[1] - hit.y),
                                      std::abs(position[2] - hit.z)});
            const Pixel n = shot.at(x, y, SceneLayer::Normal);
            worstNormal = std::max({worstNormal, std::abs(n[0] - normal.x), std::abs(n[1] - normal.y), std::abs(n[2] - normal.z)});
            // The same point of the plane one frame later.
            const Vec3 local = transformPoint(axisRotation(1, -30), hit - centre);
            const Vec3 later = transformPoint(next.local[0], {local.x / 2, local.y / 2, 0});
            const Vec3 ndc = projectPoint(nextProjection, later);
            const float dx = (ndc.x * 0.5F + 0.5F) * Size - (static_cast<float>(x) + 0.5F);
            const float dy = -((ndc.y * 0.5F + 0.5F) * Size - (static_cast<float>(y) + 0.5F));
            const Pixel v = shot.at(x, y, SceneLayer::Velocity);
            worstVelocity = std::max({worstVelocity, std::abs(v[0] - dx), std::abs(v[1] - dy)});
        }
    }
    check(inside > 500 && worstDepth < 1e-3F && worstPosition < 1e-3F && worstNormal < 1e-4F,
          QStringLiteral("depth, position and normal under alpha 0.25: worst %1 m, %2 m, %3").arg(worstDepth).arg(worstPosition).arg(worstNormal));
    check(worstVelocity < 0.01F, QStringLiteral("velocity of object and camera together: worst %1 pixels").arg(worstVelocity));
    std::printf("layers: %d pixels, worst depth %.2g m, position %.2g m, velocity %.2g px, %d edge pixels\n", inside,
                static_cast<double>(worstDepth), static_cast<double>(worstPosition), static_cast<double>(worstVelocity), edges);
    Render3DOptions inverse = dark();
    inverse.depthOutput = Render3DOptions::DepthOutput::Inverse;
    const Shot inverted = stage.shoot(scene, inverse, {}, sceneLayerBit(SceneLayer::Depth));
    const int cx = static_cast<int>(shot.pixelOf(centre).x());
    const int cy = static_cast<int>(shot.pixelOf(centre).y());
    check(near(inverted.at(cx, cy, SceneLayer::Depth)[0] * shot.at(cx, cy, SceneLayer::Depth)[0], 1.0F, 1e-4F), "1 / Z on request");
    // Nobody asks: no pass.
    const std::uint64_t passes = stage.renderer->statistics().dataPasses;
    stage.shoot(scene);
    check(stage.renderer->statistics().dataPasses == passes, "without layers no data pass runs");
}

void testCards(Stage& stage) {
    const auto card = [](SurfaceMaterial material) {
        SceneCard c;
        c.material = std::move(material);
        c.aspect = 1.0F;
        return c;
    };
    // Two cards through each other: each is in front on its own side.
    const std::int32_t red = stage.picture(16, 16, [](float, float) { return Pixel{1, 0, 0, 1}; });
    const std::int32_t green = stage.picture(16, 16, [](float, float) { return Pixel{0, 1, 0, 1}; });
    SurfaceMaterial first = unlit(1, 1, 1);
    first.texture(TextureSlot::BaseColor) = red;
    SurfaceMaterial second = unlit(1, 1, 1);
    second.texture(TextureSlot::BaseColor) = green;
    const Mat4 a = axisRotation(1, 45) * scaling({3, 3, 3});
    const Mat4 b = axisRotation(1, -45) * scaling({3, 3, 3});
    for (const bool swapped : {false, true}) {
        Scene3D scene;
        scene.addCard("one", card(swapped ? second : first), swapped ? b : a);
        scene.addCard("two", card(swapped ? first : second), swapped ? a : b);
        const Shot shot = stage.shoot(scene);
        // Turned by 45 degrees its left edge comes to the viewer.
        check(near(shot.at(48, 64), {1, 0, 0, 1}, 1e-3F) && near(shot.at(80, 64), {0, 1, 0, 1}, 1e-3F),
              "crossing cards: " + text(shot.at(48, 64)) + " " + text(shot.at(80, 64)));
    }
    // See-through: sorted per pixel, whatever the order of the nodes.
    first.alpha = second.alpha = SurfaceAlpha::Blend;
    first.opacity = second.opacity = 0.5F;
    Pixel sides[2][2];
    for (const int swapped : {0, 1}) {
        Scene3D scene;
        scene.addCard("one", card(swapped ? second : first), swapped ? b : a);
        scene.addCard("two", card(swapped ? first : second), swapped ? a : b);
        const Shot shot = stage.shoot(scene);
        sides[swapped][0] = shot.at(48, 64);
        sides[swapped][1] = shot.at(80, 64);
    }
    // Straight alpha: 0.5 front over 0.5 back = (2/3, 1/3), 0.75.
    check(near(sides[0][0], {2.0F / 3, 1.0F / 3, 0, 0.75F}, 2e-3F) && near(sides[0][1], {1.0F / 3, 2.0F / 3, 0, 0.75F}, 2e-3F),
          "see-through crossing cards: " + text(sides[0][0]) + " " + text(sides[0][1]));
    check(near(sides[0][0], sides[1][0], 1e-6F) && near(sides[0][1], sides[1][1], 1e-6F), "the order of the nodes is nothing");
    // Any number over each other, the farthest laid down first.
    constexpr int Sheets = 100;
    const auto thin = [&](float r, float g) {
        SurfaceMaterial material = unlit(r, g, 0);
        material.alpha = SurfaceAlpha::Blend;
        material.opacity = 0.03F;
        return material;
    };
    Scene3D pile;
    for (int i = Sheets - 1; i >= 0; --i) {
        pile.addCard("sheet" + std::to_string(i), card(i < Sheets / 2 ? thin(1, 0) : thin(0, 1)), translation({0, 0, -0.02F * static_cast<float>(i)}) * scaling({3, 3, 3}));
    }
    const Shot whole = stage.shoot(pile);
    const float open = std::pow(0.97F, static_cast<float>(Sheets) / 2);
    const Pixel deepest = whole.at(64, 64);
    check(near(deepest[3], 1.0F - open * open, 1e-3F) && near(deepest[0] * deepest[3], 1.0F - open, 1e-3F),
          "a hundred sheets, the red half in front: " + text(deepest));
    // Too little memory for all of them: in bands, the same picture.
    stage.renderer->setFragmentBudget(1 << 20);
    const std::uint64_t repeats = stage.renderer->statistics().repeats;
    const Shot banded = stage.shoot(pile);
    float worst = 0.0F;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            for (std::size_t c = 0; c < 4; ++c) {
                worst = std::max(worst, std::abs(whole.at(x, y)[c] - banded.at(x, y)[c]));
            }
        }
    }
    check(worst < 1e-5F, QStringLiteral("in bands it is the same picture, off by %1").arg(worst));
    stage.renderer->setFragmentBudget(0);
    check(stage.renderer->statistics().repeats - repeats <= 3, "and is not tried over and over");
    // A full GPU: the lists are in the memory it shares with the CPU, which changes nothing.
    stage.renderer->setFragmentBudget(1 << 21); // so that they are made anew
    stage.renderer->setFieldsShared(true);
    const Shot spilled = stage.shoot(pile);
    worst = 0.0F;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            for (std::size_t c = 0; c < 4; ++c) {
                worst = std::max(worst, std::abs(whole.at(x, y)[c] - spilled.at(x, y)[c]));
            }
        }
    }
    check(worst < 1e-5F, QStringLiteral("a full GPU makes the same picture, off by %1").arg(worst));
    stage.renderer->setFieldsShared(false);
    stage.renderer->setFragmentBudget(0);

    // A depth map bends the card: half of it 1 m to the viewer.
    const std::int32_t relief = stage.picture(64, 64, [](float u, float) {
        const float d = u < 0.5F ? 1.0F : 0.0F;
        return Pixel{d, d, d, 1.0F};
    }, true);
    SceneCard bent = card(unlit(1, 1, 1));
    bent.columns = bent.rows = 64;
    bent.depthTexture = relief;
    bent.displacement = 1.0F;
    Scene3D displaced;
    displaced.addCard("bent", bent, scaling({3, 3, 1}));
    const Shot shot = stage.shoot(displaced, dark(), {}, sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Depth));
    check(near(shot.at(40, 64, SceneLayer::Depth)[0], 4.0F, 1e-3F) && near(shot.at(88, 64, SceneLayer::Depth)[0], 5.0F, 1e-3F),
          QStringLiteral("a depth map moves the card: %1 m, %2 m").arg(shot.at(40, 64, SceneLayer::Depth)[0]).arg(shot.at(88, 64, SceneLayer::Depth)[0]));
}

// A crowd of lights is found by clusters: the same as a few at a time, added up.
void testManyLights(Stage& stage) {
    SurfaceMaterial white;
    white.roughness = 0.6F;
    constexpr int Lights = 400;
    const auto lit = [&](int from, int to) {
        Scene3D scene;
        scene.addMesh("wall", quad(), white, scaling({8, 8, 1}));
        scene.addMesh("ball", MeshPrimitives::sphere(), white, translation({0.4F, 0.2F, 1.0F}));
        for (int i = from; i < to; ++i) {
            SceneLight light;
            light.kind = i % 3 == 0 ? LightKind::Spot : LightKind::Point;
            light.intensity = 0.01F;
            const float at = static_cast<float>(i);
            scene.addLight("l" + std::to_string(i), light, translation({3.0F * std::sin(at * 1.7F), 3.0F * std::sin(at * 2.9F), 0.4F + 0.3F * std::sin(at)}));
        }
        return stage.shoot(scene);
    };
    std::vector<float> sum(static_cast<std::size_t>(Size * Size), 0.0F);
    const auto each = [&](const Shot& shot, const auto& visit) {
        for (int y = 0; y < Size; ++y) {
            for (int x = 0; x < Size; ++x) {
                visit(static_cast<std::size_t>(y * Size + x), shot.at(x, y)[0]);
            }
        }
    };
    for (int i = 0; i < Lights; i += 25) {
        each(lit(i, i + 25), [&](std::size_t at, float value) { sum[at] += value; });
    }
    double off = 0.0;
    double all = 0.0;
    float worst = 0.0F;
    each(lit(0, Lights), [&](std::size_t at, float value) {
        off += std::abs(value - sum[at]);
        all += sum[at];
        worst = std::max(worst, std::abs(value - sum[at]) / std::max(sum[at], 0.1F));
    });
    std::printf("%d lights: off by %.3f %% on average, %.2f %% at most\n", Lights, 100.0 * off / all, 100.0 * worst);
    check(all > 100.0 && off / all < 0.02 && worst < 0.05F, "a crowd of lights");

    // A street of a thousand lamps in HD.
    Scene3D street;
    street.addMesh("ground", quad(), white, translation({0, -1, -100}) * axisRotation(0, -90) * scaling({40, 220, 1}));
    for (int i = 0; i < 1000; ++i) {
        SceneLight lamp;
        lamp.kind = LightKind::Point;
        lamp.intensity = 0.02F;
        street.addLight("l" + std::to_string(i), lamp, translation({static_cast<float>(i % 10) * 4.0F - 18.0F, -0.4F, -2.0F * static_cast<float>(i / 10)}));
    }
    SceneFrameData data;
    QElapsedTimer timer;
    timer.start();
    buildFrameData(street, evaluateWorld(street), dark(), CameraOptics{}, 1920, 1080, &data);
    const double lists = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    SceneRenderJob job{data};
    job.layers = sceneLayerBit(SceneLayer::Picture);
    SceneLayerImages images;
    QString error;
    constexpr int Frames = 10;
    for (int frame = 0; frame <= Frames; ++frame) {
        require(stage.renderer->renderToDevice(job, &images, &error), error);
        if (frame == 0 || frame == Frames) {
            images[0]->readback(&error);
            if (frame == 0) {
                timer.start();
            }
        }
    }
    std::printf("1920 x 1080, 1000 lamps: %.2f ms the lists, %.2f ms the picture\n", lists, static_cast<double>(timer.nsecsElapsed()) / 1e6 / Frames);
}

void testMotionBlur(Stage& stage) {
    // Half of a rotation is half of the angle, before and after it as well.
    const Mat4 from = translation({1, 0, 0}) * axisRotation(1, 20) * scaling({2, 3, -1});
    const Mat4 to = translation({3, 0, 0}) * axisRotation(1, 120) * scaling({2, 3, -1});
    const auto distance = [](const Mat4& a, const Mat4& b) {
        float most = 0.0F;
        for (std::size_t i = 0; i < 16; ++i) {
            most = std::max(most, std::abs(a.m[i] - b.m[i]));
        }
        return most;
    };
    check(distance(SceneMotion::between(from, to, 1.0F), to) < 1e-5F && distance(SceneMotion::between(from, to, 0.0F), from) == 0.0F, "a way begins and ends where it should");
    check(distance(SceneMotion::between(from, to, 0.5F), translation({2, 0, 0}) * axisRotation(1, 70) * scaling({2, 3, -1})) < 1e-5F, "half way is half of the turn");
    check(distance(SceneMotion::between(from, to, -0.5F), translation({0, 0, 0}) * axisRotation(1, -30) * scaling({2, 3, -1})) < 1e-5F, "and it came from where it goes on");
    check(distance(SceneMotion::between(Mat4::identity(), axisRotation(2, 180), 0.5F) * axisRotation(2, 0), axisRotation(2, 90)) < 1e-4F ||
              distance(SceneMotion::between(Mat4::identity(), axisRotation(2, 180), 0.5F), axisRotation(2, -90)) < 1e-4F, "half a turn");

    // A card that moves 20 pixels a frame: with the shutter open for all of it, its edges
    // are ramps of 20 pixels.
    const auto sceneAt = [](float x, float opacity) {
        SurfaceMaterial white = unlit(4, 4, 4);
        white.alpha = opacity < 1.0F ? SurfaceAlpha::Blend : SurfaceAlpha::Opaque;
        white.opacity = opacity;
        Scene3D scene;
        scene.addMesh("back", quad(), unlit(0, 0, 1), translation({0, 0, -0.5F}) * scaling({20, 20, 1}));
        scene.addMesh("card", quad(), white, translation({x, 0, 0}) * scaling({2, 2, 1}));
        return scene;
    };
    Render3DOptions options = dark();
    const Shot still = stage.shoot(sceneAt(0, 1));
    const float metre = static_cast<float>(still.pixelOf({1, 0, 0}).x() - still.pixelOf({0, 0, 0}).x());
    options.shutterAngle = 360.0F;
    options.shutterPhase = -180.0F;
    options.motionSamples = 64;
    for (const float opacity : {1.0F, 0.5F}) {
        const Scene3D now = sceneAt(0, opacity);
        const Scene3D next = sceneAt(20.0F / metre, opacity);
        SceneMoments moments;
        moments.next = &next;
        options.motionBlur = Render3DOptions::MotionBlur::Samples;
        const Shot blurred = stage.shoot(now, options, moments);
        const auto edge = static_cast<float>(still.pixelOf({1, 0, 0}).x());
        float worst = 0.0F;
        for (int x = Size / 2; x < Size; ++x) {
            const float there = std::clamp((edge + 10.0F - (static_cast<float>(x) + 0.5F)) / 20.0F, 0.0F, 1.0F) * opacity;
            worst = std::max(worst, std::abs(blurred.at(x, Size / 2)[0] - 4.0F * there));
        }
        check(worst < 0.1F, QStringLiteral("opacity %1: the edge is a ramp, off by %2 of 4").arg(opacity).arg(worst));
        check(near(blurred.at(Size / 2, Size / 2)[3], 1.0F, 1e-5F), "and nothing gets lost");

        options.motionBlur = Render3DOptions::MotionBlur::Velocity;
        const Shot fast = stage.shoot(now, options, moments);
        double off = 0.0;
        for (int x = 0; x < Size; ++x) {
            off += std::abs(fast.at(x, Size / 2)[0] - blurred.at(x, Size / 2)[0]);
        }
        check(off / Size < 0.05, QStringLiteral("smeared it looks much the same: %1 of 4 off on average").arg(off / Size));
        check(near(fast.at(Size / 2, 4), blurred.at(Size / 2, 4), 0.02F), "and what stands still stays");
    }
}

void testProjection(Stage& stage) {
    // The picture of a camera on the scene it saw is that picture.
    const std::int32_t plate = stage.picture(Size, Size, [](float u, float v) { return Pixel{u, v, 0.5F, 1.0F}; });
    const auto scene = [&](bool frontOnly, bool occlusion, const Mat4& camera, const Mat4& projectorWorld) {
        SurfaceMaterial projected = unlit(0, 0, 0);
        projected.texture(TextureSlot::BaseColor) = plate;
        projected.projection.projector = 0;
        projected.projection.frontOnly = frontOnly;
        projected.projection.occlusion = occlusion;
        Scene3D s;
        SceneProjector projector;
        projector.world = projectorWorld;
        projector.aspect = 1.0F;
        s.projectors.push_back(projector);
        s.addMesh("cube", MeshPrimitives::cube(), projected, scaling({1.4F, 1.4F, 1.4F}));
        s.addMesh("wall", quad(), projected, translation({0, 0, -2}) * scaling({12, 12, 1}));
        s.activeCamera = s.addCamera("camera", CameraOptics{}, camera);
        return s;
    };
    const Mat4 front = translation({0, 0, 5});
    const Shot same = stage.shoot(scene(false, false, front, front));
    float worst = 0;
    for (int y = 4; y < Size - 4; y += 5) {
        for (int x = 4; x < Size - 4; x += 5) {
            const Pixel p = same.at(x, y);
            worst = std::max({worst, std::abs(p[0] - (static_cast<float>(x) + 0.5F) / Size), std::abs(p[1] - (static_cast<float>(y) + 0.5F) / Size)});
        }
    }
    check(worst < 4e-3F, QStringLiteral("seen through its projector the plate is unchanged on any geometry (worst %1)").arg(worst));
    // From the side: the wall behind the cube, which the projector cannot see.
    const Mat4 aside = axisRotation(1, 40) * translation({0, 0, 7});
    const Vec3 hidden{0.5F, 0, -2};
    const Vec3 seen{2.4F, 0, -2};
    const Shot open = stage.shoot(scene(false, false, aside, front));
    const Shot tested = stage.shoot(scene(false, true, aside, front));
    check(open.at(hidden)[2] > 0.4F && tested.at(hidden)[2] < 0.05F && tested.at(seen)[2] > 0.4F,
          QStringLiteral("occlusion: %1 without, %2 with, %3 beside it").arg(open.at(hidden)[2]).arg(tested.at(hidden)[2]).arg(tested.at(seen)[2]));
    // The back of the cube.
    const Mat4 behind = axisRotation(1, 180) * translation({0, 0, 1.6F});
    const Vec3 rear{0, 0, -0.7F};
    check(stage.shoot(scene(false, false, behind, front)).at(rear)[2] > 0.4F &&
              stage.shoot(scene(true, false, behind, front)).at(rear)[2] == 0.0F,
          "Project Front Only leaves out what faces away");

    // Locked at a frame the picture goes along with the object.
    Scene3D then;
    SurfaceMaterial locked = unlit(0, 0, 0);
    locked.texture(TextureSlot::BaseColor) = plate;
    locked.projection.projector = 0;
    locked.projection.locked = true;
    locked.projection.lockFrame = 3;
    SceneProjector projector;
    projector.world = front;
    projector.aspect = 1.0F;
    then.projectors.push_back(projector);
    then.addMesh("quad", quad(), locked, Mat4::identity());
    Scene3D now = then;
    now.local[0] = translation({1.0F, 0, 0});
    SceneMoments moments;
    moments.locks.push_back({3, &then});
    const Pixel before = stage.shoot(then, dark(), moments).at(Vec3{0.2F, 0.1F, 0});
    const Pixel after = stage.shoot(now, dark(), moments).at(Vec3{1.2F, 0.1F, 0});
    check(near(before, after, 0.01F), "a locked projection moves with the object: " + text(before) + " " + text(after));
    now.materials[0].projection.locked = false;
    check(!near(stage.shoot(now).at(Vec3{1.2F, 0.1F, 0}), before, 0.05F), "an open one stays with the projector");
}

void testUsdTime(Stage& stage) {
    SceneAssetCache assets;
    const auto recipeAt = [](double time) {
        SceneRecipeNode mesh;
        mesh.op = SceneOp::Mesh;
        mesh.values = defaultValues(sceneParameters(SceneOp::Mesh));
        mesh.values[SceneValues::MeshSource] = static_cast<float>(SceneValues::MeshSourceKind::File);
        mesh.values[SceneValues::MeshFileCamera] = 1.0F;
        mesh.text = (std::filesystem::path(FX_TEST_ASSET_DIR) / "Scene3D" / "animated.usda").string();
        mesh.time = time;
        SceneRecipe recipe;
        recipe.add(mesh);
        recipe.finalize();
        return recipe;
    };
    const auto evaluated = [&](double time) { return evaluateRecipe(recipeAt(time), assets, {}); };
    const auto xOf = [](const Scene3D& scene) {
        const std::int32_t row = scene.find("Mover");
        require(row >= 0, "the mover is in the scene");
        return transformPoint(evaluateWorld(scene)[static_cast<std::size_t>(row)], {}).x;
    };
    const auto widthOf = [](const Scene3D& scene) {
        const std::int32_t row = scene.find("Grower");
        require(row >= 0, "the grower is in the scene");
        const MeshData& mesh = *scene.meshes[static_cast<std::size_t>(scene.payload[static_cast<std::size_t>(row)])];
        return mesh.boundsMax.x - mesh.boundsMin.x;
    };
    for (const double time : {0.0, 2.5, 2.75, 10.0, 25.0}) {
        const SceneEvaluation evaluation = evaluated(time);
        require(evaluation.messages.empty(), QString::fromStdString(evaluation.messages.empty() ? "" : evaluation.messages.front()));
        const auto clamped = static_cast<float>(std::min(time, 10.0));
        check(near(xOf(*evaluation.scene), clamped, 1e-4F) && near(widthOf(*evaluation.scene), 1.0F + clamped * 0.2F, 1e-4F),
              QStringLiteral("time code %1: at %2 m, %3 m wide").arg(time).arg(xOf(*evaluation.scene)).arg(widthOf(*evaluation.scene)));
        require(evaluation.scene->activeCamera >= 0, "the camera of the file films");
        const std::int32_t payload = evaluation.scene->payload[static_cast<std::size_t>(evaluation.scene->activeCamera)];
        check(near(evaluation.scene->cameras[static_cast<std::size_t>(payload)].focalLengthMm, 20.0F + 2.0F * clamped, 1e-3F), "its zoom");
    }
    check(assets.importCount() == 1, "one import for all times");
    check(recipeAt(1).hash == recipeAt(2).hash && recipeAt(1).moment != recipeAt(2).moment,
          "the time is not in the hash of the recipe but in its moment");
    check(evaluated(1).assetVersion != evaluated(2).assetVersion && evaluated(10).assetVersion == evaluated(25).assetVersion,
          "times that show the same are the same");
    // Velocity from the file: position and vertices move.
    Scene3D now = *evaluated(0.0).scene;
    Scene3D later = *evaluated(0.5).scene;
    // Both from one camera that does not zoom.
    now.activeCamera = now.addCamera("fixed", CameraOptics{}, translation({0, 0, 5}));
    later.activeCamera = later.addCamera("fixed", CameraOptics{}, translation({0, 0, 5}));
    now.local[static_cast<std::size_t>(now.find("Grower"))] = translation({0, 1.2F, 0});
    later.local[static_cast<std::size_t>(later.find("Grower"))] = translation({0, 1.2F, 0});
    SceneMoments moments;
    moments.next = &later;
    const Shot shot = stage.shoot(now, dark(), moments, sceneLayerBit(SceneLayer::Velocity));
    const float metre = static_cast<float>(shot.pixelOf({1, 0, 0}).x() - shot.pixelOf({0, 0, 0}).x());
    check(near(shot.at(Vec3{0, 0, 0}, SceneLayer::Velocity)[0], 0.5F * metre, 0.02F), "half a time code moves the quad half a metre");
    const Pixel corner = shot.at(Vec3{0.45F, 1.2F, 0}, SceneLayer::Velocity);
    const double cornerX = (std::floor(shot.pixelOf({0.45F, 1.2F, 0}).x()) + 0.5 - shot.pixelOf({0, 1.2F, 0}).x()) / static_cast<double>(metre);
    check(near(corner[0], static_cast<float>(cornerX) * 0.1F * metre, 0.02F), QStringLiteral("deforming vertices have a velocity: %1").arg(corner[0]));
}

// From the graph to the layers: one render, a live picture on a card.
void testGraph(const std::shared_ptr<VulkanContext>& context) {
    SceneFrameSource source(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr),
                            VulkanContext::Queue::Graphics, context);
    SceneFrameSource::Settings settings;
    settings.renderSize = {Size, Size / 2};
    source.setSettings(settings);
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id))))].nodeId;
    };
    const int card = add("scene3d.card");
    const int render = add("scene3d.render");
    require(stack.connect(EffectStack::MediaIn, card) && stack.connect(card, render) && stack.connect(render, EffectStack::MediaOut), "graph");
    EffectContext context2d = fxtest::contextOf(settings.renderSize);
    context2d.clip = QStringLiteral("C:/shots/plate.mov");
    const EffectChain chain = stack.chain(context2d);
    require(chain.media().size() == 1 && chain.media()[0].isScene(), "one scene");
    const auto footage = [](QRgb colour) {
        QImage image(100, 50, QImage::Format_RGBA32FPx4);
        image.fill(QColor(colour));
        SceneFootage f;
        f.pictures = {{SceneMedia{VideoFrameDescriptor::fromImage(image), nullptr}}};
        return f;
    };
    const SceneFootage red = footage(qRgb(255, 0, 0));
    const auto shown = source.frame(chain.media()[0], red);
    require(shown != nullptr, source.lastError());
    const Pixel p = pixelAt(shown->deviceImage->readback(), Size / 2, Size / 4);
    check(p[0] > 0.9F && p[1] < 0.01F && p[3] > 0.99F, "a card shows the clip: " + text(p));
    check(source.frame(chain.media()[0], red) == shown && source.statistics().renders == 1 && source.statistics().pictures == 1,
          "the same frame costs nothing");
    source.frame(chain.media()[0], footage(qRgb(0, 255, 0)));
    check(source.statistics().renders == 2 && source.statistics().pictures == 2, "another frame of the clip is another picture");
    // The picture is 2 : 1: the card is twice as wide as high.
    const ScenePictures pictures = source.pictures(*chain.media()[0].scene, red);
    check(pictures.aspects.size() == 1 && near(pictures.aspects[0], 2.0F, 1e-6F), "the aspect of the clip");
    const auto missing = source.frame(chain.media()[0], SceneFootage{});
    check(missing && pixelAt(missing->deviceImage->readback(), Size / 2, Size / 4)[3] == 0.0F, "a picture that is not decoded yet is transparent");
    // A second layer of a render that is there adds only that layer.
    EffectMediaRequest depth = chain.media()[0];
    depth.sceneLayer = SceneLayer::Depth;
    depth.sceneLayers = sceneLayerBit(SceneLayer::Depth);
    const auto distances = source.frame(depth, red);
    require(distances != nullptr, source.lastError());
    check(source.frame(chain.media()[0], red) == shown, "the picture is still the one that was rendered");
}

void measure(Stage& stage) {
    Scene3D scene;
    SurfaceMaterial glass;
    glass.alpha = SurfaceAlpha::Blend;
    glass.opacity = 0.5F;
    for (int i = 0; i < 8; ++i) {
        const float x = static_cast<float>(i % 4) - 1.5F;
        scene.addMesh("ball" + std::to_string(i), MeshPrimitives::sphere(), i < 4 ? SurfaceMaterial{} : glass, translation({x, i < 4 ? -0.6F : 0.6F, 0}));
    }
    SceneLight sun;
    sun.shadow.enabled = true;
    scene.addLight("sun", sun, axisRotation(0, -50));
    QString error;
    const auto milliseconds = [&](unsigned layers) {
        SceneFrameData data;
        QElapsedTimer timer;
        constexpr int Frames = 20;
        for (int frame = 0; frame <= Frames; ++frame) {
            scene.local[0] = translation({-1.5F, -0.6F, 0.001F * static_cast<float>(frame)}); // the shadow is drawn again
            buildFrameData(scene, evaluateWorld(scene), Render3DOptions{}, CameraOptics{}, 1920, 1080, &data);
            SceneRenderJob job{data};
            job.layers = layers;
            SceneLayerImages images;
            require(stage.renderer->renderToDevice(job, &images, &error), error);
            if (frame == 0 || frame == Frames) {
                images[0]->readback(&error); // waits
                if (frame == 0) {
                    timer.start();
                }
            }
        }
        return static_cast<double>(timer.nsecsElapsed()) / 1e6 / Frames;
    };
    const double picture = milliseconds(sceneLayerBit(SceneLayer::Picture));
    const double all = milliseconds(AllLayers);
    // The same with everything on its way.
    Render3DOptions options;
    options.motionBlur = Render3DOptions::MotionBlur::Samples;
    Scene3D next = scene;
    next.transformRoots(translation({0.2F, 0, 0}));
    std::vector<SceneFrameData> blur(8);
    SceneFrameData data;
    SceneMoments moments;
    moments.next = &next;
    buildFrameData(scene, evaluateWorld(scene), options, CameraOptics{}, 1920, 1080, &data, moments);
    const SceneMotion::Shutter shutter = SceneMotion::shutterOf(options);
    const auto blurred = [&](bool samples) {
        QElapsedTimer timer;
        constexpr int Frames = 10;
        for (int frame = 0; frame <= Frames; ++frame) {
            for (std::size_t i = 0; samples && i < blur.size(); ++i) {
                moments.later = shutter.moment(static_cast<int>(i), static_cast<int>(blur.size()));
                const Scene3D there = SceneMotion::sceneAt(scene, next, moments.later);
                buildFrameData(there, evaluateWorld(there), options, CameraOptics{}, 1920, 1080, &blur[i], moments);
            }
            SceneRenderJob job{data};
            job.moments = samples ? &blur : nullptr;
            job.shutter = samples ? SceneMotion::Shutter{} : shutter;
            SceneLayerImages images;
            require(stage.renderer->renderToDevice(job, &images, &error), error);
            if (frame == 0 || frame == Frames) {
                images[0]->readback(&error);
                if (frame == 0) {
                    timer.start();
                }
            }
        }
        return static_cast<double>(timer.nsecsElapsed()) / 1e6 / Frames;
    };
    std::printf("motion blur: %.2f ms with 8 moments, %.2f ms along the velocity\n", blurred(true), blurred(false));
    // An environment with shadows, and a polished floor.
    SurfaceMaterial floor;
    floor.metallic = 1.0F;
    floor.roughness = 0.05F;
    scene.addMesh("floor", MeshPrimitives::plane(), floor, translation({0, -1.2F, 0}) * scaling({20, 1, 20}));
    SceneLight sky;
    sky.kind = LightKind::Environment;
    sky.color = {0.5F, 0.5F, 0.5F};
    scene.addLight("sky", sky, Mat4::identity());
    const auto lit = [&](bool shadows, bool reflects, float roughness) {
        scene.lights.back().shadow.enabled = shadows;
        scene.materials.back().roughness = roughness;
        Render3DOptions shown;
        shown.reflections = reflects ? Render3DOptions::Reflections::ScreenSpace : Render3DOptions::Reflections::Environment;
        SceneFrameData frame;
        buildFrameData(scene, evaluateWorld(scene), shown, CameraOptics{}, 1920, 1080, &frame);
        QElapsedTimer timer;
        constexpr int Frames = 20;
        for (int i = 0; i <= Frames; ++i) {
            frame.draws[0].model[12] += 0.001F; // the maps are drawn again
            SceneLayerImages images;
            require(stage.renderer->renderToDevice({frame}, &images, &error), error);
            if (i == 0 || i == Frames) {
                images[0]->readback(&error);
                if (i == 0) {
                    timer.start();
                }
            }
        }
        return static_cast<double>(timer.nsecsElapsed()) / 1e6 / Frames;
    };
    const double sky0 = lit(false, false, 0.05F);
    std::printf("environment light %.2f ms, with its shadows %.2f ms, with reflections of the picture %.2f ms (rough %.2f ms)\n", sky0, lit(true, false, 0.05F),
                lit(false, true, 0.05F), lit(false, true, 0.4F));
    std::printf("1920 x 1080, 8 spheres (4 see-through), PCSS sun: %.2f ms the picture, %.2f ms with all layers\n", picture, all);
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("scene3d_pbr_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    Stage stage(context);
    testReflection(stage);
    testTextures(stage);
    testAlphaAndCulling(stage);
    testShadows(stage);
    testEnvironment(stage);
    testEnvironmentShadows(stage);
    testScreenReflections(stage);
    testLayers(stage);
    testCards(stage);
    testManyLights(stage);
    testMotionBlur(stage);
    testProjection(stage);
    testUsdTime(stage);
    testGraph(context);
    measure(stage);
    return fxtest::finish("scene3d_pbr_tests");
}
