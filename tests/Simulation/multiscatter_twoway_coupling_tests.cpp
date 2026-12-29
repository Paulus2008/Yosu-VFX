// Light in smoke and what moves what. The rasteriser's approximation of light that turns
// many times, and the path tracer, which follows it, against numbers worked out by hand;
// particles before both; every path once with the ray queries of the GPU and once without.
// Rigid bodies in wind, blast and water: two_way_bodies.cpp. --light, --bodies: one half.

#include "SimulationStage.h"
#include "two_way_bodies.h"

#include "backend/RenderCore/PathTracing/PathTracer.h"

#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace simstage;

namespace {

constexpr float Pi = 3.14159265358979F;
constexpr int Wide = 96;

// Cells of density, temperature, fuel, flame.
std::shared_ptr<SimulationFrame> smokeOf(float density, float temperature, float flame, Vec3 speed = {}) {
    auto frame = std::make_shared<SimulationFrame>(*evenSmoke());
    VolumeFrame& volume = frame->volumes[0];
    const float cell[4] = {density, temperature, 0.0F, flame};
    const float flow[4] = {speed.x, speed.y, speed.z, 0.0F};
    for (std::size_t i = 0; i < volume.scalars.size(); ++i) {
        volume.scalars[i] = floatToHalf(cell[i % 4]);
        volume.velocity[i] = floatToHalf(flow[i % 4]);
    }
    return frame;
}
SimulationMoment smokeLook(float thickness, Vec3 color, float scattering) {
    SimulationMoment moment = volumeOf(0, 2.0F, thickness);
    float* look = moment.rows[0].values.data() + SolverValues::Look;
    look[VolumeLook::SmokeColor] = color.x;
    look[VolumeLook::SmokeColor + 1] = color.y;
    look[VolumeLook::SmokeColor + 2] = color.z;
    look[VolumeLook::Shadow] = look[VolumeLook::ObjectShadow] = look[VolumeLook::SkyShadow] = 1.0F;
    std::fill_n(look + VolumeLook::Absorption, 3, 1.0F);
    look[VolumeLook::Scattering] = scattering;
    return moment;
}
Pixel meanOf(const QImage& image, int x, int y, int radius) {
    Pixel sum;
    const float share = 1.0F / static_cast<float>((2 * radius + 1) * (2 * radius + 1));
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const Pixel p = pixelAt(image, x + dx, y + dy);
            sum.r += p.r * p.a * share;
            sum.g += p.g * p.a * share;
            sum.b += p.b * p.a * share;
            sum.a += p.a * share;
        }
    }
    return sum; // premultiplied
}
Pixel centre(const QImage& image, int radius = 3) { return meanOf(image, image.width() / 2, image.height() / 2, radius); }

struct Studio {
    Stage& stage;
    struct Way {
        const char* name;
        std::unique_ptr<PathTracer> tracer;
    };
    std::vector<Way> ways;
    std::uint64_t serial = 0;

