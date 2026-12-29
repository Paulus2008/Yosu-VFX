#include "ExtrudedText.h"

#include "Hash64.h"

#include "backend/Concurrency/Parallel.h"

#include <CDT.h>
#include <clipper2/clipper.h>

#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <mutex>
#include <unordered_map>

namespace {

using Clipper2Lib::Path64;
using Clipper2Lib::Paths64;
using Clipper2Lib::Point64;

constexpr double Grid = 1048576.0;        // steps per em
constexpr double ClosestPoints = 64.0 * 64.0; // squared, steps
constexpr double MiterLimit = 4.0;
constexpr double SmoothCosine = 0.82;     // edges that bend by less than 35 degrees look round
constexpr int RidgeSteps = 8;             // of a bevel where strokes close
constexpr std::size_t KeptTexts = 16;

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};
Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
double dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
Vec2 unit(Vec2 v) {
    const double length = std::hypot(v.x, v.y);
    return length > 0.0 ? Vec2{v.x / length, v.y / length} : Vec2{};
}

// Vertices of one zone of one glyph, in em around its origin, z in metres.
struct Part {
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uvs; // sides only: the others follow from the position
    std::vector<std::uint32_t> indices;
};
using Parts = std::array<Part, TextZoneCount>;

// A step of the bevel, `s` from the side (0) to the face (1): how far in and how
// high, both 0..1, and the slope there.
struct Step {
    double in = 0.0;
    double up = 0.0;
    double inSlope = 1.0;
    double upSlope = 1.0;
};
Step stepOf(BevelProfile profile, double s, bool towardsSide) {
    const double angle = s * std::acos(0.0);
    switch (profile) {
    case BevelProfile::Round: return {1.0 - std::cos(angle), std::sin(angle), std::sin(angle), std::cos(angle)};
    case BevelProfile::Concave: return {std::sin(angle), 1.0 - std::cos(angle), std::cos(angle), std::sin(angle)};
    case BevelProfile::Engraved: {
        const bool rising = s < 0.5 || (s == 0.5 && towardsSide);
        return {s, rising ? 2.0 * s : 2.0 - 2.0 * s, 1.0, rising ? 2.0 : -2.0};
    }
    case BevelProfile::Linear: break;
    }
    return {s, s, 1.0, 1.0};
}

Vec2 pointOf(const Point64& p) { return {static_cast<double>(p.x) / Grid, static_cast<double>(p.y) / Grid}; }

struct PointHash {
    std::size_t operator()(const Point64& p) const noexcept {
        return static_cast<std::size_t>((static_cast<std::uint64_t>(p.x) * 0x9E3779B97F4A7C15ULL) ^
                                        (static_cast<std::uint64_t>(p.y) * 0xC2B2AE3D27D4EB4FULL));
    }
};

// The outward normals of the two edges at a point of an outline.
struct Corner {
    Vec2 before;
    Vec2 after;
    bool smooth = false;
};
struct Ring {
    Paths64 paths;
    std::unordered_map<Point64, Corner, PointHash> corners;

    explicit Ring(const Paths64& outline) {
        // Offsets leave points a step apart, which float positions could not tell apart.
        for (const Path64& path : outline) {
            Path64 kept;
            for (const Point64& p : path) {
                if (kept.empty() || (Clipper2Lib::DistanceSqr(p, kept.back()) >= ClosestPoints && Clipper2Lib::DistanceSqr(p, kept.front()) >= ClosestPoints)) {
                    kept.push_back(p);
                }
            }
            if (kept.size() >= 3 && std::abs(Clipper2Lib::Area(kept)) >= ClosestPoints) {
                paths.push_back(std::move(kept));
            }
        }
        for (const Path64& path : paths) {
            const std::size_t count = path.size();
            const auto normal = [&](std::size_t i) {
                const Vec2 a = pointOf(path[i % count]);
                const Vec2 b = pointOf(path[(i + 1) % count]);
                return unit({b.y - a.y, a.x - b.x});
            };
            for (std::size_t i = 0; i < count; ++i) {
                const Vec2 before = normal(i + count - 1);
                const Vec2 after = normal(i);
                corners[path[i]] = {before, after, dot(before, after) > SmoothCosine};
            }
        }
    }
};

