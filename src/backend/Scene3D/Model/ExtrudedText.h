#pragma once

#include "MeshData.h"
#include "TextShape.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Outlines with a thickness: closed meshes with bevelled edges, front at +Z.
//
// The front face is the outline set back by the bevel (exact polygon offsets,
// Clipper2), the bevel a stack of such outlines at the heights of its profile
// with a Delaunay triangulation between them, so thin strokes whose bevels meet
// close to a ridge instead of crossing. All parts share the positions of their
// borders bit for bit: together they enclose a volume without a gap.
enum class BevelProfile : std::uint8_t {
    Linear = 0,
    Round = 1,   // a quarter circle outwards
    Concave = 2, // a quarter circle inwards
    Engraved = 3 // up to a rim and down again: the face lies sunk
};
inline constexpr int BevelProfileCount = 4;

struct TextExtrusion {
    static constexpr int MostSubdivisions = 32;

    float size = 1.0F;   // metres per em
    float depth = 0.2F;  // metres, centred on z = 0
    float bevel = 0.02F; // width, metres; as high, but at most half the depth
    BevelProfile profile = BevelProfile::Round;
    int subdivisions = 4;
};

// The parts that wear a material of their own.
enum class TextZone : std::uint8_t { Front = 0, Bevel = 1, Sides = 2 };
inline constexpr std::size_t TextZoneCount = 3;

struct TextSolid {
    std::array<MeshHandle, TextZoneCount> zones; // null = nothing there
    Vec3 centre;                                 // of its box: what a letter turns about
};

// UVs: front and bevel lie in the box of the whole text (0..1, top row at 1),
// sides run along the outline and through the depth, in em.
namespace ExtrudedText {
using Solids = std::shared_ptr<const std::vector<TextSolid>>;
// One solid per glyph of `shape`, or (`joined`) one for all of them. From a
// cache of the last used; safe on any thread, never null.
Solids of(const TextShape& shape, const TextExtrusion& extrusion, bool joined);
} // namespace ExtrudedText
