// Simulations as they are drawn and kept: known particles and volumes against numbers
// worked out by hand in every layer, between glass, in shadow and as deep samples;
// what a bake gives back, bit by bit; damaged files; scrubbing; and how long it takes.

#include "SimulationStage.h"

#include "backend/RenderCore/Particles/ParticleSplats.h"
#include "backend/Simulation/SimulationFile.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace simstage;

namespace {

void testSpheres(Stage& stage) {
    stage.source.laid = standing({{0.0F, 0.0F, 0.0F}});
    Scene3D scene;
    scene.addSimulation("s", {recipeOf(particlesOf(emitter(ParticleLookKind::Solid, 1.0F, 1.0F, {1, 0, 0})), 1, 1), true, false}, Mat4::identity());
    const Pixel body = middleOf(stage.shoot(scene));
    check(body.a == 1.0F && body.r > 0.1F && body.r > body.g * 5.0F, "a sphere of the size of the particle covers the middle " + body.text());
    const Pixel distance = middleOf(stage.shoot(scene, SceneLayer::Depth));
    check(near(distance.r, 4.5F, 2e-3F), QStringLiteral("its nearest point is half a metre in front of it: %1 m").arg(distance.r));
    const Pixel normal = middleOf(stage.shoot(scene, SceneLayer::Normal));
    check(near(normal.b, 1.0F, 1e-3F), "its normal looks at the camera " + normal.text());
    // The outline: at 5 m a sphere of 0.5 m is seen up to asin(0.1).
    const QImage image = stage.shoot(scene);
    int covered = 0;
    for (int y = 0; y < Height; ++y) {
        covered += pixelAt(image, Width / 2, y).a > 0.5F ? 1 : 0;
    }
    constexpr float focal = 35.0F / 36.0F * static_cast<float>(Width); // of the default camera
    check(near(static_cast<float>(covered), 2.0F * focal * std::tan(std::asin(0.1F)), 1.5F), QStringLiteral("as tall as a sphere: %1 pixels").arg(covered));

    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0, 1, 0), facing(1.0F));
    const Pixel hidden = middleOf(stage.shoot(scene));
    check(near(hidden.g, 1.0F, 1e-3F) && hidden.r < 1e-3F, "a wall before it hides it " + hidden.text());
}

void testDiscs(Stage& stage) {
    // Three along the view, laid down out of order: alpha .5 each, front to back.
    stage.source.laid = standing({{0.0F, 0.0F, -1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 0.0F}});
    Scene3D scene;
    scene.addSimulation("s", {recipeOf(particlesOf(emitter(ParticleLookKind::Soft, 1.0F, 0.5F, {1, 1, 1})), 1, 2), true, false}, Mat4::identity());
    const Pixel three = middleOf(stage.shoot(scene));
    check(near(three.a, 0.875F, 5e-3F), "three discs of one half cover seven eighths " + three.text());

    Scene3D between = scene;
    between.addMesh("glass", MeshPrimitives::plane(), unlit(0, 1, 0, 0.5F), facing(0.5F));
    const Pixel glass = middleOf(stage.shoot(between)); // straight alpha
    // white .5, glass .25, then white .125 and .0625
    check(near(glass.a, 0.9375F, 5e-3F) && near(glass.g * glass.a, 0.9375F, 5e-3F) && near(glass.r * glass.a, 0.6875F, 5e-3F),
          "a pane between them has one before and two behind it " + glass.text());

    Scene3D wall = scene;
    wall.addMesh("wall", MeshPrimitives::plane(), unlit(0, 0, 1), facing(-0.5F));
    const Pixel solid = middleOf(stage.shoot(wall));
    check(near(solid.a, 1.0F, 1e-3F) && near(solid.r, 0.75F, 5e-3F), "what is behind a wall is not seen " + solid.text());

    const DeepImage deep = stage.deep(wall);
    const std::size_t middle = static_cast<std::size_t>(Height / 2 * Width + Width / 2);
    const std::uint32_t count = deep.offsets[middle + 1] - deep.offsets[middle];
    check(count == 3, QStringLiteral("deep: two discs and the wall, %1 samples").arg(count));
    if (count == 3) {
        const DeepSample* s = deep.samples.data() + deep.offsets[middle];
        check(near(s[0].front, 4.0F, 1e-3F) && near(s[1].front, 5.0F, 1e-3F) && near(s[2].front, 5.5F, 1e-3F), "deep: at their distances");
        check(near(halfToFloat(s[0].rgba[3]), 0.5F, 5e-3F), "deep: with their opacity");
    }

    scene.simulations[0].recipe = recipeOf(particlesOf(emitter(ParticleLookKind::Glow, 1.0F, 0.5F, {1, 1, 1})), 1, 3);
    const Pixel free = middleOf(stage.shoot(scene));
    check(near(free.r * free.a, 1.5F, 1e-2F) && free.a > 0.0F && free.a < 2e-3F, "before nothing they keep their light for what the picture is laid over " + free.text());
    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0, 0, 1), facing(-2.0F));
    const Pixel glow = middleOf(stage.shoot(scene));
    check(near(glow.r, 1.5F, 1e-2F) && near(glow.b, 2.5F, 1e-2F), "glowing ones add up and hide nothing " + glow.text());
}

