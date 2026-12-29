// The sea: as high as measured seas are, the FFTs against the plain sum of the waves, its
// velocities, a mesh without gaps, a liquid within it that goes on in it, a picture.

#include "xpbd_granular_ocean_parts.h"

#include "SimulationStudio.h"
#include "Support/GraphBuild.h"

#include "backend/RenderCore/Liquid/OceanWaves.h"
#include "backend/Simulation/OceanSpectrum.h"
#include "backend/Simulation/SimulationStep.h"

#include <QElapsedTimer>

#include <cmath>
#include <complex>
#include <map>

using namespace fxtest;
using namespace simstudio;

namespace {

struct Sea {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int ocean = 0;
    int surface = 0;

    Sea() {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        ocean = addNode(stack, "simulation.oceanSpectrum", subnet);
        surface = addNode(stack, "simulation.liquidSurface", subnet);
        require(stack.connect(ocean, surface) && stack.connect(surface, output, EffectPorts::Liquid), "a sea alone");
        put(OceanValues::Cells, 0.0F);
        put(OceanValues::Waves, 0.0F);
    }
    void put(int value, float to) { set(stack, ocean, value, to); }
    // A domain of water in it.
    int fill(float size, float separation) {
        const int solver = addNode(stack, "simulation.liquidSolver", subnet);
        for (int axis = 0; axis < 3; ++axis) {
            set(stack, solver, LiquidSolverValues::Centre + axis, 0.0F);
            set(stack, solver, LiquidSolverValues::Size + axis, size);
        }
        set(stack, solver, LiquidSolverValues::Separation, separation);
        require(stack.connect(ocean, solver) && stack.connect(solver, surface), "a liquid in it");
        return solver;
    }
    std::shared_ptr<const SimulationRecipe> at(int frame) const { return simulationAt(stack, subnet, contextAt(frame)); }
    SimulationMeshesHandle meshAt(Studio& studio, int frame) const {
        SimulationMeshesHandle out;
        require(studio.frames->simulations().meshes(*at(frame), {}, true, &out) && out && out->liquid.mesh, studio.frames->lastError());
        return out;
    }
};

void testHeights() {
    std::vector<float> values = EffectStack::instanceOf(QStringLiteral("simulation.oceanSpectrum")).valuesAt(0);
    values[OceanValues::Waves] = 2.0F;
    values[OceanValues::Patch] = 1500.0F;
    for (const auto& [wind, fetch] : {std::pair(10.0, 20.0), std::pair(15.0, 50.0), std::pair(20.0, 100.0)}) {
        values[OceanValues::WindSpeed] = static_cast<float>(wind);
        values[OceanValues::Fetch] = static_cast<float>(fetch);
        // What the JONSWAP spectrum adds up to with its usual peak of 3.3.
        const double far = 9.81 * fetch * 1000.0 / (wind * wind);
        const double peak = 22.0 * 9.81 / wind * std::pow(far, -1.0 / 3.0);
        const double measured = 4.0 * std::sqrt(0.305 * 0.076 * std::pow(far, -0.22)) * 9.81 / (peak * peak);
        const double height = static_cast<double>(OceanSpectrum::of(values).height);
        std::printf("  wind %.0f m/s over %.0f km: waves of %.2f m, by the formula %.2f\n", wind, fetch, height, measured);
        check(std::abs(height / measured - 1.0) < 0.03, "waves are as high as JONSWAP says");
    }
    const OceanSpectrum one = OceanSpectrum::of(values);
    check(one.waves == OceanSpectrum::of(values).waves, "the same sea each time");
    values[OceanValues::Seed] = 9.0F;
    const OceanSpectrum other = OceanSpectrum::of(values);
    check(one.waves != other.waves && one.height == other.height, "another seed: other waves, as high");
}

// What the waves add up to at a place and a time, one after the other.
double heightOf(const OceanSpectrum& sea, double x, double z, double seconds) {
    double sum = 0.0;
    const int n = sea.size;
    for (std::size_t s = 0; s < sea.squares.size(); ++s) {
        const double apart = 2.0 * 3.14159265358979 / static_cast<double>(sea.squares[s].length);
        const float* w = sea.waves.data() + s * static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * 4;
        for (int iz = 0; iz < n; ++iz) {
            for (int ix = 0; ix < n; ++ix, w += 4) {
                const double kx = (ix < n / 2 ? ix : ix - n) * apart;
                const double kz = (iz < n / 2 ? iz : iz - n) * apart;
                const double omega = std::sqrt(9.81 * std::hypot(kx, kz));
                const std::complex<double> there = std::complex<double>(static_cast<double>(w[0]), static_cast<double>(w[1])) * std::polar(1.0, -omega * seconds);
                const std::complex<double> back = std::complex<double>(static_cast<double>(w[2]), static_cast<double>(w[3])) * std::polar(1.0, omega * seconds);
                sum += ((there + back) * std::polar(1.0, kx * x + kz * z)).real();
            }
        }
    }
    return sum;
}

void testWaves(Studio& studio) {
    Sea sea;
    sea.put(OceanValues::Choppiness, 0.0F);
    sea.put(OceanValues::Patch, 200.0F);
    sea.put(OceanValues::Cell, 0.02F); // what every place of the maps is seen by
    const std::vector<float> values = sea.at(0)->now->rows[static_cast<std::size_t>(sea.at(0)->now->liquid.ocean)].values;
    const OceanSpectrum spectrum = OceanSpectrum::of(values);
    const SimulationMeshesHandle mesh = sea.meshAt(studio, 50); // two seconds
    double off = 0.0;
    for (std::size_t i = 0; i < 16; ++i) {
        const float* p = &mesh->liquid.mesh->positions[i * 1021 * 3];
        off = std::max(off, std::abs(heightOf(spectrum, static_cast<double>(p[0]), static_cast<double>(p[2]), 2.0) - static_cast<double>(p[1])));
    }
    std::printf("  waves of %.2f m: off the plain sum by %.4f m\n", static_cast<double>(spectrum.height), off);
    check(off < 0.02 * static_cast<double>(spectrum.height), "the sum of all its waves");

    // A container that starts later goes on with the same waves.
    sea.put(OceanValues::Time, 1.0F);
    const SimulationMeshesHandle later = sea.meshAt(studio, 25);
    double apart = 0.0;
    for (std::size_t i = 0; i < mesh->liquid.mesh->positions.size(); ++i) {
        apart = std::max(apart, static_cast<double>(std::abs(later->liquid.mesh->positions[i] - mesh->liquid.mesh->positions[i])));
    }
    check(apart < 1e-3 * static_cast<double>(spectrum.height), "Time Offset is the same sea, later");
    sea.put(OceanValues::Time, 0.0F);

    // Velocities are how the vertices move, choppy ones too.
    sea.put(OceanValues::Choppiness, 1.0F);
    sea.put(OceanValues::Cell, 0.25F);
    const SimulationMeshesHandle before = sea.meshAt(studio, 49);
    const SimulationMeshesHandle now = sea.meshAt(studio, 50);
    const SimulationMeshesHandle after = sea.meshAt(studio, 51);
    double wrong = 0.0;
    double fastest = 0.0;
    for (std::size_t i = 0; i < now->liquid.velocities.size(); ++i) {
        const double moved = static_cast<double>(after->liquid.mesh->positions[i] - before->liquid.mesh->positions[i]) * 12.5;
        const double told = static_cast<double>(now->liquid.velocities[i]);
        wrong += (moved - told) * (moved - told);
        fastest += told * told;
    }
    check(std::sqrt(wrong / fastest) < 0.05, QStringLiteral("they move as they say: off by %1").arg(std::sqrt(wrong / fastest)));
    // About as many white caps as seas have (Monahan and O'Muircheartaigh 1980).
    sea.put(OceanValues::Waves, 1.0F);
    sea.put(OceanValues::Patch, 400.0F);
    double share[2] = {};
    for (int i = 0; i < 2; ++i) {
        sea.put(OceanValues::WindSpeed, i == 0 ? 6.0F : 15.0F);
        const SimulationMeshesHandle foams = sea.meshAt(studio, 50);
        for (std::size_t k = 0; k < 129 * 129; ++k) {
            share[i] += static_cast<double>(foams->liquid.mesh->uvs[k * 2]) / (129.0 * 129.0);
        }
    }
    std::printf("  foam: %.2f %% of the sea at 6 m/s (measured 0.17), %.2f %% at 15 m/s (3.9)\n", share[0] * 100.0, share[1] * 100.0);
    check(share[0] < 0.01 && share[1] > 0.01 && share[1] < 0.1, "crests foam as the wind says");
}

// Waves of 4 m lie in a square of 64.7 m, which is seen to repeat without Variation; with it
// there are as many of them, elsewhere others, and they still move as they say.
void testVariation(Studio& studio) {
    Sea sea;
    sea.put(OceanValues::Choppiness, 0.0F);
    sea.put(OceanValues::WindSpeed, 2.2F);
    sea.put(OceanValues::Patch, 400.0F);
    sea.put(OceanValues::Cell, 64.721359548F / 64.0F);
    sea.put(OceanValues::Cells, 2.0F); // half a kilometre: lulls and gusts
    double energy[2] = {};
    double alike[2] = {};
    for (int i = 0; i < 2; ++i) {
        sea.put(OceanValues::Variation, static_cast<float>(i));
        const SimulationMeshesHandle mesh = sea.meshAt(studio, 50);
        const auto heightOf_ = [&](std::size_t x, std::size_t z) { return static_cast<double>(mesh->liquid.mesh->positions[(z * 513 + x) * 3 + 1]); };
        for (std::size_t z = 0; z < 513; ++z) {
            for (std::size_t x = 0; x + 64 < 513; ++x) {
                energy[i] += heightOf_(x, z) * heightOf_(x, z);
                alike[i] += heightOf_(x, z) * heightOf_(x + 64, z);
            }
        }
        alike[i] /= energy[i];
    }
    std::printf("  a square further on: alike by %.2f, with Variation by %.2f; %.2f times the energy\n", alike[0], alike[1], energy[1] / energy[0]);
    check(alike[0] > 0.9 && std::abs(alike[1]) < 0.5, "Variation: the waves do not repeat");
    check(energy[1] > 0.5 * energy[0] && energy[1] < 2.0 * energy[0], "and there are as many of them");
    const SimulationMeshesHandle before = sea.meshAt(studio, 49);
    const SimulationMeshesHandle now = sea.meshAt(studio, 50);
    const SimulationMeshesHandle after = sea.meshAt(studio, 51);
    double wrong = 0.0;
    double fastest = 0.0;
    for (std::size_t i = 0; i < now->liquid.velocities.size(); ++i) {
        const double moved = static_cast<double>(after->liquid.mesh->positions[i] - before->liquid.mesh->positions[i]) * 12.5;
        const double told = static_cast<double>(now->liquid.velocities[i]);
        wrong += (moved - told) * (moved - told);
        fastest += told * told;
    }
    check(std::sqrt(wrong / fastest) < 0.05, QStringLiteral("varied waves move as they say: off by %1").arg(std::sqrt(wrong / fastest)));
}

// How often each side of a triangle is used, by its corners.
std::map<std::pair<std::uint32_t, std::uint32_t>, int> openSides(const MeshData& mesh) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> sides;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t a = mesh.indices[i + k];
            const std::uint32_t b = mesh.indices[i + (k + 1) % 3];
            const auto back = sides.find({b, a});
            if (back != sides.end()) {
                sides.erase(back);
            } else {
                ++sides[{a, b}];
            }
        }
    }
    return sides;
}
Vec3 pointOf(const MeshData& mesh, std::size_t i) { return {mesh.positions[i * 3], mesh.positions[i * 3 + 1], mesh.positions[i * 3 + 2]}; }