// The biggest distance from the middle of an edge of `outer` to `inner`: about
// the step between them, unless a stroke closed there.
bool closes(const Paths64& outer, const Paths64& inner, double step) {
    for (const Path64& path : outer) {
        for (std::size_t i = 0; i < path.size(); ++i) {
            const Vec2 a = pointOf(path[i]);
            const Vec2 b = pointOf(path[(i + 1) % path.size()]);
            const Vec2 middle{(a.x + b.x) / 2.0, (a.y + b.y) / 2.0};
            double nearest = 1e9;
            for (const Path64& other : inner) {
                for (std::size_t j = 0; j < other.size() && nearest > step * step; ++j) {
                    const Vec2 c = pointOf(other[j]);
                    const Vec2 d = pointOf(other[(j + 1) % other.size()]);
                    const Vec2 along{d.x - c.x, d.y - c.y};
                    const Vec2 to{middle.x - c.x, middle.y - c.y};
                    const double t = std::clamp(dot(to, along) / std::max(dot(along, along), 1e-18), 0.0, 1.0);
                    const Vec2 apart{to.x - t * along.x, to.y - t * along.y};
                    nearest = std::min(nearest, dot(apart, apart));
                }
            }
            if (nearest > 1.5 * 1.5 * step * step) {
                return true;
            }
        }
    }
    return false;
}

// Constrained Delaunay: every point of the outlines is a corner of a triangle, no
// other is, so neighbours fit without a gap. Holes are what lies inside an odd
// number of outlines. Empty if the outlines cross.
std::vector<std::array<Point64, 3>> trianglesOf(const Paths64& area) {
    std::vector<Point64> points;
    std::vector<CDT::Edge> edges;
    std::unordered_map<Point64, CDT::VertInd, PointHash> known;
    for (const Path64& path : area) {
        std::vector<CDT::VertInd> loop;
        for (const Point64& p : path) {
            const auto [entry, made] = known.try_emplace(p, static_cast<CDT::VertInd>(points.size()));
            if (made) {
                points.push_back(p);
            }
            loop.push_back(entry->second);
        }
        for (std::size_t i = 0; i < loop.size(); ++i) {
            edges.emplace_back(loop[i], loop[(i + 1) % loop.size()]);
        }
    }
    std::vector<std::array<Point64, 3>> triangles;
    if (points.size() < 3) {
        return triangles;
    }
    try {
        CDT::Triangulation<double> net(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::NotAllowed, 0.0);
        net.insertVertices(points.begin(), points.end(), [](const Point64& p) { return static_cast<double>(p.x); },
                           [](const Point64& p) { return static_cast<double>(p.y); });
        net.insertEdges(edges);
        net.eraseOuterTrianglesAndHoles();
        triangles.reserve(net.triangles.size());
        for (const CDT::Triangle& t : net.triangles) {
            triangles.push_back({points[t.vertices[0]], points[t.vertices[1]], points[t.vertices[2]]});
        }
    } catch (const std::exception&) {
        triangles.clear();
    }
    return triangles;
}

// Front and back of one zone at once: the back is the front in the mirror z = 0.
class MirroredPart final {
public:
    explicit MirroredPart(Part* part) : part_(part) {}

    std::uint32_t vertex(const Point64& p, double z, const Vec3& normal, int kind) {
        const auto [entry, made] = known_.try_emplace(std::make_tuple(p.x, p.y, kind), static_cast<std::uint32_t>(part_->positions.size()));
        if (made) {
            const Vec2 at = pointOf(p);
            const Vec3 position{static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(z)};
            part_->positions.push_back(position);
            part_->positions.push_back({position.x, position.y, -position.z});
            part_->normals.push_back(normal);
            part_->normals.push_back({normal.x, normal.y, -normal.z});
        }
        return entry->second;
    }
    void triangle(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        part_->indices.insert(part_->indices.end(), {a, b, c, a + 1, c + 1, b + 1});
    }

private:
    Part* part_;
    std::map<std::tuple<std::int64_t, std::int64_t, int>, std::uint32_t> known_;
};

bool addFace(const Ring& ring, double z, Part* front) {
    const std::vector<std::array<Point64, 3>> triangles = trianglesOf(ring.paths);
    if (triangles.empty()) {
        return ring.paths.empty();
    }
    MirroredPart part(front);
    for (const auto& t : triangles) {
        std::array<std::uint32_t, 3> v{};
        for (std::size_t k = 0; k < 3; ++k) {
            v[k] = part.vertex(t[k], z, {0.0F, 0.0F, 1.0F}, 0);
        }
        part.triangle(v[0], v[1], v[2]);
    }
    return true;
}

