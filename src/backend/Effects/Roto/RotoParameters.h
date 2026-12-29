#pragma once

#include <QString>

// Value layout of the Roto node (catalog: Library/MaskEffects.cpp) and the ids
// of the nodes that hold a RotoDocument.
namespace RotoValues {

inline const QString Shapes = QStringLiteral("mask.bezier");
inline const QString Paint = QStringLiteral("composite.rotopaint");

enum Index : int { Feather = 0, Invert = 1, Opacity = 2, Antialias = 3, StrokeWidth = 4, MotionBlur = 5, Samples = 6, Shutter = 7, Offset = 8 };

} // namespace RotoValues
