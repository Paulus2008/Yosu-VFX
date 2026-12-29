#pragma once

#include "TextSetting.h"

#include "backend/Scene3D/Model/TextShape.h"

#include <memory>

// The outlines of a text for the 3D module: curves as lines that stay within
// Tolerance of them. Glyphs that show nothing are left out.
namespace TextOutlines {
inline constexpr double Tolerance = 1.0 / 4096.0; // em
// Never null. From a cache; safe on any thread.
std::shared_ptr<const TextShape> of(const TextStyle& style);
} // namespace TextOutlines
