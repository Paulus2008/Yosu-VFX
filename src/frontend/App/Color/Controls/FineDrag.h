#pragma once

#include <Qt>

// One rule for every drag of the Color page (slider, value field, wheel):
// with Shift held the value moves at a tenth of the normal speed.
namespace FineDrag {

inline constexpr double FineFactor = 0.1;

inline double scale(Qt::KeyboardModifiers modifiers) {
    return modifiers.testFlag(Qt::ShiftModifier) ? FineFactor : 1.0;
}

} // namespace FineDrag
