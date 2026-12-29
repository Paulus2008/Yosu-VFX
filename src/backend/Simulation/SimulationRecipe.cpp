#include "SimulationRecipe.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>

std::uint64_t SimulationRecipe::stateKey() const {
    Hasher64 hasher;
    hasher.add(identity);
    hasher.add(particleShare);
    hasher.add(voxelShare);
    hasher.add(mayCoarsen);
    return hasher.value();
}

std::uint64_t SimulationRecipe::hash() const {
    Hasher64 hasher(stateKey());
    hasher.add(step);
    hasher.add(bake);
    if (now) {
        for (const SimulationRow& row : now->rows) {
            hasher.add(row.op);
            hasher.addArray(row.values);
            hasher.addString(row.text);
        }
    }
    for (const Look& look : looks) {
        hasher.add(look.scene ? look.scene->hash : std::uint64_t(0));
        hasher.addArray(look.pictures);
    }
    return hasher.value();
}

bool simulationBounds(const SceneSimulation& simulation, Vec3* low, Vec3* high) {
    if (!simulation.recipe || !simulation.recipe->now || simulation.recipe->step < 0) {
        return false;
    }
    bool any = false;
    const auto include = [&](const Vec3& p) {
        *low = any ? Vec3{std::min(low->x, p.x), std::min(low->y, p.y), std::min(low->z, p.z)} : p;
        *high = any ? Vec3{std::max(high->x, p.x), std::max(high->y, p.y), std::max(high->z, p.z)} : p;
        any = true;
    };
    const auto around = [&](const Vec3& centre, const Vec3& half) {
        include(centre - half);
        include(centre + half);
    };
    const auto vectorAt = [](const std::vector<float>& v, int i) {
        const auto at = static_cast<std::size_t>(i);
        return Vec3{v[at], v[at + 1], v[at + 2]};
    };
    const SimulationMoment& now = *simulation.recipe->now;
    for (const SimulationMoment::Volume& volume : simulation.volume ? now.volumes : std::vector<SimulationMoment::Volume>()) {
        const SimulationRow& row = now.rows[static_cast<std::size_t>(volume.solver)];
        if (row.op == SimulationOp::VolumeSolver) {
            around(vectorAt(row.values, SolverValues::Centre), vectorAt(row.values, SolverValues::Size) * 0.5F);
        } else if (volume.guide < 0) { // a file: what it holds is known once it is read
            const float reach = 50.0F * row.values[VolumeFileValues::Scale];
            around(vectorAt(row.values, VolumeFileValues::Position), {reach, reach, reach});
        }
    }
    if (simulation.liquid && now.liquid.solver >= 0) {
        const std::vector<float>& v = now.rows[static_cast<std::size_t>(now.liquid.solver)].values;
        around(vectorAt(v, LiquidSolverValues::Centre), vectorAt(v, LiquidSolverValues::Size) * 0.5F);
    } else if (simulation.liquid && now.liquid.ocean >= 0) { // what is before the eyes of it
        const std::vector<float>& v = now.rows[static_cast<std::size_t>(now.liquid.ocean)].values;
        const float half = 32.0F * v[OceanValues::Cell];
        around(vectorAt(v, OceanValues::Centre), {half, 0.1F * half, half});
    }
    if (simulation.particles) {
        for (const auto& system : now.systems) {
            constexpr float Farthest = 10.0F; // metres
            const SimulationRow& row = now.rows[static_cast<std::size_t>(system.emitter)];
            if (row.op != SimulationOp::Emitter) {
                continue; // children start where their parents are
            }
            const float reach = std::clamp(row.values[EmitterValues::Speed] * row.values[EmitterValues::Life], 0.5F, Farthest);
            const Vec3 size = vectorAt(row.values, EmitterValues::Size) * 0.5F;
            around(transformPoint(row.placement, vectorAt(row.values, EmitterValues::Position)),
                   {size.x + reach, size.y + reach, size.z + reach});
        }
    }
    return any;
}

int shareToFit(const SimulationMoment& moment, std::int64_t most) {
    double all = 0.0;
    for (const SimulationMoment::System& system : moment.systems) {
        const SimulationRow& row = moment.rows[static_cast<std::size_t>(system.emitter)];
        if (row.op == SimulationOp::Granular) { // fewer of them would be another heap: only the voxels of a draft are coarser
            continue;
        }
        all += row.values.at(static_cast<std::size_t>(particleMostOf(row.op)));
    }
    int share = 1;
    while (all / share > static_cast<double>(most)) {
        share *= 2;
    }
    return share;
}
