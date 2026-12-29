#pragma once

#include "TemplateGraphs.h"

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Text/TextProgram.h"

#include <algorithm>

// What several files of templates build with.
namespace TemplateParts {

using TemplateGraphs::tr;
using Box = GraphWriter::Box;

inline constexpr int Picture = EffectStack::MediaIn;
inline constexpr GraphWriter::Rgb Accent{1.0F, 0.42F, 0.05F};

// A mask that opens from its left edge.
void openRight(GraphWriter& w, int mask, const Box& box, double from, double to);
// A line from the left whose letters rise into place.
int written(GraphWriter& w, int below, const QString& text, float size, float x, float y, double from, GraphWriter::Values values = {});
// A text by itself, for what changes it before it goes over the picture (an open
// Background would be the picture).
int alone(GraphWriter& w, int text);
// Render 3D of `scene` through `camera`; without lights the scene lights itself.
int shoot(GraphWriter& w, int scene, int camera, std::initializer_list<int> lights, int background, GraphWriter::Values values = {});
// Two scenes as one.
int both(GraphWriter& w, int first, int second);
// What the water mirrors: a sky that is bright above, over a dark horizon.
int sky(GraphWriter& w, const GraphWriter::Rgb& above, const GraphWriter::Rgb& below, float intensity);
// The size of film grain, within what the node takes.
inline float grain(const GraphWriter& w, float size) { return std::clamp(w.pixels(size), 1.0F, 8.0F); }

} // namespace TemplateParts