// A holdout: laid over the picture without the particles it is the picture with them.
void testHoldout(Stage& stage) {
    stage.source.laid = standing({{0.0F, 0.0F, 0.0F}});
    Scene3D scene;
    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0.2F, 0.4F, 0.6F), facing(-1.0F));
    const Pixel wall = middleOf(stage.shoot(scene));
    scene.addSimulation("s", {recipeOf(particlesOf(emitter(ParticleLookKind::Soft, 1.0F, 0.5F, {1, 0, 0})), 1, 21), true, false}, Mat4::identity());
    const auto isWhole = [&](const Scene3D& all, const Pixel& without, const QString& what) {
        const Pixel with = middleOf(stage.shoot(all));
        stage.options.holdout = true;
        const Pixel held = middleOf(stage.shoot(all));
        stage.options.holdout = false;
        const auto over = [&](float above, float below) { return above * held.a + below * (1.0F - held.a); };
        check(near(over(held.r, without.r), with.r, 5e-3F) && near(over(held.g, without.g), with.g, 5e-3F) && near(over(held.b, without.b), with.b, 5e-3F),
              what + " " + held.text() + " over " + without.text() + " for " + with.text());
        return held;
    };
    const Pixel disc = isWhole(scene, wall, "a soft disc before a wall");
    check(near(disc.a, 0.5F, 5e-3F) && near(disc.r, 1.0F, 5e-3F), "is seen alone " + disc.text());

    scene.simulations[0].recipe = recipeOf(particlesOf(emitter(ParticleLookKind::Solid, 1.0F, 1.0F, {1, 0, 0})), 1, 22);
    isWhole(scene, wall, "a sphere");
    scene.simulations[0].recipe = recipeOf(particlesOf(emitter(ParticleLookKind::Glow, 1.0F, 0.5F, {1, 1, 1})), 1, 23);
    isWhole(scene, wall, "light");

    scene.addMesh("front", MeshPrimitives::plane(), unlit(0, 1, 0), facing(1.0F));
    stage.options.holdout = true;
    const Pixel hidden = middleOf(stage.shoot(scene));
    stage.options.holdout = false;
    check(hidden.a < 1e-3F && hidden.g < 1e-3F, "nothing behind a wall, nor the wall " + hidden.text());
}