void testMesh(Studio& studio) {
    Sea sea;
    QElapsedTimer timer;
    sea.meshAt(studio, 1);
    timer.start();
    const SimulationMeshesHandle surface = sea.meshAt(studio, 10);
    const double milliseconds = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
    const MeshData& mesh = *surface->liquid.mesh;
    const auto open = openSides(mesh);
    float nearest = 1e30F;
    for (const auto& [side, count] : open) {
        nearest = std::min(nearest, length(pointOf(mesh, side.first)));
    }
    std::printf("  a sea of %.1f km with %zu triangles in %.0f ms\n", static_cast<double>(mesh.boundsMax.x - mesh.boundsMin.x) * 1e-3, mesh.indices.size() / 3, milliseconds);
    check(!open.empty() && nearest > 4900.0F, QStringLiteral("no gap before the horizon: %1 m").arg(nearest));
    bool up = true;
    for (std::size_t i = 0; i < 128 * 128 * 6; i += 3) {
        const Vec3 a = pointOf(mesh, mesh.indices[i]);
        const Vec3 n = cross(pointOf(mesh, mesh.indices[i + 1]) - a, pointOf(mesh, mesh.indices[i + 2]) - a);
        const std::size_t k = mesh.indices[i] * std::size_t(3);
        up = up && dot(n, {mesh.normals[k], mesh.normals[k + 1], mesh.normals[k + 2]}) > -1e-6F;
    }
    check(up, "its outside is above");
}