    explicit Studio(Stage& of) : stage(of) {
        for (const bool byGpu : {true, false}) {
            ways.push_back({byGpu ? "ray queries" : "compute", std::make_unique<PathTracer>(stage.context, VulkanContext::Queue::Graphics, nullptr, byGpu)});
        }
        stage.options.ambient = 0.0F;
        stage.options.headlight = false;
    }
    // `later`: frames since the step, one moment each.
    std::vector<SceneFrameData> momentsOf(const Scene3D& scene, const std::vector<float>& later) const {
        std::vector<SceneFrameData> moments;
        for (const float each : later) {
            SceneMoments moment;
            moment.next = &scene;
            moment.later = each;
            buildFrameData(scene, evaluateWorld(scene), stage.options, CameraOptics{}, Wide, Wide, &moments.emplace_back(), moment);
        }
        return moments;
    }
    QImage trace(const Way& way, const Scene3D& scene, int samples, int bounces = 2, const std::vector<float>& later = {0.0F}, std::array<float, 4> background = {}) {
        PathTracer::Job job;
        job.path.moments = momentsOf(scene, later);
        QString error;
        SceneRenderJob shown{job.path.moments.front()};
        shown.simulations = &stage.source;
        shown.moments = &job.path.moments;
        job.path.matter = stage.renderer->matter(shown, &error);
        require(error.isEmpty(), error);
        job.path.background = background;
        job.path.paths.samples = samples;
        job.path.paths.bounces = bounces;
        job.path.paths.denoise = false;
        job.path.paths.clamp = 0.0F;
        job.path.precision = Render3DOptions::Precision::Float;
        job.identity = ++serial;
        const PathTracer::Result result = way.tracer->render(std::move(job));
        require(result.frame != nullptr, QStringLiteral("%1: %2").arg(QLatin1String(way.name), result.error));
        if (result.frame->deviceImage) {
            return result.frame->deviceImage->readback();
        }
        QImage image(result.frame->size, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < image.height(); ++y) {
            std::memcpy(image.scanLine(y), result.frame->externalPlanes[0] + static_cast<std::ptrdiff_t>(y) * result.frame->yStride, static_cast<std::size_t>(image.width()) * 16);
        }
        return image;
    }
    QImage raster(const Scene3D& scene, const std::vector<float>& later = {0.0F}) {
        const std::vector<SceneFrameData> moments = momentsOf(scene, later);
        SceneRenderJob job{moments.front()};
        job.precision = Render3DOptions::Precision::Float;
        job.simulations = &stage.source;
        job.moments = later.size() > 1 ? &moments : nullptr;
        QImage image;
        QString error;
        require(stage.renderer->render(job, SceneLayer::Picture, &image, &error), error);
        return image;
    }
    template <typename Look>
    void both(Look look) {
        for (const Way& way : ways) {
            look(way, QString::fromLatin1(way.name) + QStringLiteral(": "));
        }
    }
};
Scene3D sceneOf(SimulationMoment moment, std::uint64_t identity, bool volume, const Mat4& place = Mat4::identity()) {
    Scene3D scene;
    scene.addSimulation("s", {recipeOf(std::move(moment), 1, identity), !volume, volume}, place);
    return scene;
}
SceneLight sunOf(float intensity) {
    SceneLight sun;
    sun.kind = LightKind::Directional;
    sun.intensity = intensity;
    sun.shadow.enabled = true;
    sun.shadow.softness = 0.0F;
    return sun;
}
bool about(float value, float wanted, float share) { return std::abs(value - wanted) <= share * std::max(std::abs(wanted), 1e-3F); }