// Tens of thousands laid down in any order: sorted by their distance, what is hidden left
// out, and those smaller than a pixel thinned to as much as they were.
void testCrowds(Stage& stage) {
    constexpr int Many = 30000;
    std::uint32_t state = 7;
    const auto next = [&state] {
        state = state * 1664525U + 1013904223U;
        return static_cast<float>(state >> 8U) / 16777216.0F;
    };
    // Black behind and red to green in front, a colour of its age each: the middle is
    // known from the first ones alone.
    std::vector<ParticleRecord> all;
    const auto disc = [](float x, float y, float z, float share) { return ParticleRecord{x, y, z, 0.0F, 0.0F, 0.0F, share * 100.0F, 100.0F}; };
    for (int i = 0; i < Many; ++i) {
        all.push_back(disc(next() * 4.0F - 2.0F, next() * 2.0F - 1.0F, -2.0F - 3.0F * next(), 0.5F));
    }
    const float front[] = {0.1F, 0.7F, 0.3F, 0.9F, 0.0F, 0.6F, 0.2F, 0.8F, 0.4F, 0.95F};
    double red = 0.0;
    double green = 0.0;
    double open = 1.0;
    for (int i = 0; i < 10; ++i) {
        all.push_back(disc(0.0F, 0.0F, 1.0F - 0.0001F * static_cast<float>(i), front[i])); // a tenth of a millimetre apart
        open *= 0.5;
        red += open * (1.0 - static_cast<double>(front[i]));
        green += open * static_cast<double>(front[i]);
    }
    for (std::size_t i = all.size(); i > 1; --i) {
        std::swap(all[i - 1], all[static_cast<std::size_t>(next() * static_cast<float>(i))]);
    }
    const auto lay = [&stage](const std::vector<ParticleRecord>& records) {
        auto frame = std::make_shared<SimulationFrame>();
        frame->step = 1;
        frame->add(records, static_cast<std::int32_t>(records.size()));
        stage.source.laid = std::move(frame);
    };
    std::uint64_t identity = 40;
    const auto sceneOf = [&identity](float size, float opacity, ParticleLookKind kind = ParticleLookKind::Soft) {
        SimulationRow row = emitter(kind, size, opacity, {1, 0, 0});
        row.values[EmitterValues::Look + ParticleLook::ColorDeath] = 0.0F;
        row.values[EmitterValues::Look + ParticleLook::ColorDeath + 1] = 1.0F;
        Scene3D scene;
        scene.addSimulation("s", {recipeOf(particlesOf(row), 1, ++identity), true, false}, Mat4::identity());
        return scene;
    };
    lay(all);
    Scene3D scene = sceneOf(0.5F, 0.5F);
    const Pixel sorted = middleOf(stage.shoot(scene));
    const auto off = static_cast<float>(std::max(std::abs(red - static_cast<double>(sorted.r)), std::abs(green - static_cast<double>(sorted.g))));
    check(off < 4e-3F, QStringLiteral("ten before %1 are seen in their order: off by %2").arg(Many).arg(off));

    // A wall hides all but the ten: the same picture as if the others were not there.
    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0, 0, 1), facing(-1.0F, 20.0F));
    const QImage hidden = stage.shoot(scene);
    all.erase(std::remove_if(all.begin(), all.end(), [](const ParticleRecord& p) { return p.x != 0.0F || p.y != 0.0F; }), all.end());
    require(all.size() == 10, "ten are left");
    lay(all);
    Scene3D few = sceneOf(0.5F, 0.5F);
    few.addMesh("wall", MeshPrimitives::plane(), unlit(0, 0, 1), facing(-1.0F, 20.0F));
    check(sameBits(hidden, stage.shoot(few)), "behind a wall they change nothing");

    // Smaller than a pixel they still give light, and among millions none is left out.
    std::vector<ParticleRecord> dust;
    for (int i = 0; i < 300000; ++i) {
        dust.push_back(disc(next() * 4.0F - 2.0F, next() * 2.0F - 1.0F, next() * 0.2F - 0.1F, next()));
    }
    const auto covered = [&stage](const Scene3D& shown) {
        const QImage image = stage.shoot(shown);
        double sum = 0.0;
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                sum += static_cast<double>(pixelAt(image, x, y).a);
            }
        }
        return sum / (Width * Height);
    };
    lay(dust);
    const Scene3D whole = sceneOf(0.004F, 0.5F); // a fifth of a pixel
    const double wanted = covered(whole);
    const QImage alone = stage.shoot(whole);
    dust.resize(1U << 21U, disc(0.0F, 500.0F, 0.0F, 0.5F)); // out of sight
    lay(dust);
    std::printf("  dust covers %.4f\n", wanted);
    check(wanted > 0.01, "dust is seen");
    check(sameBits(alone, stage.shoot(sceneOf(0.004F, 0.5F))), "among two millions it is the same picture");
    // Memory for those that are seen, not for all there are: none is left out for the sake of the others.
    stage.renderer->setMostForSplats(310000ULL * 64 * 3);
    check(sameBits(alone, stage.shoot(sceneOf(0.004F, 0.5F))), "with little memory it is the same picture");
    stage.renderer->setMostForSplats(100000ULL * 64 * 3);
    const double fewer = covered(sceneOf(0.004F, 0.5F));
    check(std::abs(fewer - wanted) < 0.05 * wanted, QStringLiteral("a third of them covers as much: %1 instead of %2").arg(fewer).arg(wanted));
    stage.renderer->setMostForSplats(UINT64_MAX);

    // The colour it was born with, as much as Tint says.
    ParticleRecord own = disc(0.0F, 0.0F, 0.0F, 0.0F);
    own.color = 0xFF00FF80; // of the mask: r .5, g 1, b 0, as square roots
    lay(std::vector<ParticleRecord>{own});
    for (const float share : {0.0F, 0.5F, 1.0F}) {
        SimulationRow row = emitter(ParticleLookKind::Soft, 1.0F, 1.0F, {1, 0.6F, 0.4F});
        row.values[EmitterValues::Look + ParticleLook::Tint] = share;
        Scene3D tinted;
        tinted.addSimulation("s", {recipeOf(particlesOf(row), 1, ++identity), true, false}, Mat4::identity());
        const Pixel seen = middleOf(stage.shoot(tinted));
        const float half = 128.0F / 255.0F * 128.0F / 255.0F;
        check(near(seen.r, 1.0F - share * (1.0F - half), 5e-3F) && near(seen.g, 0.6F, 5e-3F) && near(seen.b, 0.4F * (1.0F - share), 5e-3F),
              QStringLiteral("tinted by %1: ").arg(share) + seen.text());
    }
}

