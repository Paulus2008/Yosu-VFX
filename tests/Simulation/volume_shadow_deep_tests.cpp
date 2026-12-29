// Volumes among the rest of the scene, against numbers worked out by hand: the shadow of
// smoke on geometry (Beer-Lambert) for every kind of light, in colour, on diffuse and
// shiny surfaces and on particles; discs in smoke at their exact depth, between glass, in
// any order, against a reference that cuts the smoke at every disc; several volumes at
// once; the deep picture of the same; and how long it takes.

#include "SimulationStage.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <array>
#include <numeric>

using namespace simstage;

namespace {

struct Smoke {
    float thickness = 0.5F;
    Vec3 color{0.0F, 0.0F, 0.0F};
    float onObjects = 1.0F;
    Vec3 absorption{1.0F, 1.0F, 1.0F};
};
SimulationMoment smokeOf(const Smoke& smoke) {
    SimulationMoment moment = volumeOf(0, 2.0F, smoke.thickness);
    float* look = moment.rows[0].values.data() + SolverValues::Look;
    look[VolumeLook::ObjectShadow] = smoke.onObjects;
    const Vec3 vectors[2] = {smoke.color, smoke.absorption};
    for (int i = 0; i < 2; ++i) {
        float* at = look + (i == 0 ? VolumeLook::SmokeColor : VolumeLook::Absorption);
        at[0] = vectors[i].x;
        at[1] = vectors[i].y;
        at[2] = vectors[i].z;
    }
    return moment;
}
std::uint64_t nextIdentity() {
    static std::uint64_t identity = 1000;
    return ++identity;
}
void addSmoke(Scene3D& scene, const Smoke& smoke, const Mat4& world = Mat4::identity()) {
    scene.addSimulation("smoke", {recipeOf(smokeOf(smoke), 1, nextIdentity()), false, true}, world);
}

// A wall at z = -2 that is lit through smoke of 2 m around (0, 2, 0): from its middle the
// light is to be seen along (0, 1, 1), 2.828 m of the way in the smoke. The camera, at
// (0, 0, 5), looks past below it.
constexpr float Through = 2.8284271F;
const Mat4 Above = translation({0.0F, 2.0F, 0.0F});

Scene3D wallScene(const SurfaceMaterial& material) {
    Scene3D scene;
    scene.addMesh("wall", MeshPrimitives::plane(), material, facing(-2.0F, 8.0F));
    return scene;
}
SurfaceMaterial white(float metallic = 0.0F, float roughness = 0.8F) {
    SurfaceMaterial material;
    material.culling = CullingMode::DoubleSided;
    material.metallic = metallic;
    material.roughness = roughness;
    return material;
}
void addSun(Scene3D& scene, float intensity = 1.0F) {
    SceneLight light;
    light.kind = LightKind::Directional;
    light.intensity = intensity;
    scene.addLight("sun", light, axisRotation(0, -45.0F));
}
void addLamp(Scene3D& scene, const Vec3& at, LightKind kind = LightKind::Point, float intensity = 40.0F) {
    SceneLight light;
    light.kind = kind;
    light.intensity = intensity;
    light.coneAngle = 60.0F;
    scene.addLight("lamp", light, translation(at) * axisRotation(0, -45.0F));
}

void testShadows(Stage& stage) {
    stage.source.laid = evenSmoke();
    const auto compare = [&](const Scene3D& scene, const Smoke& smoke, const Mat4& world) {
        Scene3D shaded = scene;
        addSmoke(shaded, smoke, world);
        const Pixel open = middleOf(stage.shoot(scene));
        const Pixel shut = middleOf(stage.shoot(shaded));
        require(open.r > 0.01F, "the wall is lit " + open.text());
        return Vec3{shut.r / open.r, shut.g / open.g, shut.b / open.b};
    };
    const Smoke even;
    const float expected = std::exp(-even.thickness * Through);

    Scene3D sun = wallScene(white());
    addSun(sun);
    float got = compare(sun, even, Above).x;
    check(near(got, expected, 0.01F), QStringLiteral("the sun through smoke: %1 of %2").arg(got).arg(expected));

    Scene3D shiny = wallScene(white(1.0F, 0.4F));
    addSun(shiny);
    got = compare(shiny, even, Above).x;
    check(near(got, expected, 0.01F), QStringLiteral("the highlight of metal is dimmed by the same: %1 of %2").arg(got).arg(expected));

    for (const float thickness : {0.0F, 0.1F, 2.0F, 20.0F}) {
        got = compare(sun, {thickness}, Above).x;
        check(near(got, std::exp(-thickness * Through), 0.012F), QStringLiteral("thickness %1: %2 of %3").arg(thickness).arg(got).arg(std::exp(-thickness * Through)));
    }
    check(compare(sun, {2.0F, {}, 0.0F}, Above).x > 0.9999F, "Shadow on Objects 0: none");
    got = compare(sun, {0.5F, {}, 0.5F}, Above).x;
    check(near(got, std::exp(-0.25F * Through), 0.01F), QStringLiteral("and one half: %1").arg(got));
    const Vec3 tinted = compare(sun, {0.5F, {}, 1.0F, {0.2F, 1.0F, 2.0F}}, Above);
    check(near(tinted.x, std::exp(-0.1F * Through), 0.01F) && near(tinted.y, expected, 0.01F) && near(tinted.z, std::exp(-1.0F * Through), 0.01F),
          QStringLiteral("coloured: %1 %2 %3").arg(tinted.x).arg(tinted.y).arg(tinted.z));

    for (const LightKind kind : {LightKind::Point, LightKind::Spot}) {
        const QString name = kind == LightKind::Point ? QStringLiteral("lamp") : QStringLiteral("spot");
        Scene3D beyond = wallScene(white());
        addLamp(beyond, {0.0F, 4.0F, 2.0F}, kind);
        got = compare(beyond, even, Above).x;
        check(near(got, expected, 0.012F), QStringLiteral("a %1 behind it: %2 of %3").arg(name).arg(got).arg(expected));
        Scene3D within = wallScene(white());
        addLamp(within, {0.0F, 2.0F, 0.0F}, kind);
        got = compare(within, even, Above).x;
        check(near(got, std::sqrt(expected), 0.02F), QStringLiteral("a %1 in its middle: %2 of %3").arg(name).arg(got).arg(std::sqrt(expected)));
        Scene3D before = wallScene(white());
        addLamp(before, {0.0F, 0.8F, -1.2F}, kind);
        check(compare(before, even, Above).x > 0.9999F, QStringLiteral("a %1 on this side of it: no shadow").arg(name));
    }

    // Scaled and turned with its container.
    got = compare(sun, even, translation({0.0F, 2.0F, 0.0F}) * axisRotation(0, 45.0F) * scaling({0.5F, 0.5F, 0.5F})).x;
    check(near(got, std::exp(-even.thickness * 2.0F), 0.015F), QStringLiteral("half as large and turned: %1 of %2").arg(got).arg(std::exp(-even.thickness * 2.0F)));

    // A second volume behind the first one, along the light.
    Scene3D two = sun;
    addSmoke(two, even, Above);
    got = compare(two, even, translation({0.0F, 5.0F, 3.0F})).x;
    check(near(got, expected, 0.012F), QStringLiteral("two volumes in a row multiply: %1").arg(got));

    // Each light its own shadow, also beyond the four of a slab.
    Scene3D many = wallScene(white());
    for (int i = 0; i < 9; ++i) {
        addLamp(many, {static_cast<float>(i) - 4.0F, 0.0F, 3.0F}, LightKind::Point, 0.01F);
    }
    const float faint = middleOf(stage.shoot(many)).r;
    addSun(many);
    const float lit = middleOf(stage.shoot(many)).r - faint;
    addSmoke(many, even, Above);
    got = (middleOf(stage.shoot(many)).r - faint) / lit;
    check(near(got, expected, 0.012F), QStringLiteral("the tenth light: %1 of %2").arg(got).arg(expected));

    // On particles as on meshes.
    const auto grid = evenSmoke();
    const auto both = standing({{0.0F, 0.0F, -2.0F}});
    grid->systems = both->systems;
    grid->blocks = both->blocks;
    stage.source.laid = grid;
    Scene3D ball;
    ball.addSimulation("ball", {recipeOf(particlesOf(emitter(ParticleLookKind::Solid, 0.4F, 1.0F, {1, 1, 1})), 1, nextIdentity()), true, false}, Mat4::identity());
    addSun(ball);
    got = compare(ball, even, Above).x;
    const float shorter = std::exp(-even.thickness * 1.8F * std::sqrt(2.0F)); // from (0, 0, -1.8) on
    check(near(got, shorter, 0.012F), QStringLiteral("on a particle: %1 of %2").arg(got).arg(shorter));
}

struct Disc {
    float z;
    float alpha;
    Vec3 color;
    bool glow = false;
};
constexpr float EyeZ = 5.0F;

// What is seen along the axis: discs, panes and smoke from z = 1 to -1, cut at every one.
Pixel reference(std::vector<Disc> discs, float thickness, const Vec3& smoke) {
    std::stable_sort(discs.begin(), discs.end(), [](const Disc& a, const Disc& b) { return a.z > b.z; });
    Vec3 light;
    float open = 1.0F;
    float at = EyeZ;
    const auto march = [&](float to) {
        const float length = std::max(std::min(at, 1.0F) - std::max(to, -1.0F), 0.0F);
        const float passes = std::exp(-thickness * length);
        light = light + smoke * (open * (1.0F - passes));
        open *= passes;
        at = to;
    };
    for (const Disc& disc : discs) {
        march(disc.z);
        light = light + disc.color * (disc.alpha * open);
        open *= disc.glow ? 1.0F : 1.0F - disc.alpha;
    }
    march(-10.0F);
    return {light.x, light.y, light.z, 1.0F - open};
}
Pixel premultiplied(const Pixel& p) { return {p.r * p.a, p.g * p.a, p.b * p.a, p.a}; }
bool close(const Pixel& a, const Pixel& b, float tolerance) {
    return near(a.r, b.r, tolerance) && near(a.g, b.g, tolerance) && near(a.b, b.b, tolerance) && near(a.a, b.a, tolerance);
}

// One system for each disc: each with a colour of its own, laid down in the order given.
Scene3D discScene(Stage& stage, const std::vector<Disc>& discs, const std::vector<Disc>& panes, float thickness, const Vec3& smoke) {
    const auto frame = evenSmoke();
    SimulationMoment moment = smokeOf({thickness, smoke});
    for (const Disc& disc : discs) {
        const auto one = standing({{0.0F, 0.0F, disc.z}});
        frame->add(one->records(), 1);
        moment.systems.push_back({static_cast<std::int32_t>(moment.rows.size()), {}, {}});
        moment.rows.push_back(emitter(disc.glow ? ParticleLookKind::Glow : ParticleLookKind::Soft, 1.0F, disc.alpha, disc.color));
    }
    stage.source.laid = frame;
    Scene3D scene;
    for (const Disc& pane : panes) {
        scene.addMesh("pane", MeshPrimitives::plane(), unlit(pane.color.x, pane.color.y, pane.color.z, pane.alpha), facing(pane.z));
    }
    scene.addSimulation("s", {recipeOf(moment, 1, nextIdentity()), true, true}, Mat4::identity());
    return scene;
}

void testInSmoke(Stage& stage) {
    // One disc on its way through: it vanishes evenly, without a step at either side.
    float worst = 0.0F;
    float last = 1e9F;
    bool falls = true;
    for (int i = 0; i <= 60; ++i) {
        const Disc disc{1.5F - 0.05F * static_cast<float>(i) + 0.007F, 0.5F, {1.0F, 0.6F, 0.2F}};
        const Pixel seen = premultiplied(middleOf(stage.shoot(discScene(stage, {disc}, {}, 1.5F, {}))));
        const Pixel wanted = reference({disc}, 1.5F, {});
        worst = std::max({worst, std::abs(seen.r - wanted.r), std::abs(seen.b - wanted.b), std::abs(seen.a - wanted.a)});
        falls = falls && seen.r <= last + 1e-4F;
        last = seen.r;
    }
    check(worst < 6e-3F && falls, QStringLiteral("a disc going through black smoke is off by %1 at most, and never flickers").arg(worst));

    // The smoke lights itself: with nothing in the scene it is seen by a headlight.
    const Vec3 grey{0.5F, 0.6F, 0.7F};
    const Pixel alone = premultiplied(middleOf(stage.shoot(discScene(stage, {}, {}, 1.0F, grey))));
    check(close(alone, reference({}, 1.0F, grey), 6e-3F), "smoke with light of its own " + alone.text());

    std::uint32_t random = 7;
    const auto next = [&random] {
        random = random * 1664525U + 1013904223U;
        return static_cast<float>(random >> 8U) / 16777216.0F;
    };
    for (int round = 0; round < 6; ++round) {
        std::vector<Disc> discs;
        for (int i = 0; i < 12; ++i) {
            discs.push_back({next() * 3.0F - 1.5F, 0.05F + 0.4F * next(), {next(), next(), next() * 4.0F}, next() < 0.3F});
        }
        std::vector<Disc> panes;
        for (int i = 0; i < round % 4; ++i) {
            panes.push_back({next() * 2.4F - 1.2F, 0.3F, {next(), next(), next()}});
        }
        const float thickness = 0.4F + static_cast<float>(round) * 0.8F;
        const Pixel seen = premultiplied(middleOf(stage.shoot(discScene(stage, discs, panes, thickness, grey))));
        std::vector<Disc> all = discs;
        all.insert(all.end(), panes.begin(), panes.end());
        const Pixel wanted = reference(all, thickness, grey);
        check(close(seen, wanted, 1.5e-2F), QStringLiteral("12 discs and %1 panes in smoke: ").arg(panes.size()) + seen.text() + " of " + wanted.text());

        std::reverse(discs.begin(), discs.end());
        const Pixel turned = premultiplied(middleOf(stage.shoot(discScene(stage, discs, panes, thickness, grey))));
        check(close(seen, turned, 2e-3F), "laid down the other way round it looks the same " + turned.text());
    }

    // A spark in thick smoke shines through what is before it and hides nothing.
    const Disc spark{0.5F, 0.5F, {40.0F, 20.0F, 5.0F}, true};
    const Pixel shining = premultiplied(middleOf(stage.shoot(discScene(stage, {spark}, {}, 3.0F, grey))));
    const Pixel wanted = reference({spark}, 3.0F, grey);
    check(near(shining.r, wanted.r, 0.05F) && near(shining.a, wanted.a, 5e-3F) && shining.r > 4.0F, "a spark: " + shining.text() + " of " + wanted.text());

    // The deep picture holds the same.
    const std::vector<Disc> few{{0.6F, 0.4F, {1, 0, 0}}, {-0.3F, 0.5F, {0, 1, 0}}, {1.3F, 0.2F, {0, 0, 1}}};
    const Scene3D scene = discScene(stage, few, {}, 1.0F, grey);
    const DeepImage deep = stage.deep(scene);
    float rgba[4];
    float first = 0.0F;
    deep.flatten(static_cast<std::size_t>(Height / 2 * Width + Width / 2), rgba, &first);
    const Pixel flat{rgba[0], rgba[1], rgba[2], rgba[3]};
    check(close(flat, reference(few, 1.0F, grey), 1.5e-2F) && near(first, EyeZ - 1.3F, 0.01F), "deep, flattened: " + flat.text() + " of " + reference(few, 1.0F, grey).text());
}

void testSeveral(Stage& stage) {
    stage.source.laid = evenSmoke();
    // Half into each other: 1 m of each alone, 1 m of both.
    Scene3D scene;
    addSmoke(scene, {0.5F, {0.4F, 0.4F, 0.4F}});
    addSmoke(scene, {1.0F, {0.4F, 0.4F, 0.4F}}, translation({0.0F, 0.0F, -1.0F}));
    const Pixel seen = premultiplied(middleOf(stage.shoot(scene)));
    const float covered = 1.0F - std::exp(-3.0F);
    check(near(seen.a, covered, 5e-3F) && near(seen.r, 0.4F * covered, 6e-3F), "two volumes in one another " + seen.text());
    std::swap(scene.simulations[0], scene.simulations[1]);
    Scene3D turned;
    addSmoke(turned, {1.0F, {0.4F, 0.4F, 0.4F}}, translation({0.0F, 0.0F, -1.0F}));
    addSmoke(turned, {0.5F, {0.4F, 0.4F, 0.4F}});
    check(close(premultiplied(middleOf(stage.shoot(turned))), seen, 1e-3F), "whichever comes first");
    // Any number: behind each other, and next to each other by tiles of the picture.
    Scene3D many;
    for (int i = 0; i < 24; ++i) {
        addSmoke(many, {0.05F, {}}, translation({0.0F, 0.0F, static_cast<float>(-3 * i)}));
        addSmoke(many, {2.0F, {}}, translation({40.0F + static_cast<float>(3 * i), 0.0F, 0.0F})); // beside the picture
    }
    const Pixel all = middleOf(stage.shoot(many));
    check(near(all.a, 1.0F - std::exp(-2.4F), 8e-3F), QStringLiteral("24 volumes behind each other: %1").arg(all.a));
}

// The discs of two simulations lie in one order, not one simulation over the other.
void testMixed(Stage& stage) {
    stage.source.laid = standing({{0.0F, 0.0F, -1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 0.0F}});
    const auto scene = [](bool redFirst) {
        Scene3D s;
        const auto add = [&](const Vec3& colour, float z, int key) {
            s.addSimulation("s" + std::to_string(key), {recipeOf(particlesOf(emitter(ParticleLookKind::Soft, 1.0F, 0.5F, {colour.x, colour.y, colour.z})), 1, 70 + key), true, false},
                            translation({0.0F, 0.0F, z}));
        };
        if (redFirst) add({1, 0, 0}, 0.0F, 1);
        add({0, 0, 1}, -0.5F, 2);
        if (!redFirst) add({1, 0, 0}, 0.0F, 1);
        return s;
    };
    const Pixel seen = premultiplied(middleOf(stage.shoot(scene(true))));
    const Pixel wanted{0.5F + 0.125F + 0.03125F, 0.0F, 0.25F + 0.0625F + 0.015625F, 1.0F - 0.015625F};
    check(close(seen, wanted, 4e-3F), "red and blue in turn: " + seen.text() + " of " + wanted.text());
    check(close(premultiplied(middleOf(stage.shoot(scene(false)))), seen, 1e-5F), "whichever simulation comes first");
}

// The outline of a disc and of a pane in smoke: nothing jumps from pixel to pixel.
void testSeams(Stage& stage) {
    const std::vector<Disc> discs{{0.4F, 0.6F, {1, 1, 1}}, {-0.4F, 0.6F, {1, 1, 1}}};
    const QImage image = stage.shoot(discScene(stage, discs, {}, 1.0F, {0.5F, 0.5F, 0.5F}));
    float jump = 0.0F;
    for (int x = 1; x < Width; ++x) { // inside of the smoke
        const Pixel a = premultiplied(pixelAt(image, x - 1, Height / 2));
        const Pixel b = premultiplied(pixelAt(image, x, Height / 2));
        jump = std::abs(x - Width / 2) < 40 ? std::max(jump, std::abs(a.r - b.r)) : jump;
    }
    check(jump < 0.03F, QStringLiteral("no seam round discs in smoke: at most %1 between two pixels").arg(jump));
}

void measure(Stage& stage) {
    const auto time = [&](const char* name, const Scene3D& scene) {
        const SceneFrameData data = stage.dataOf(scene, 1920, 1080);
        SceneRenderJob job{data};
        job.simulations = &stage.source;
        QString error;
        double best = 1e9;
        for (int i = 0; i < 6; ++i) {
            QElapsedTimer timer;
            timer.start();
            SceneLayerImages images;
            require(stage.renderer->renderToDevice(job, &images, &error), error);
            stage.context->waitIdle();
            best = std::min(best, static_cast<double>(timer.nsecsElapsed()) / 1e6);
        }
        std::printf("  1920 x 1080, %s: %.1f ms\n", name, best);
    };
    stage.source.laid = evenSmoke();
    Scene3D wall = wallScene(white());
    addSun(wall);
    time("a lit wall", wall);
    addSmoke(wall, {}, Above);
    time("with the shadow of smoke", wall);
    std::vector<Vec3> places;
    std::uint32_t random = 1;
    const auto next = [&random] {
        random = random * 1664525U + 1013904223U;
        return static_cast<float>(random >> 8U) / 16777216.0F * 2.0F - 1.0F;
    };
    for (int i = 0; i < 500'000; ++i) {
        places.push_back({next(), next(), next()});
    }
    const auto frame = evenSmoke();
    const auto particles = standing(places);
    frame->systems = particles->systems;
    frame->blocks = particles->blocks;
    stage.source.laid = frame;
    SimulationMoment moment = smokeOf({1.0F, {0.5F, 0.5F, 0.5F}});
    moment.systems.push_back({static_cast<std::int32_t>(moment.rows.size()), {}, {}});
    moment.rows.push_back(emitter(ParticleLookKind::Soft, 0.01F, 0.1F, {1, 0.8F, 0.5F}));
    Scene3D scene;
    addSun(scene);
    scene.addSimulation("s", {recipeOf(moment, 1, nextIdentity()), true, true}, Mat4::identity());
    time("500 000 discs in lit smoke", scene);
}

} // namespace

