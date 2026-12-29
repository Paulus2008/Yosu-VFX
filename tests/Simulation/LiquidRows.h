#pragma once

// Rows of liquids as the compiler makes them.

#include "SimulationLab.h"

namespace simlab {

inline constexpr float G = 9.81F;

inline SimulationRow liquidSolver(Vec3 size, float separation) {
    SimulationRow row = rowOf(SimulationOp::LiquidSolver, LiquidSolverValues::Count);
    using namespace LiquidSolverValues;
    set(row, Centre, {0.0F, size.y * 0.5F, 0.0F, size.x, size.y, size.z, separation, 2.0F, 2.0F, 0.0F, 0.0F, -G, 0.0F, 0.95F, 0.0F, 0.0F, 1000.0F, 0.0F, 0.0F, 1.0F});
    return row;
}
inline SimulationRow liquidSource(LiquidShape shape, Vec3 place, Vec3 size, bool pours = false, Vec3 velocity = {}) {
    SimulationRow row = rowOf(SimulationOp::LiquidSource, LiquidSourceValues::Count);
    using namespace LiquidSourceValues;
    set(row, Shape, {static_cast<float>(shape), pours ? 1.0F : 0.0F, 1.0F, place.x, place.y, place.z, 0.0F, 0.0F, 0.0F, size.x, size.y, size.z, velocity.x, velocity.y, velocity.z});
    return row;
}
inline SimulationMoment liquidOf(std::vector<SimulationRow> rows) { // the solver first
    SimulationMoment moment;
    moment.liquid.solver = 0;
    for (std::int32_t i = 1; i < static_cast<std::int32_t>(rows.size()); ++i) {
        const SimulationOp op = rows[static_cast<std::size_t>(i)].op;
        (op == SimulationOp::LiquidSource ? moment.liquid.sources : op == SimulationOp::LiquidForce ? moment.liquid.forces : moment.liquid.colliders).push_back(i);
    }
    moment.rows = std::move(rows);
    return moment;
}
inline SimulationRow liquidSurface(int detail, float radius = 1.25F, float stretch = 1.0F, int smoothing = 4) {
    SimulationRow row = rowOf(SimulationOp::LiquidSurface, LiquidSurfaceValues::Count);
    set(row, LiquidSurfaceValues::Detail, {static_cast<float>(detail - 1), radius, stretch, static_cast<float>(smoothing), 0.8F, 0.95F, 1.0F, 5.0F, 1.333F, 0.0F, 0.0F});
    return row;
}

} // namespace simlab
