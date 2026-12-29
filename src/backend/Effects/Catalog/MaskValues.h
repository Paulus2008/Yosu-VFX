#pragma once

#include <QString>

// Values of the mask nodes that are one shape with a centre (MaskEffects.cpp), by
// index: what the handles in the viewer and the windows of a grade change.
namespace MaskValues {

inline const QString Rectangle = QStringLiteral("mask.rectangle");
inline const QString Ellipse = QStringLiteral("mask.ellipse");
inline const QString Gradient = QStringLiteral("mask.gradient");

// Rectangle and ellipse.
enum Index : int { CenterX = 0, CenterY = 1, Width = 2, Height = 3, Rotation = 4, Feather = 5, Invert = 6, Opacity = 7 };
// A gradient has a centre too, but no size: its softness is its length.
enum GradientIndex : int { GradientRotation = 2, GradientLength = 3, GradientInvert = 4, GradientOpacity = 5 };

inline int rotationOf(const QString& id) { return id == Gradient ? static_cast<int>(GradientRotation) : static_cast<int>(Rotation); }
inline int featherOf(const QString& id) { return id == Gradient ? static_cast<int>(GradientLength) : static_cast<int>(Feather); }
inline int invertOf(const QString& id) { return id == Gradient ? static_cast<int>(GradientInvert) : static_cast<int>(Invert); }
inline int opacityOf(const QString& id) { return id == Gradient ? static_cast<int>(GradientOpacity) : static_cast<int>(Opacity); }
// How far the edge moves out; the ellipse has the kind of its distance before it.
inline int offsetOf(const QString& id) { return id == Ellipse ? 10 : 9; }

} // namespace MaskValues