// Smoke that outgrows its room is begun anew. A draft does not wait: the GPU still draws the
// last pictures of it then. What is final is right at once, and the same however it is asked for.
void testGrowth(Stage& stage) {
    stage.source.laid = nullptr;
    SimulationMoment moment = volumeOf(2, 2.0F, 0.5F); // 256
    moment.rows[0].values[SolverValues::Expand] = 1.0F;
    moment.rows[1] = source(0.26F, 40.0F, 1.0F);
    SimulationRow front = rowOf(SimulationOp::Shockwave, ShockwaveValues::Count); // blows it further than a report of what it needs is old
    front.values[ShockwaveValues::Speed] = 2.5F;
    front.values[ShockwaveValues::Strength] = 5.4F;
    front.values[ShockwaveValues::Width] = 0.27F;
    front.values[ShockwaveValues::Reach] = 1.15F;
    front.values[ShockwaveValues::Position + 1] = -0.5F;
    moment.rows.push_back(front);
    moment.volumes[0].sources.push_back(2);
    constexpr std::int32_t Steps = 16;
    const auto sceneAt = [&](std::int32_t step, std::uint64_t identity, bool draft) {
        const std::shared_ptr<SimulationRecipe> recipe = recipeOf(moment, step, identity);
        recipe->mayCoarsen = draft;
        Scene3D scene;
        scene.addSimulation("smoke", {recipe, false, true}, Mat4::identity());
        return scene;
    };
    const auto steps = [&] { return static_cast<int>(stage.renderer->statistics().simulationSteps); };
    for (const bool draft : {true, false}) {
        const std::uint64_t identity = nextIdentity();
        const int before = steps();
        std::array<SceneLayerImages, Steps> kept;
        for (std::int32_t i = 0; i < Steps; ++i) {
            const Scene3D scene = sceneAt(i + 1, identity, draft);
            const SceneFrameData data = stage.dataOf(scene);
            SceneRenderJob job{data};
            job.precision = Render3DOptions::Precision::Float;
            job.simulations = &stage.source;
            job.layers = sceneLayerBit(SceneLayer::Picture);
            QString error;
            require(stage.renderer->renderToDevice(job, &kept[static_cast<std::size_t>(i)], &error), error);
            check(stage.renderer->simulationError().isEmpty(), stage.renderer->simulationError());
        }
        const int made = steps() - before;
        std::printf("  growth, %s: %d steps for %d\n", draft ? "draft" : "final", made, Steps);
        check(made > Steps, "it was begun anew");
        if (!draft) {
            const QImage onward = stage.shoot(sceneAt(Steps, identity, false));
            const QImage direct = stage.shoot(sceneAt(Steps, nextIdentity(), false));
            check(middleOf(direct).a > 0.1F, "there is smoke");
            check(sameBits(onward, direct), "picture by picture or at once: the same smoke");
        }
    }
}

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("volume_shadow_deep_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    Stage stage;
    stage.context = context;
    stage.renderer = VulkanSceneRenderer::create(context, &error);
    stage.options.ambient = 0.0F; // only light whose way is known
    require(stage.renderer != nullptr, error);
    testShadows(stage);
    testInSmoke(stage);
    testSeveral(stage);
    testMixed(stage);
    testSeams(stage);
    testGrowth(stage);
    if (!application.arguments().contains(QStringLiteral("--no-times"))) {
        measure(stage);
    }
    return finish("volume_shadow_deep_tests");
}