// The area between two outlines, `inner` further in.
bool addBand(const Ring& outer, const Ring& inner, const Step& from, const Step& to, double zOuter, double zInner, double width,
             double height, Part* bevel) {
    Paths64 area = outer.paths;
    for (Path64 path : inner.paths) {
        std::reverse(path.begin(), path.end());
        area.push_back(std::move(path));
    }
    const std::vector<std::array<Point64, 3>> triangles = trianglesOf(area);
    if (triangles.empty()) {
        return false;
    }
    MirroredPart part(bevel);
    for (const auto& t : triangles) {
        std::array<const Corner*, 3> corners{};
        std::array<bool, 3> inside{};
        Vec2 facing; // which way the edges it leans on look
        for (std::size_t k = 0; k < 3; ++k) {
            const auto found = outer.corners.find(t[k]);
            inside[k] = found == outer.corners.end();
            const auto other = inner.corners.find(t[k]);
            if (inside[k] && other == inner.corners.end()) {
                return false;
            }
            corners[k] = inside[k] ? &other->second : &found->second;
        }
        const bool flat = inside[0] == inside[1] && inside[1] == inside[2];
        for (std::size_t k = 0; k < 3; ++k) {
            const std::size_t next = (k + 1) % 3;
            if (inside[k] == inside[next]) { // an edge of an outline
                const Vec2 a = pointOf(t[k]);
                const Vec2 b = pointOf(t[next]);
                const double sign = inside[k] ? -1.0 : 1.0;
                facing = unit({sign * (b.y - a.y), sign * (a.x - b.x)});
            }
        }
        std::array<std::uint32_t, 3> v{};
        for (std::size_t k = 0; k < 3; ++k) {
            const Step& step = inside[k] ? to : from;
            const double z = inside[k] ? zInner : zOuter;
            Vec3 normal{0.0F, 0.0F, 1.0F};
            int kind = 3;
            if (!flat) {
                const Corner& corner = *corners[k];
                kind = corner.smooth ? 2 : dot(corner.before, facing) >= dot(corner.after, facing) ? 0 : 1;
                const Vec2 out = corner.smooth ? unit(corner.before + corner.after) : kind == 0 ? corner.before : corner.after;
                const double lean = step.upSlope * height;
                normal = normalized({static_cast<float>(out.x * lean), static_cast<float>(out.y * lean), static_cast<float>(step.inSlope * width)});
            }
            v[k] = part.vertex(t[k], z, normal, kind + (inside[k] ? 4 : 0));
        }
        part.triangle(v[0], v[1], v[2]);
    }
    return true;
}

void addSides(const Ring& ring, double z, double size, Part* sides) {
    for (const Path64& path : ring.paths) {
        double along = 0.0;
        for (std::size_t i = 0; i < path.size(); ++i) {
            const Point64& a = path[i];
            const Point64& b = path[(i + 1) % path.size()];
            const Vec2 pa = pointOf(a);
            const Vec2 pb = pointOf(b);
            const Vec2 edge = ring.corners.at(a).after;
            const auto normalAt = [&](const Corner& corner) {
                const Vec2 n = corner.smooth ? unit(corner.before + corner.after) : edge;
                return Vec3{static_cast<float>(n.x), static_cast<float>(n.y), 0.0F};
            };
            const double length = std::hypot(pb.x - pa.x, pb.y - pa.y);
            const auto first = static_cast<std::uint32_t>(sides->positions.size());
            for (const auto& [p, corner, u] : {std::tuple{pa, &ring.corners.at(a), along}, std::tuple{pb, &ring.corners.at(b), along + length}}) {
                for (const double height : {-z, z}) {
                    sides->positions.push_back({static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(height)});
                    sides->normals.push_back(normalAt(*corner));
                    sides->uvs.push_back({u, (height + z) / size});
                }
            }
            sides->indices.insert(sides->indices.end(), {first, first + 2, first + 3, first, first + 3, first + 1});
            along += length;
        }
    }
}

Paths64 outlineOf(const TextShape& shape, const TextShape::Glyph& glyph) {
    Paths64 paths;
    for (std::uint32_t contour = glyph.firstContour; contour < glyph.firstContour + glyph.contours; ++contour) {
        Path64 path;
        for (std::size_t p = shape.contourStart(contour); p < shape.contourEnds[contour]; ++p) {
            path.emplace_back(std::llround(static_cast<double>(shape.points[p * 2]) * Grid), std::llround(static_cast<double>(shape.points[p * 2 + 1]) * Grid));
        }
        paths.push_back(std::move(path));
    }
    // Outlines one way, holes the other, nothing twice.
    return Clipper2Lib::Union(paths, Clipper2Lib::FillRule::NonZero);
}