void testSmoke(Stage& stage) {
    stage.source.laid = evenSmoke();
    Scene3D scene;
    scene.addSimulation("s", {recipeOf(volumeOf(0, 2.0F, 1.0F), 1, 4), false, true}, Mat4::identity());
    const float through = std::exp(-2.0F);
    const Pixel alone = middleOf(stage.shoot(scene));
    check(near(alone.a, 1.0F - through, 8e-3F), QStringLiteral("two metres of smoke cover %1, seen %2").arg(1.0F - through).arg(alone.a));
    check(alone.r < 1e-4F, "black smoke has no colour " + alone.text());

    Scene3D wall = scene;
    wall.addMesh("wall", MeshPrimitives::plane(), unlit(0, 1, 0), facing(0.0F));
    const Pixel half = middleOf(stage.shoot(wall));
    check(near(half.g, std::exp(-1.0F), 8e-3F) && near(half.a, 1.0F, 1e-3F), "a wall in it is behind one metre of it " + half.text());

    Scene3D pane = scene;
    pane.addMesh("glass", MeshPrimitives::plane(), unlit(0, 1, 0, 0.5F), facing(0.0F));
    const Pixel glass = middleOf(stage.shoot(pane));
    check(near(glass.a, 1.0F - through * 0.5F, 8e-3F) && near(glass.g * glass.a, 0.5F * std::exp(-1.0F), 8e-3F),
          "a pane in it lies between two halves " + glass.text());

    const float expected = 4.0F + std::log(2.0F);
    const Pixel distance = middleOf(stage.shoot(scene, SceneLayer::Depth));
    check(near(distance.r, expected, 0.03F), QStringLiteral("its distance is where it hides half: %1 of %2 m").arg(distance.r).arg(expected));

    const DeepImage deep = stage.deep(wall);
    const std::size_t middle = static_cast<std::size_t>(Height / 2 * Width + Width / 2);
    float rgba[4];
    float first = 0.0F;
    deep.flatten(middle, rgba, &first);
    check(near(rgba[1], half.g, 5e-3F) && near(first, 4.0F, 0.02F), QStringLiteral("deep: flattened it is the picture: %1 of %2, from %3 m").arg(rgba[1]).arg(half.g).arg(first));
    const DeepSample& piece = deep.samples[deep.offsets[middle]];
    check(piece.back > piece.front && deep.offsets[middle + 1] - deep.offsets[middle] > 2, "deep: in pieces with a front and a back");

    // Twice as large it looks the same from twice as far; here: as thick at any scale.
    Scene3D large;
    large.addSimulation("s", scene.simulations[0], scaling({1.5F, 1.5F, 1.5F}));
    const Pixel scaled = middleOf(stage.shoot(large));
    check(near(scaled.a, 1.0F - through, 8e-3F), "scaled up it is as thick as before " + scaled.text());
}