// How much smoke hides, what fire sends, and light that turns without end.
void testPathsInSmoke(Studio& studio) {
    Stage& stage = studio.stage;
    stage.source.laid = smokeOf(1.0F, 1.0F, 0.0F);
    const float through = std::exp(-2.0F);
    studio.both([&](const Studio::Way& way, const QString& name) {
        const Scene3D black = sceneOf(smokeLook(1.0F, {0, 0, 0}, 0.0F), 101, true);
        const Pixel seen = centre(studio.trace(way, black, 256));
        check(about(seen.a, 1.0F - through, 0.01F), name + QStringLiteral("two metres of smoke cover %1, seen %2").arg(1.0F - through).arg(seen.a));
        check(seen.r < 1e-5F, name + "black smoke has no colour " + seen.text());
        const Pixel scaled = centre(studio.trace(way, sceneOf(smokeLook(1.0F, {0, 0, 0}, 0.0F), 102, true, scaling({1.4F, 1.4F, 1.4F})), 256));
        check(about(scaled.a, 1.0F - through, 0.01F), name + "scaled up it is as thick as before " + scaled.text());
        Scene3D wall = black;
        wall.addMesh("wall", MeshPrimitives::plane(), unlit(0, 1, 0), facing(0.0F));
        const Pixel half = centre(studio.trace(way, wall, 256));
        check(about(half.g, std::exp(-1.0F), 0.02F) && about(half.a, 1.0F, 1e-3F), name + "a wall in it is behind one metre of it " + half.text());
    });

    // Light from everywhere, and smoke that keeps none of it: nothing is to be seen.
    stage.options.ambient = 1.0F;
    studio.both([&](const Studio::Way& way, const QString& name) {
        const Pixel white = centre(studio.trace(way, sceneOf(smokeLook(6.0F, {1, 1, 1}, 1.0F), 103, true), 256));
        check(about(white.r, white.a, 0.02F) && about(white.g, white.a, 0.02F), name + "in even light white smoke is as bright as that " + white.text());
        const Pixel grey = centre(studio.trace(way, sceneOf(smokeLook(6.0F, {1, 0.5F, 0.25F}, 0.0F), 104, true), 256));
        check(about(grey.g, 0.5F * grey.r, 0.01F) && about(grey.b, 0.25F * grey.r, 0.01F) && grey.r < white.r, name + "of which it lets back its own colour " + grey.text());
    });
    stage.options.ambient = 0.0F;

    // Fire without smoke: two metres of it, and nothing hidden.
    stage.source.laid = smokeOf(0.0F, 1.0F, 1.0F);
    SimulationMoment burning = smokeLook(1.0F, {0, 0, 0}, 0.0F);
    burning.rows[0].values[SolverValues::Look + VolumeLook::Fire] = 0.75F;
    burning.rows[0].values[SolverValues::Look + VolumeLook::FireTemperature] = 6500.0F;
    const Scene3D fire = sceneOf(burning, 105, true);
    studio.both([&](const Studio::Way& way, const QString& name) {
        const Pixel seen = centre(studio.trace(way, fire, 64, 2, {0.0F}, {0, 0, 0, 1}));
        const float brightest = std::max({seen.r, seen.g, seen.b});
        check(about(brightest, 1.5F, 0.02F), name + QStringLiteral("two metres of fire of 0.75 a metre send 1.5: %1").arg(brightest));
        // Over nothing it hides next to nothing, and is there all the same: laid over a picture it adds its light.
        const Pixel alone = centre(studio.trace(way, fire, 64));
        check(about(std::max({alone.r, alone.g, alone.b}), 1.5F, 0.02F), name + QStringLiteral("fire that covers nothing is kept in straight alpha: %1").arg(alone.text()));
        check(alone.a > 0.0F && alone.a < 0.01F, name + QStringLiteral("and covers next to nothing: %1").arg(alone.a));
        SimulationMoment glowing = burning; // half as hot, and as bright as its heat to the third power
        glowing.rows[0].values[SolverValues::Look + VolumeLook::HeatLight] = 3.0F;
        stage.source.laid = smokeOf(0.0F, 0.5F, 1.0F);
        const Pixel dim = centre(studio.trace(way, sceneOf(glowing, 106, true), 64, 2, {0.0F}, {0, 0, 0, 1}));
        stage.source.laid = smokeOf(0.0F, 1.0F, 1.0F);
        check(about(std::max({dim.r, dim.g, dim.b}), 1.5F / 8.0F, 0.01F), name + QStringLiteral("half as hot it is an eighth as bright: %1").arg(dim.r));
        Scene3D room = fire; // a wall that is lit by nothing else
        SurfaceMaterial matt;
        matt.culling = CullingMode::DoubleSided;
        room.addMesh("wall", MeshPrimitives::plane(), matt, facing(-1.5F, 20.0F));
        const Pixel beside = meanOf(studio.trace(way, room, 128), 6, Wide / 2, 3);
        check(beside.r > 0.02F, name + "it lights what stands round it " + beside.text());
    });
}

