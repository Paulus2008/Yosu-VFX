#include "SimulationField.h"

#include "FieldStrokes.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>

namespace {

float valueAt(const std::vector<float>& values, int index) { return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F; }
Vec3 vectorAt(const std::vector<float>& values, int index) { return {valueAt(values, index), valueAt(values, index + 1), valueAt(values, index + 2)}; }

SimulationField computed(const SimulationRow& row) {
    SimulationField field;
    const std::optional<FieldProgram> program = FieldProgram::compile(row.text);
    if (!program) {
        return field;
    }
    auto numbers = std::make_shared<SimulationSurface>();
    numbers->distance.values = program->code();
    field.record.kind[0] = FieldRecord::Computed;
    field.record.kind[1] = static_cast<std::int32_t>(program->code().size());
    field.record.kind[2] = program->isVector() ? 1 : 0;
    field.numbers = std::move(numbers);
    return field;
}

SimulationField painted(const SimulationRow& row) {
    using namespace PaintFieldValues;
    SimulationField field;
    const Vec3 size = vectorAt(row.values, Size);
    const Vec3 half = Vec3{std::max(size.x, 1e-3F), std::max(size.y, 1e-3F), std::max(size.z, 1e-3F)} * 0.5F;
    const Vec3 centre = vectorAt(row.values, Centre);
    const int edge = PaintResolutions[std::clamp(static_cast<int>(std::lround(valueAt(row.values, Resolution))), 0, static_cast<int>(std::size(PaintResolutions)) - 1)];
    const bool vectors = valueAt(row.values, Paints) > 0.5F;
    PaintedField made = FieldStrokes::parse(row.text).painted(centre - half, centre + half, 2.0F * std::max({half.x, half.y, half.z}) / static_cast<float>(edge), vectors);
    if (made.isEmpty()) {
        return field;
    }
    auto numbers = std::make_shared<SimulationSurface>();
    numbers->distance.origin = made.origin;
    numbers->distance.cell = made.cell;
    numbers->distance.size = made.size;
    numbers->distance.values = std::move(made.values);
    const float origin[4] = {made.origin.x, made.origin.y, made.origin.z, made.cell};
    std::copy(std::begin(origin), std::end(origin), field.record.origin);
    std::copy(made.size.begin(), made.size.end(), field.record.size);
    field.record.kind[0] = vectors ? FieldRecord::PaintedVector : FieldRecord::Painted;
    field.numbers = std::move(numbers);
    return field;
}

} // namespace

std::optional<SimulationField> SimulationField::of(const SimulationRow& row) {
    const bool expression = row.op == SimulationOp::FieldExpression;
    if (!expression && row.op != SimulationOp::PaintField) {
        return std::nullopt;
    }
    Hasher64 hasher;
    hasher.add(expression);
    hasher.addString(row.text);
    for (int i = 0; !expression && i < PaintFieldValues::Brush; ++i) {
        hasher.add(valueAt(row.values, i));
    }
    struct Known {
        std::uint64_t key;
        SimulationField field;
    };
    constexpr std::size_t MostKnown = 16;
    static std::mutex mutex;
    static std::list<Known> known; // front = used last
    const std::uint64_t key = hasher.value();
    SimulationField field;
    bool have = false;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto found = std::find_if(known.begin(), known.end(), [key](const Known& k) { return k.key == key; });
        if (found != known.end()) {
            known.splice(known.begin(), known, found);
            field = found->field;
            have = true;
        }
    }
    if (!have) {
        field = expression ? computed(row) : painted(row);
        const std::lock_guard<std::mutex> lock(mutex);
        known.push_front({key, field});
        if (known.size() > MostKnown) {
            known.pop_back();
        }
    }
    if (!field.numbers) {
        return std::nullopt;
    }
    if (expression) {
        for (int i = 0; i < 3; ++i) {
            field.record.origin[i] = valueAt(row.values, FieldExpressionValues::A + i);
        }
    }
    return field;
}

std::optional<SimulationField> SimulationField::wiredTo(const SimulationMoment& moment, std::int32_t consumer) {
    const std::int32_t field = consumer >= 0 ? moment.rows[static_cast<std::size_t>(consumer)].field : -1;
    return field >= 0 ? of(moment.rows[static_cast<std::size_t>(field)]) : std::nullopt;
}

Vec3 SimulationField::at(const FieldPlace& place) const {
    const std::vector<float>& values = numbers->distance.values;
    const Vec3 origin{record.origin[0], record.origin[1], record.origin[2]};
    if (record.kind[0] == FieldRecord::Computed) {
        return FieldProgram::run(values.data(), values.size(), place, origin);
    }
    return PaintedField::at(values.data(), origin, record.origin[3], record.size, isVector(), place.position);
}
float SimulationField::amountAt(const FieldPlace& place) const {
    const Vec3 value = at(place);
    return isVector() ? length(value) : value.x;
}