// Smoke hides the discs in it and behind it just as much with a cloud far behind it all.
void testDistant(Stage& stage) {
    std::uint64_t identity = 300;
    stage.options.holdout = true; // the discs alone, with what gets through of them
    for (const float z : {0.0F, -1.5F}) {
        const auto frame = evenSmoke();
        frame->add({{0.0F, 0.0F, z, 0.0F, 0.0F, 0.0F, 1.0F, 100.0F}}, 1);
        stage.source.laid = frame;
        Scene3D scene;
        scene.addSimulation("discs", {recipeOf(particlesOf(emitter(ParticleLookKind::Soft, 1.0F, 0.5F, {1, 0, 0})), 1, ++identity), true, false}, Mat4::identity());
        const float open = middleOf(stage.shoot(scene)).a;
        scene.addSimulation("smoke", {recipeOf(volumeOf(0, 2.0F, 1.0F), 1, ++identity), false, true}, Mat4::identity());
        const float near_ = middleOf(stage.shoot(scene)).a;
        const float wanted = 0.5F * std::exp(z < -1.0F ? -2.0F : -1.0F);
        check(near(open, 0.5F, 5e-3F) && near(near_, wanted, 8e-3F), QStringLiteral("a disc at %1 m in smoke: %2 of %3").arg(z).arg(near_).arg(wanted));
        scene.addSimulation("cloud", {recipeOf(volumeOf(0, 2.0F, 1.0F), 1, ++identity), false, true}, translation({0.0F, 0.0F, -700.0F}) * scaling({90.0F, 90.0F, 90.0F}));
        const float far = middleOf(stage.shoot(scene)).a;
        check(near(far, wanted, 1.2e-2F), QStringLiteral("a cloud 700 m behind it changes nothing: %1 of %2").arg(far).arg(wanted));
    }
    stage.options.holdout = false;
}

void testShadow(Stage& stage) {
    stage.source.laid = standing({{0.0F, 1.0F, 0.0F}});
    SurfaceMaterial white;
    white.culling = CullingMode::DoubleSided;
    Scene3D scene;
    scene.addMesh("wall", MeshPrimitives::plane(), white, facing(-1.0F, 8.0F));
    SceneLight light;
    light.kind = LightKind::Directional;
    light.shadow.enabled = true;
    // Shines down and back: the shadow of (0, 1, 0) is on the wall at (0, 0, -1).
    scene.addLight("sun", light, axisRotation(0, -45.0F));
    const float lit = middleOf(stage.shoot(scene)).r;
    scene.addSimulation("s", {recipeOf(particlesOf(emitter(ParticleLookKind::Solid, 0.6F, 1.0F, {1, 0, 0})), 1, 5), true, false}, Mat4::identity());
    const float dark = middleOf(stage.shoot(scene)).r;
    check(lit > 0.1F && dark < lit * 0.5F, QStringLiteral("a sphere throws a shadow: %1 after %2").arg(dark).arg(lit));
}