// Light once turned, as worked out; shadows on others; and thick smoke from both renderers.
void testLitSmoke(Studio& studio) {
    Stage& stage = studio.stage;
    stage.source.laid = smokeOf(1.0F, 0.0F, 0.0F);
    // The sun from above: over a point on the axis there is a metre of smoke. Isotropic,
    // of what arrives (pi, for a white wall to be 1) a share 1 / 4 pi goes to the eye.
    const float thickness = 0.8F;
    const float once = 0.25F * std::exp(-thickness) * (1.0F - std::exp(-2.0F * thickness));
    Scene3D scene = sceneOf(smokeLook(thickness, {1, 1, 1}, 0.0F), 111, true);
    scene.addLight("sun", sunOf(1.0F), axisRotation(0, -90.0F));
    studio.both([&](const Studio::Way& way, const QString& name) {
        const Pixel lit = centre(studio.trace(way, scene, 1024), 2);
        check(about(lit.r, once, 0.03F), name + QStringLiteral("light that turned once: %1, worked out %2").arg(lit.r).arg(once));
    });

    // How much of a wall behind it is still lit.
    SurfaceMaterial matt;
    matt.culling = CullingMode::DoubleSided;
    Scene3D shaded = sceneOf(smokeLook(1.0F, {0, 0, 0}, 0.0F), 112, true, translation({0, 2.5F, 0}) * axisRotation(0, 45.0F));
    shaded.addMesh("wall", MeshPrimitives::plane(), matt, facing(-2.5F, 12.0F));
    shaded.addLight("sun", sunOf(1.0F), axisRotation(0, -45.0F));
    Scene3D open;
    open.addMesh("wall", MeshPrimitives::plane(), matt, facing(-2.5F, 12.0F));
    open.addLight("sun", sunOf(1.0F), axisRotation(0, -45.0F));
    const float wanted = std::exp(-2.0F);
    const float drawn = centre(studio.raster(shaded), 1).r / centre(studio.raster(open), 1).r;
    studio.both([&](const Studio::Way& way, const QString& name) {
        const float left = centre(studio.trace(way, shaded, 1024), 1).r / centre(studio.trace(way, open, 64), 1).r;
        check(about(left, wanted, 0.06F), name + QStringLiteral("its shadow leaves %1 of the light, worked out %2, rasterised %3").arg(left).arg(wanted).arg(drawn));
    });
    check(about(drawn, wanted, 0.06F), QStringLiteral("rasterised its shadow leaves %1, worked out %2").arg(drawn).arg(wanted));

    // Smoke before the sun is no lump of soot: with light that goes on, both see it glow.
    const auto brightness = [&](float scattering, std::uint64_t identity, const Studio::Way* way) {
        SimulationMoment thick = smokeLook(8.0F, {1, 1, 1}, scattering);
        thick.rows[0].values[SolverValues::Look + VolumeLook::Forward] = 0.6F;
        Scene3D cloud = sceneOf(thick, identity, true);
        cloud.addLight("sun", sunOf(1.0F), axisRotation(0, -120.0F)); // from above, behind it
        return centre(way ? studio.trace(*way, cloud, 256) : studio.raster(cloud), 6).r;
    };
    const float soot = brightness(0.0F, 113, nullptr);
    const float cinema = brightness(0.95F, 114, nullptr);
    std::printf("  thick smoke before the sun: rasterised %.4f, with light that goes on %.4f\n", static_cast<double>(soot), static_cast<double>(cinema));
    check(cinema > 4.0F * std::max(soot, 1e-4F) && cinema > 0.02F, "light that turned many times comes through thick smoke");
    studio.both([&](const Studio::Way& way, const QString& name) {
        const float dark = brightness(0.0F, 113, &way);
        const float bright = brightness(0.95F, 114, &way);
        std::printf("  %s: %.4f and %.4f\n", way.name, static_cast<double>(dark), static_cast<double>(bright));
        check(bright > 4.0F * std::max(dark, 1e-4F), name + "the same by paths");
    });
}

// The two lobes, and the sky, in the approximation of the rasteriser.
void testRasterLook(Studio& studio) {
    Stage& stage = studio.stage;
    stage.source.laid = smokeOf(1.0F, 0.0F, 0.0F);
    const auto lit = [&](float forward, float backward, float share, float angle, std::uint64_t identity) {
        SimulationMoment moment = smokeLook(0.2F, {1, 1, 1}, 0.0F);
        float* look = moment.rows[0].values.data() + SolverValues::Look;
        look[VolumeLook::Forward] = forward;
        look[VolumeLook::Backward] = backward;
        look[VolumeLook::BackShare] = share;
        Scene3D scene = sceneOf(moment, identity, true);
        scene.addLight("sun", sunOf(1.0F), axisRotation(0, angle));
        return centre(studio.raster(scene), 1).r;
    };
    // 180: towards the camera, 0: from behind it.
    const float even = lit(0.0F, 0.0F, 0.0F, 180.0F, 121);
    const float ahead = lit(0.6F, 0.0F, 0.0F, 180.0F, 122);
    const float back = lit(0.6F, 0.6F, 1.0F, 0.0F, 123);
    const float lobe = (1.0F - 0.36F) / std::pow(1.0F - 0.6F, 3.0F);
    check(about(ahead / even, lobe, 0.02F), QStringLiteral("before the light it is %1 times as bright, worked out %2").arg(ahead / even).arg(lobe));
    check(about(back / even, lobe, 0.03F), QStringLiteral("and the lobe back does the same behind it: %1").arg(back / even));
}