void testWithin(Studio& studio) {
    Sea sea;
    sea.put(OceanValues::WindSpeed, 8.0F);
    sea.put(OceanValues::Fetch, 8.0F);
    sea.put(OceanValues::Patch, 30.0F);
    sea.put(OceanValues::Extent, 0.1F);
    const Sea alone = sea;
    sea.fill(3.0F, 0.04F);
    const SimulationMoment& moment = *sea.at(3)->now;
    check(moment.liquid.ocean >= 0 && moment.liquid.solver >= 0 && moment.liquid.sources.empty(), "the solver has the sea as its source");
    check(sea.at(0)->identity != alone.at(0)->identity, "it names another bake");
    constexpr float Voxel = 0.08F;
    double wrong = 0.0;
    double high = 0.0;
    double lower = 0.0;
    float gap = 0.0F;
    std::size_t seams = 0;
    int samples = 0;
    std::uint32_t least = UINT32_MAX;
    std::uint32_t most = 0;
    for (int step = 24; step <= 96; step += 24) {
        const MeshData mesh = *sea.meshAt(studio, step)->liquid.mesh;
        const MeshData free = *alone.meshAt(studio, step)->liquid.mesh;
        // The sides without a partner lie at the horizon, or two and two in the seam.
        std::vector<Vec3> liquid;
        std::vector<Vec3> frame;
        for (const auto& [side, count] : openSides(mesh)) {
            const Vec3 p = pointOf(mesh, side.first);
            if (std::max(std::abs(p.x), std::abs(p.z)) < 2.0F) {
                (std::abs(std::max(std::abs(p.x), std::abs(p.z)) - 1.5F) < 0.2F ? frame : liquid).push_back(p);
            }
        }
        check(liquid.empty(), QStringLiteral("no hole within the liquid: %1").arg(liquid.size()));
        seams += frame.size();
        for (const Vec3& p : frame) { // the sea goes on at the same height
            float best = 1e9F;
            for (const Vec3& q : frame) {
                if (&p != &q && std::hypot(p.x - q.x, p.z - q.z) < 0.6F * Voxel && length(p - q) > 0.0F) {
                    best = std::min(best, length(p - q));
                }
            }
            gap = std::max(gap, best);
        }
        // In the middle it goes up and down as the sea does.
        const auto heightAt = [](const MeshData& m, float x, float z) { // the mean of what is near
            double sum = 0.0;
            int count = 0;
            for (std::size_t i = 0; i < m.positions.size() / 3; ++i) {
                if (std::hypot(m.positions[i * 3] - x, m.positions[i * 3 + 2] - z) < 0.2F && m.normals[i * 3 + 1] > 0.5F) {
                    sum += static_cast<double>(m.positions[i * 3 + 1]);
                    ++count;
                }
            }
            return count > 0 ? sum / count : 1e9;
        };
        for (const float x : {-0.9F, -0.3F, 0.3F, 0.9F}) {
            for (const float z : {-0.9F, 0.0F, 0.9F}) {
                const double a = heightAt(mesh, x, z);
                const double b = heightAt(free, x, z);
                wrong += (a - b) * (a - b);
                lower += b - a;
                high += b * b;
                ++samples;
            }
        }
        std::size_t node = 0;
        const auto recipe = sea.stack.simulationOf(sea.subnet, contextAt(step), &node);
        SimulationFrame state;
        RigidFrameHandle bodies;
        QString error;
        require(studio.frames->simulate(*recipe, node, {}, &state, &bodies, &error), error);
        least = std::min(least, static_cast<std::uint32_t>(state.liquid.particles));
        most = std::max(most, static_cast<std::uint32_t>(state.liquid.particles));
    }
    std::printf("  a liquid in a sea with waves of %.3f m: off that by %.3f m, on average lower by %.3f; %u to %u particles; %zu sides in the seam\n", std::sqrt(high / samples), std::sqrt(wrong / samples), lower / samples, least, most, seams);
    check(seams > 100, "the liquid ends where the sea begins");
    check(wrong < 0.5 * high && std::abs(lower / samples) < 0.5 * static_cast<double>(Voxel), "it goes up and down with the sea round it");
    check(gap < 0.75F * Voxel, QStringLiteral("without a step between them: %1 m").arg(gap));
    check(most < least * 1.15, "and neither fills up nor runs dry");
}