void testBake(Stage& stage) {
    stage.source.laid = nullptr;
    QTemporaryDir directory;
    SimulationStore store(directory.path());
    QString error;
    SimulationMoment moment = volumeOf(0, 2.0F, 3.0F);
    moment.rows.push_back(emitter(ParticleLookKind::Soft, 0.05F, 0.5F, {1, 0.5F, 0.2F}));
    moment.systems.push_back({2, {}, {}});
    constexpr std::uint64_t Identity = 77;
    constexpr int Last = 30;
    const auto at = [&](int step) {
        auto recipe = recipeOf(moment, step, Identity);
        recipe->last = Last;
        return recipe;
    };
    const auto sceneAt = [&](int step) {
        Scene3D scene;
        scene.addSimulation("s", {at(step), true, true}, Mat4::identity());
        return scene;
    };
    const QImage live20 = stage.shoot(sceneAt(20));
    const QImage live30 = stage.shoot(sceneAt(30));
    check(middleOf(live30).a > 0.0F, "there is something to see");
    const std::uint64_t steps = stage.renderer->statistics().simulationSteps;
    check(sameBits(stage.shoot(sceneAt(20)), live20), "back at a frame: the same bits");
    check(stage.renderer->statistics().simulationSteps - steps <= 12, QStringLiteral("going back takes %1 steps, not 20").arg(stage.renderer->statistics().simulationSteps - steps));
    check(sameBits(stage.shoot(sceneAt(50)), live30), "it holds from its end on");

    require(store.begin(Identity, &error), error);
    std::vector<SimulationFrame> frames(Last + 1);
    for (int step = 0; step <= Last; ++step) {
        SimulationFrame& frame = frames[static_cast<std::size_t>(step)];
        require(stage.renderer->simulate(*at(step), stage.source, {}, &frame, &error), error);
        check(frame.step == step, "the step asked for");
        require(store.write(Identity, frame, &error), error);
    }
    check(!store.find(Identity), "not a bake before it is whole");
    require(store.finish({Identity, Last, QStringLiteral("me")}, &error), error);
    const SimulationStore::Bake bake = SimulationStore(directory.path()).find(Identity);
    check(bake.last == Last && bake.owner == QStringLiteral("me") && bake.bytes > 0, "found again");
    const SimulationFrame& last = frames.back();
    const VolumeFrame& smoke = last.volumes[0];
    check(!smoke.bricks.empty() && smoke.bricks.size() < smoke.grid.voxels() / 512, QStringLiteral("only bricks with something in them: %1 of %2").arg(smoke.bricks.size()).arg(smoke.grid.voxels() / 512));
    bool same = true;
    for (int step = 0; step <= Last; ++step) {
        const auto loaded = store.load(Identity, step, &error);
        same = same && loaded && *loaded == frames[static_cast<std::size_t>(step)];
    }
    check(same, "all frames come back bit by bit " + error);
    stage.source.store = &store;
    const std::uint64_t before = stage.renderer->statistics().simulationSteps;
    check(sameBits(stage.shoot(sceneAt(20)), live20) && sameBits(stage.shoot(sceneAt(30)), live30), "baked it looks as it did, bit by bit");
    check(stage.renderer->statistics().simulationSteps == before, "and nothing is simulated");
    std::printf("  bake: %.2f MB a frame in memory, %.2f MB on the drive\n", static_cast<double>(last.bytes()) / 1e6, static_cast<double>(bake.bytes) / (Last + 1) / 1e6);

    // Damage of every kind is noticed.
    const QByteArray packed = SimulationFile::pack(last);
    SimulationFrame out;
    check(SimulationFile::unpack(packed, &out, &error) && out == last, "in memory too");
    int accepted = 0;
    for (qsizetype size = 0; size < packed.size(); size += std::max<qsizetype>(packed.size() / 50, 1)) {
        accepted += SimulationFile::unpack(packed.left(size), &out, &error) ? 1 : 0;
    }
    for (qsizetype i = 0; i < packed.size(); i += i < 200 ? 1 : std::max<qsizetype>(packed.size() / 200, 1)) {
        QByteArray broken = packed;
        broken[i] = static_cast<char>(broken[i] ^ 0x41);
        // A harmless byte (padding, place of the grid) may pass; the numbers may not be others.
        accepted += SimulationFile::unpack(broken, &out, &error) && (!(out.blocks == last.blocks) || !(out.volumes == last.volumes)) ? 1 : 0;
    }
    check(accepted == 0, QStringLiteral("%1 damaged files were taken for good").arg(accepted));

    // A newer one of the same owner replaces it, one of another does not.
    for (const auto& [identity, owner] : {std::pair<std::uint64_t, const char*>{78, "you"}, {79, "me"}}) {
        SimulationFrame empty;
        require(store.begin(identity, &error) && store.write(identity, empty, &error) && store.finish({identity, 0, QString::fromLatin1(owner)}, &error), error);
        check(static_cast<bool>(store.find(Identity)) == (identity == 78), "replaced by the next one of its owner alone");
    }
    check(!store.finish({80, 3, QString()}, &error), "one with missing frames does not count");
    store.remove(78);
    store.remove(79);
    check(QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), "removed without a trace");
    stage.source.store = nullptr;
}