// Particles: the same picture as rasterised, then what only paths know.
void testPathsInCrowds(Studio& studio) {
    Stage& stage = studio.stage;
    const auto shown = [&](ParticleLookKind kind, float opacity, std::uint64_t identity) {
        Scene3D scene = sceneOf(particlesOf(emitter(kind, 1.0F, opacity, {1, 0.5F, 0.25F})), identity, false);
        scene.addMesh("wall", MeshPrimitives::plane(), unlit(0, 0, 1), facing(-2.0F, 12.0F));
        return scene;
    };
    stage.source.laid = standing({{0.0F, 0.0F, -1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 0.0F}});
    studio.both([&](const Studio::Way& way, const QString& name) {
        for (const ParticleLookKind kind : {ParticleLookKind::Soft, ParticleLookKind::Glow}) {
            const Scene3D scene = shown(kind, 0.5F, 131 + static_cast<std::uint64_t>(kind));
            const QImage paths = studio.trace(way, scene, 1024);
            const QImage raster = studio.raster(scene);
            for (const int x : {0, 6, 10}) {
                const Pixel a = meanOf(paths, Wide / 2 + x, Wide / 2, 1);
                const Pixel b = meanOf(raster, Wide / 2 + x, Wide / 2, 1);
                check(near(a.r, b.r, 0.02F) && near(a.g, b.g, 0.02F) && near(a.b, b.b, 0.02F), name + "discs over each other " + a.text() + " rasterised " + b.text());
            }
        }
        // Drawn out, and turned.
        SimulationRow longer = emitter(ParticleLookKind::Soft, 0.6F, 1.0F, {1, 1, 1});
        longer.values[EmitterValues::Look + ParticleLook::Elongation] = 3.0F;
        const Scene3D turned = sceneOf(particlesOf(longer), 135, false);
        const QImage a = studio.trace(way, turned, 256);
        const QImage b = studio.raster(turned);
        double off = 0.0;
        double all = 0.0;
        for (int y = 0; y < Wide; ++y) {
            for (int x = 0; x < Wide; ++x) {
                off += std::abs(static_cast<double>(pixelAt(a, x, y).a - pixelAt(b, x, y).a));
                all += static_cast<double>(pixelAt(b, x, y).a);
            }
        }
        check(all > 10.0 && off < 0.08 * all, name + QStringLiteral("long ones lie as they are rasterised: off by %1 %").arg(100.0 * off / all));
    });

    // Balls: where they are, lit, with a shadow, and seen in a mirror.
    stage.source.laid = standing({{0.0F, 0.0F, 0.0F}});
    Scene3D ball = sceneOf(particlesOf(emitter(ParticleLookKind::Solid, 1.0F, 1.0F, {0.8F, 0.4F, 0.2F})), 141, false);
    ball.addLight("sun", sunOf(1.0F), Mat4::identity());
    studio.both([&](const Studio::Way& way, const QString& name) {
        const QImage paths = studio.trace(way, ball, 256, 0);
        const QImage raster = studio.raster(ball);
        const Pixel a = centre(paths, 1);
        const Pixel b = centre(raster, 1);
        check(near(a.r, b.r, 0.02F) && near(a.g, b.g, 0.02F) && about(a.a, 1.0F, 1e-3F), name + "a ball " + a.text() + " rasterised " + b.text());
        double off = 0.0;
        double all = 0.0;
        for (int y = 0; y < Wide; ++y) {
            for (int x = 0; x < Wide; ++x) {
                off += std::abs(static_cast<double>(pixelAt(paths, x, y).a - pixelAt(raster, x, y).a));
                all += static_cast<double>(pixelAt(raster, x, y).a);
            }
        }
        check(off < 0.02 * all, name + QStringLiteral("its outline: off by %1 %").arg(100.0 * off / all));
        Scene3D mirror = sceneOf(particlesOf(emitter(ParticleLookKind::Solid, 1.0F, 1.0F, {1, 0, 0})), 142, false, translation({0, 0, 7.0F})); // behind the camera
        SurfaceMaterial metal;
        metal.metallic = 1.0F;
        metal.roughness = 0.05F;
        metal.culling = CullingMode::DoubleSided;
        mirror.addMesh("mirror", MeshPrimitives::plane(), metal, facing(0.0F, 12.0F));
        SceneLight through = sunOf(1.0F); // the mirror
        through.shadow.enabled = false;
        mirror.addLight("sun", through, axisRotation(1, 180.0F));
        const Pixel seen = centre(studio.trace(way, mirror, 256), 1);
        check(seen.r > 0.05F && seen.r > 5.0F * seen.g, name + "a mirror shows one behind the camera " + seen.text());
    });

    // Many of them: the same as rasterised, and how long it takes.
    std::uint32_t state = 7;
    const auto next = [&state] {
        state = state * 1664525U + 1013904223U;
        return static_cast<float>(state >> 8U) / 16777216.0F;
    };
    std::vector<Vec3> many(300000);
    for (Vec3& p : many) {
        p = {next() * 3.0F - 1.5F, next() * 3.0F - 1.5F, next() * 3.0F - 1.5F};
    }
    stage.source.laid = standing(many);
    const Scene3D dust = sceneOf(particlesOf(emitter(ParticleLookKind::Solid, 0.01F, 1.0F, {0.5F, 0.5F, 0.5F})), 143, false);
    const Pixel drawn = centre(studio.raster(dust), 20);
    studio.both([&](const Studio::Way& way, const QString& name) {
        const Pixel seen = centre(studio.trace(way, dust, 64), 20);
        check(near(seen.a, drawn.a, 0.03F), name + "of 300 000 grains as much is seen " + seen.text() + " rasterised " + drawn.text());
        std::printf("  %s: 300 000 grains, %d x %d, 64 samples: %.0f ms\n", way.name, Wide, Wide, way.tracer->statistics().milliseconds);
    });
}