// Under an open sky, drawn and traced: bright above, darker water below that mirrors it.
void testPicture(Studio& studio) {
    Sea sea;
    sea.put(OceanValues::WindSpeed, 14.0F);
    sea.put(OceanValues::Waves, 1.0F);
    sea.put(OceanValues::Cells, 2.0F);
    EffectStack& stack = sea.stack;
    const int camera = addNode(stack, "scene3d.camera");
    const int sky = addNode(stack, "scene3d.light");
    const int sun = addNode(stack, "scene3d.light");
    const int merge[3] = {addNode(stack, "scene3d.merge"), addNode(stack, "scene3d.merge"), addNode(stack, "scene3d.merge")};
    set(stack, camera, SceneValues::TranslateY, 6.0F);
    set(stack, camera, SceneValues::TranslateZ, 30.0F);
    set(stack, camera, SceneValues::RotateX, -6.0F);
    set(stack, sky, SceneValues::LightKindChoice, 3.0F);
    set(stack, sun, SceneValues::RotateX, -25.0F);
    set(stack, sun, SceneValues::RotateY, 180.0F);
    const int scene = outputOf(sea.subnet, SimulationOutput::Particles);
    require(stack.connect(scene, merge[0]) && stack.connect(camera, merge[0], EffectPorts::Second) && stack.connect(merge[0], merge[1]) && stack.connect(sky, merge[1], EffectPorts::Second) &&
                stack.connect(merge[1], merge[2]) && stack.connect(sun, merge[2], EffectPorts::Second),
            "a scene of it");
    // How bright rows of it are.
    const auto shadeOf = [](const QImage& image, int top, int bottom) {
        double sum = 0.0;
        for (int y = top; y < bottom; ++y) {
            const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                sum += static_cast<double>(row[x * 4 + 1]) / (image.width() * (bottom - top));
            }
        }
        return sum;
    };
    double shades[2][2] = {};
    for (int engine = 0; engine < 2; ++engine) {
        const int render = fxtest::add(stack, "scene3d.render", {{"engine", static_cast<float>(engine)}, {"pathSamples", 64.0F}});
        require(stack.connect(merge[2], render), "a picture of it");
        const QImage image = studio.picture(stack, render, contextAt(20));
        shades[engine][0] = shadeOf(image, 60, 80);
        shades[engine][1] = shadeOf(image, 140, 180);
    }
    std::printf("  horizon, water before the camera: drawn %.2f %.2f, traced %.2f %.2f\n", shades[0][0], shades[0][1], shades[1][0], shades[1][1]);
    for (const auto& s : shades) {
        check(s[0] > 1.5 * s[1] && s[1] > 0.005, "water mirrors the sky more the flatter one looks at it");
    }
    // Drawn waves do not know that they hide the sky from each other, and no light is lost between them.
    check(shades[1][1] < 1.1 * shades[0][1] && shades[0][1] < 3.0 * shades[1][1], "drawn about as bright as traced, or brighter");
}

} // namespace

void testOcean(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    testHeights();
    testWaves(studio);
    testVariation(studio);
    testMesh(studio);
    testWithin(studio);
    testPicture(studio);
}
