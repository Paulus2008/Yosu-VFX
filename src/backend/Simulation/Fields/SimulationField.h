#pragma once

#include "FieldProgram.h"

#include "backend/Simulation/SimulationStep.h"

#include <optional>

// What a FieldExpression or a PaintField node says about every place: one table of numbers and
// one record for both, read the same way here and in Shaders/Simulation/fields.glsl.
struct SimulationField {
    SurfaceHandle numbers; // made once for a text, whatever a, b and c are
    FieldRecord record{};  // `size[3]` counts from the start of `numbers`

    // Empty: it says nothing (an expression that cannot be read, nothing painted). Any thread.
    static std::optional<SimulationField> of(const SimulationRow& row);
    // Of the node wired to row `consumer`.
    static std::optional<SimulationField> wiredTo(const SimulationMoment& moment, std::int32_t consumer);

    bool isVector() const noexcept { return record.kind[0] == FieldRecord::PaintedVector || (record.kind[0] == FieldRecord::Computed && record.kind[2] != 0); }
    Vec3 at(const FieldPlace& place) const; // a scalar three times
    float amountAt(const FieldPlace& place) const; // of a vector its length
};