// While the shutter is open both move on.
void testMotion(Studio& studio) {
    Stage& stage = studio.stage;
    const std::vector<float> later{0.0F, 0.25F, 0.5F, 0.75F};
    const auto same = [&](const Studio::Way& way, const Scene3D& scene, const QString& what) {
        const QImage paths = studio.trace(way, scene, 512, 2, later);
        const QImage raster = studio.raster(scene, later);
        double off = 0.0;
        double all = 0.0;
        double moved = 0.0;
        const QImage still = studio.raster(scene);
        for (int y = 4; y + 4 < Wide; y += 8) {
            for (int x = 4; x + 4 < Wide; x += 8) {
                const double b = static_cast<double>(meanOf(raster, x, y, 3).a);
                off += std::abs(static_cast<double>(meanOf(paths, x, y, 3).a) - b);
                moved += std::abs(static_cast<double>(meanOf(still, x, y, 3).a) - b);
                all += b;
            }
        }
        check(moved > 0.1 * all && off < 0.03 * all, what + QStringLiteral(": off by %1 %, moved %2 %").arg(100.0 * off / all).arg(100.0 * moved / all));
    };
    auto flying = std::make_shared<SimulationFrame>();
    flying->step = 1;
    flying->add({{-0.7F, 0.0F, 0.0F, 40.0F, 0.0F, 0.0F, 1.0F, 100.0F}}, 4);
    stage.source.laid = flying;
    studio.both([&](const Studio::Way& way, const QString& name) {
        same(way, sceneOf(particlesOf(emitter(ParticleLookKind::Solid, 0.6F, 1.0F, {1, 1, 1})), 151, false), name + "a ball that flies past");
    });
    stage.source.laid = smokeOf(1.0F, 0.0F, 0.0F, {20.0F, 0.0F, 0.0F});
    studio.both([&](const Studio::Way& way, const QString& name) { same(way, sceneOf(smokeLook(3.0F, {0, 0, 0}, 0.0F), 152, true), name + "smoke in the wind"); });
}