// `bevel` false: straight edges (nothing else fits the outline).
bool build(const Paths64& outline, const TextExtrusion& e, bool withBevel, Parts* parts) {
    *parts = {};
    const double size = std::max(1e-6, static_cast<double>(e.size));
    const double half = std::max(0.0, static_cast<double>(e.depth) / 2.0);
    const auto setBack = [&outline](double by) { // em
        return Clipper2Lib::InflatePaths(outline, -by * Grid, Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon, MiterLimit);
    };
    double width = withBevel && half > 0.0 ? std::max(0.0, static_cast<double>(e.bevel)) : 0.0;
    if (width > 0.0 && setBack(width / size).empty()) {
        // Wider than any stroke: as wide as the widest one bears.
        double fits = 0.0;
        double tooWide = width;
        for (int i = 0; i < 12; ++i) {
            const double middle = 0.5 * (fits + tooWide);
            (setBack(middle / size).empty() ? tooWide : fits) = middle;
        }
        width = fits;
    }
    const double height = std::min(width, half);
    Ring ring(outline); // the one reached
    double z = half - height;
    if (half > 0.0 && z > 0.0) {
        addSides(ring, z, size, &(*parts)[static_cast<std::size_t>(TextZone::Sides)]);
    }
    if (width > 0.0) {
        int bands = std::clamp(e.subdivisions, 1, TextExtrusion::MostSubdivisions);
        if (e.profile == BevelProfile::Engraved) {
            bands += bands % 2; // the rim is on a step
        }
        const auto ringAt = [&](double in) { return setBack(in * width / size); };
        // A step whose outline would touch the one before it is left out: the next
        // one, further away, joins on.
        double reached = 0.0;
        for (int band = 1; band <= bands && !ring.paths.empty(); ++band) {
            const double start = static_cast<double>(band - 1) / bands;
            const double end = static_cast<double>(band) / bands;
            const Paths64 next = ringAt(stepOf(e.profile, end, true).in);
            const double step = (stepOf(e.profile, end, true).in - stepOf(e.profile, reached, true).in) * width / size;
            const int pieces = closes(ring.paths, next, step) ? RidgeSteps : 1;
            for (int piece = 1; piece <= pieces && !ring.paths.empty(); ++piece) {
                const double at = piece == pieces ? end : start + (end - start) * piece / pieces;
                const Step to = stepOf(e.profile, at, true);
                const double zNext = half - height + to.up * height;
                Ring inner(piece == pieces ? next : ringAt(to.in));
                if (addBand(ring, inner, stepOf(e.profile, reached, false), to, z, zNext, width, height,
                            &(*parts)[static_cast<std::size_t>(TextZone::Bevel)])) {
                    ring = std::move(inner);
                    reached = at;
                    z = zNext;
                }
            }
        }
    }
    return addFace(ring, z, &(*parts)[static_cast<std::size_t>(TextZone::Front)]);
}

MeshHandle meshOf(const TextShape& shape, const TextExtrusion& e, const std::vector<const Parts*>& glyphs, std::size_t first, std::size_t count,
                  std::size_t zone) {
    auto mesh = std::make_shared<MeshData>();
    const float wide = std::max(shape.right - shape.left, 1e-6F);
    const float high = std::max(shape.top - shape.bottom, 1e-6F);
    std::size_t vertices = 0;
    std::size_t indices = 0;
    for (std::size_t g = first; g < first + count; ++g) {
        vertices += (*glyphs[g])[zone].positions.size();
        indices += (*glyphs[g])[zone].indices.size();
    }
    if (indices == 0) {
        return nullptr;
    }
    mesh->positions.reserve(vertices * 3);
    mesh->normals.reserve(vertices * 3);
    mesh->uvs.reserve(vertices * 2);
    mesh->indices.reserve(indices);
    for (std::size_t g = first; g < first + count; ++g) {
        const Part& part = (*glyphs[g])[zone];
        const TextShape::Glyph& glyph = shape.glyphs[g];
        const auto base = static_cast<std::uint32_t>(mesh->positions.size() / 3);
        for (std::size_t v = 0; v < part.positions.size(); ++v) {
            const float x = part.positions[v].x + glyph.x;
            const float y = part.positions[v].y + glyph.y;
            mesh->positions.insert(mesh->positions.end(), {x * e.size, y * e.size, part.positions[v].z});
            mesh->normals.insert(mesh->normals.end(), {part.normals[v].x, part.normals[v].y, part.normals[v].z});
            if (part.uvs.empty()) {
                mesh->uvs.insert(mesh->uvs.end(), {(x - shape.left) / wide, (y - shape.bottom) / high});
            } else {
                mesh->uvs.insert(mesh->uvs.end(), {static_cast<float>(part.uvs[v].x), static_cast<float>(part.uvs[v].y)});
            }
        }
        for (const std::uint32_t index : part.indices) {
            mesh->indices.push_back(base + index);
        }
    }
    mesh->finalize();
    return mesh;
}

