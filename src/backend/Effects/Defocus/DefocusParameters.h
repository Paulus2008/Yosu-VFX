#pragma once

#include <QString>

// Value layout of ZDefocus (catalog: Library/DefocusEffects.cpp).
namespace DefocusValues {

inline const QString Id = QStringLiteral("blur.zdefocus");

enum Index : int {
    Convention = 0, // DefocusProgram::Depth
    Near = 1,
    Far = 2,
    FocalPlane = 3,
    DepthOfField = 4,
    Size = 5,
    MaximumBlur = 6,
    Shape = 7,
    Blades = 8,
    Curvature = 9,
    Rotation = 10,
    Squeeze = 11,
    CatsEye = 12,
    Gain = 13,
    Threshold = 14,
    Count = 15
};

} // namespace DefocusValues