// What is copied for paths does not change when the simulation goes on, nor hold it up.
void testMatterStays(Studio& studio) {
    Stage& stage = studio.stage;
    stage.source.laid = nullptr;
    const SimulationMoment plume = volumeOf(0, 2.0F, 3.0F);
    const auto at = [&](int step) {
        Scene3D scene;
        scene.addSimulation("s", {recipeOf(plume, step, 161), false, true}, Mat4::identity());
        return scene;
    };
    const std::vector<SceneFrameData> frame = studio.momentsOf(at(12), {0.0F});
    SceneRenderJob job{frame[0]};
    job.simulations = &stage.source;
    QString error;
    const auto early = stage.renderer->matter(job, &error);
    require(early && early->volumes.size() == 1, error);
    studio.raster(at(30));
    PathTracer::Job kept;
    kept.path.moments = frame;
    kept.path.matter = early;
    kept.path.paths.samples = 64;
    kept.path.paths.denoise = false;
    kept.path.precision = Render3DOptions::Precision::Float;
    kept.identity = ++studio.serial;
    const PathTracer::Result after = studio.ways[0].tracer->render(std::move(kept));
    require(after.frame && after.frame->deviceImage, after.error);
    const float was = centre(studio.trace(studio.ways[0], at(12), 64), 10).a;
    const float is = centre(after.frame->deviceImage->readback(), 10).a;
    const float now = centre(studio.trace(studio.ways[0], at(30), 64), 10).a;
    check(near(was, is, 1e-6F) && std::abs(now - was) > 1e-3F, QStringLiteral("step 12 stays step 12: %1 of %2, by now %3").arg(is).arg(was).arg(now));
}

// Fire and smoke that light a wall and a floor, particles before them, all of it moving: in
// however small steps the paths go through it, and whatever the GPU refuses, the same bits.
void testSmallSteps(Studio& studio) {
    Stage& stage = studio.stage;
    stage.source.laid = nullptr;
    SimulationMoment plume = volumeOf(0, 2.0F, 3.0F);
    plume.rows[0].values[SolverValues::Look + VolumeLook::Fire] = 4.0F;
    Scene3D scene;
    scene.addSimulation("pyro", {recipeOf(plume, 12, 171), false, true}, Mat4::identity());
    scene.addSimulation("sparks", {recipeOf(particlesOf(emitter(ParticleLookKind::Glow, 0.3F, 0.5F, {1, 0.5F, 0.25F})), 12, 172), true, false}, Mat4::identity());
    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0.1F, 0.1F, 0.2F), facing(-2.0F, 12.0F));
    scene.addLight("sun", sunOf(2.0F), axisRotation(0, -50.0F));
    for (const bool byGpu : {true, false}) {
        QImage whole;
        for (const auto& [milliseconds, refused] : {std::pair{1000.0, 0}, std::pair{0.0, 0}, std::pair{0.02, 0}, std::pair{1.0, 4}}) {
            Studio::Way way{byGpu ? "ray queries" : "compute", std::make_unique<PathTracer>(stage.context, VulkanContext::Queue::Graphics, nullptr, byGpu)};
            way.tracer->setSlices(milliseconds, refused);
            const QImage picture = studio.trace(way, scene, 32, 3, {0.0F, 0.4F});
            whole = whole.isNull() ? picture : whole;
            check(picture == whole, QStringLiteral("%1, steps of %2 ms: the same picture").arg(QLatin1String(way.name)).arg(milliseconds));
        }
        check(centre(whole, 10).a > 0.05F, "there is something to see");
    }
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    Stage stage;
    QString error;
    stage.context = VulkanContext::shared(&error);
    if (!stage.context) {
        std::printf("no Vulkan device, skipped: %s\n", qPrintable(error));
        return finish("multiscatter_twoway_coupling_tests");
    }
    stage.renderer = VulkanSceneRenderer::create(stage.context, &error);
    require(stage.renderer != nullptr, error);
    if (!app.arguments().contains(QStringLiteral("--light"))) {
        testTwoWayBodies(stage.context);
    }
    if (app.arguments().contains(QStringLiteral("--bodies"))) {
        return finish("multiscatter_twoway_coupling_tests");
    }
    Studio studio(stage);
    testPathsInSmoke(studio);
    testLitSmoke(studio);
    testRasterLook(studio);
    testPathsInCrowds(studio);
    testMotion(studio);
    testMatterStays(studio);
    testSmallSteps(studio);
    return finish("multiscatter_twoway_coupling_tests");
}