void testBroken(Stage& stage) { // what has no simulation still renders
    Scene3D scene;
    scene.addSimulation("s", {recipeOf(particlesOf(emitter(ParticleLookKind::Soft, 1.0F, 1.0F, {1, 1, 1})), -1, 9), true, true}, Mat4::identity());
    scene.addMesh("wall", MeshPrimitives::plane(), unlit(0, 1, 0), facing(-1.0F));
    const Pixel before = middleOf(stage.shoot(scene));
    check(near(before.g, 1.0F, 1e-3F), "before its start there is nothing of it " + before.text());
    scene.simulations[0].recipe = recipeOf(SimulationMoment(), 3, 10);
    const Pixel empty = middleOf(stage.shoot(scene));
    check(near(empty.g, 1.0F, 1e-3F), "an empty one shows nothing " + empty.text());
}

void measure(Stage& stage) {
    const auto time = [&](const char* name, const Scene3D& scene) {
        const SceneFrameData data = stage.dataOf(scene, 1920, 1080);
        SceneRenderJob job{data};
        job.simulations = &stage.source;
        QString error;
        QElapsedTimer timer;
        double best = 1e9;
        for (int i = 0; i < 6; ++i) {
            timer.start();
            SceneLayerImages images;
            require(stage.renderer->renderToDevice(job, &images, &error), error);
            stage.context->waitIdle();
            best = std::min(best, static_cast<double>(timer.nsecsElapsed()) / 1e6);
        }
        std::printf("  1920 x 1080, %s: %.1f ms\n", name, best);
    };
    std::vector<Vec3> places;
    std::uint32_t random = 1;
    const auto next = [&random] {
        random = random * 1664525U + 1013904223U;
        return static_cast<float>(random >> 8U) / 16777216.0F * 2.0F - 1.0F;
    };
    for (int i = 0; i < 1'999'990; ++i) {
        places.push_back({next(), next(), next()});
    }
    stage.source.laid = standing(places);
    std::uint64_t identity = 100;
    for (const auto look : {ParticleLookKind::Solid, ParticleLookKind::Soft}) {
        SimulationRow row = emitter(look, 0.01F, 0.1F, {1, 0.8F, 0.5F});
        Scene3D scene;
        scene.addSimulation("s", {recipeOf(particlesOf(row), 1, ++identity), true, false}, Mat4::identity());
        time(look == ParticleLookKind::Solid ? "2 000 000 spheres" : "2 000 000 discs, sorted", scene);
    }
    stage.source.laid = evenSmoke();
    Scene3D smoke;
    smoke.addSimulation("s", {recipeOf(volumeOf(0, 2.0F, 1.0F), 1, 200), false, true}, Mat4::identity());
    time("smoke over the middle (64 steps)", smoke);
    stage.source.laid = nullptr;
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("simulation_render_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    Stage stage;
    stage.context = context;
    stage.renderer = VulkanSceneRenderer::create(context, &error);
    require(stage.renderer != nullptr, error);
    testSpheres(stage);
    testDiscs(stage);
    testHoldout(stage);
    testCrowds(stage);
    testSmoke(stage);
    testDistant(stage);
    testShadow(stage);
    testBake(stage);
    testBroken(stage);
    if (application.arguments().contains(QStringLiteral("--no-times"))) {
        return finish("simulation_render_tests");
    }
    measure(stage);
    return finish("simulation_render_tests");
}
