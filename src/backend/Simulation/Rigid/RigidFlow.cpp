#include "RigidFlow.h"

#include <algorithm>

bool isTwoWay(const SimulationMoment& moment) {
    const auto valueOf = [&](std::int32_t row, int value) {
        const std::vector<float>& values = moment.rows[static_cast<std::size_t>(row)].values;
        return static_cast<std::size_t>(value) < values.size() ? values[static_cast<std::size_t>(value)] : 0.0F;
    };
    if (moment.rigid.solver < 0) {
        return false;
    }
    return (moment.liquid.bodies && valueOf(moment.liquid.solver, LiquidSolverValues::Push) > 0.0F) ||
           (moment.grains.bodies && valueOf(moment.grains.solver, GranularSolverValues::Push) > 0.0F) ||
           (moment.deformer.bodies && valueOf(moment.deformer.solver, DeformerSolverValues::Push) > 0.0F) ||
           std::any_of(moment.volumes.begin(), moment.volumes.end(), [&](const SimulationMoment::Volume& volume) {
               return volume.bodies && volume.guide < 0 && valueOf(volume.solver, SolverValues::Push) > 0.0F;
           });
}