std::vector<TextSolid> solidsOf(const TextShape& shape, const TextExtrusion& e, bool joined) {
    // Each outline once, however often its letter is there.
    std::map<std::uint32_t, int> places;
    std::vector<const TextShape::Glyph*> letters;
    for (const TextShape::Glyph& glyph : shape.glyphs) {
        if (places.try_emplace(glyph.firstContour, static_cast<int>(letters.size())).second) {
            letters.push_back(&glyph);
        }
    }
    std::vector<Parts> made(letters.size());
    parallelFor(static_cast<int>(letters.size()), [&](int begin, int end) {
        for (int i = begin; i < end; ++i) {
            const auto letter = static_cast<std::size_t>(i);
            const Paths64 outline = outlineOf(shape, *letters[letter]);
            if (!build(outline, e, true, &made[letter]) && !build(outline, e, false, &made[letter])) {
                made[letter] = {};
            }
        }
    }, 1);
    std::vector<const Parts*> glyphs;
    glyphs.reserve(shape.glyphs.size());
    for (const TextShape::Glyph& glyph : shape.glyphs) {
        glyphs.push_back(&made[static_cast<std::size_t>(places.at(glyph.firstContour))]);
    }
    std::vector<TextSolid> solids(glyphs.empty() ? 0 : joined ? 1 : glyphs.size());
    parallelFor(static_cast<int>(solids.size()), [&](int begin, int end) {
        for (int i = begin; i < end; ++i) {
            const auto at = static_cast<std::size_t>(i);
            Vec3 low{1e30F, 1e30F, 1e30F};
            Vec3 high{-1e30F, -1e30F, -1e30F};
            for (std::size_t zone = 0; zone < TextZoneCount; ++zone) {
                solids[at].zones[zone] = meshOf(shape, e, glyphs, at, joined ? glyphs.size() : 1, zone);
                if (const MeshHandle& mesh = solids[at].zones[zone]) {
                    low = {std::min(low.x, mesh->boundsMin.x), std::min(low.y, mesh->boundsMin.y), 0.0F};
                    high = {std::max(high.x, mesh->boundsMax.x), std::max(high.y, mesh->boundsMax.y), 0.0F};
                }
            }
            solids[at].centre = low.x <= high.x ? (low + high) * 0.5F : Vec3();
        }
    }, 4);
    return solids;
}

} // namespace

ExtrudedText::Solids ExtrudedText::of(const TextShape& shape, const TextExtrusion& extrusion, bool joined) {
    struct Entry {
        std::uint64_t key;
        Solids solids;
    };
    static std::mutex mutex;
    static std::list<Entry> recent; // the last used first
    Hasher64 hasher(shape.hash);
    hasher.add(extrusion.size);
    hasher.add(extrusion.depth);
    hasher.add(extrusion.bevel);
    hasher.add(extrusion.profile);
    hasher.add(extrusion.subdivisions);
    hasher.add(joined);
    const std::uint64_t key = hasher.value();
    const auto find = [key] {
        const auto found = std::find_if(recent.begin(), recent.end(), [key](const Entry& each) { return each.key == key; });
        if (found == recent.end()) {
            return Solids();
        }
        recent.splice(recent.begin(), recent, found);
        return recent.front().solids;
    };
    {
        const std::lock_guard<std::mutex> lock(mutex);
        if (Solids known = find()) {
            return known;
        }
    }
    auto made = std::make_shared<const std::vector<TextSolid>>(solidsOf(shape, extrusion, joined));
    const std::lock_guard<std::mutex> lock(mutex);
    if (Solids known = find()) {
        return known; // another thread was faster
    }
    recent.push_front({key, made});
    if (recent.size() > KeptTexts) {
        recent.pop_back();
    }
    return made;
}
