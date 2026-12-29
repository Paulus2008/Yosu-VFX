#include "RigidSolid.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <CDT.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <unordered_map>

namespace {

constexpr std::size_t MostHullPoints = 96;
constexpr std::uint32_t None = std::numeric_limits<std::uint32_t>::max();

// The same numbers on every machine.
class Random final {
public:
    explicit Random(std::uint64_t seed) : state_(scrambled(seed + 1)) {}
    float next() { // 0 .. 1
        state_ += 0x9E3779B97F4A7C15ULL;
        return static_cast<float>(scrambled(state_) >> 40) / 16777216.0F;
    }
    Vec3 inBall() {
        const float z = 1.0F - 2.0F * next();
        const float r = std::sqrt(std::max(1.0F - z * z, 0.0F));
        const float phi = 6.2831853F * next();
        return {r * std::cos(phi), r * std::sin(phi), z};
    }

private:
    static std::uint64_t scrambled(std::uint64_t z) {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    std::uint64_t state_;
};

struct Corner {
    std::uint32_t at = 0; // of Soup::at
    Vec3 normal;
    float u = 0.0F;
    float v = 0.0F;
};
struct Face { // a convex polygon
    std::int32_t part = 0; // of the outside; else the piece on the other side, less 2
    std::uint32_t first = 0;
    std::uint32_t count = 0;
};
std::int32_t wallTo(std::int32_t other) { return -other - 2; }
std::int32_t behindWall(std::int32_t part) { return -part - 2; }

// Polygons that share their corners: where the surface is closed, every edge has two.
struct Soup {
    std::vector<Vec3> at;
    std::vector<Corner> corners;
    std::vector<Face> faces;
    void clear() {
        at.clear();
        corners.clear();
        faces.clear();
    }
};

struct Plane { // what is beyond it goes
    Vec3 normal;
    double offset = 0.0;
    std::int32_t part = 0; // of the wall in it
};

class Cutter final {
public:
    // Points nearer than `weld` become one: no slivers, and what was closed stays closed.
    Cutter(float uvScale, float weld) : uvScale_(uvScale), weld_(weld) {}

    // False: nothing of `in` lies beyond the plane, `out` is untouched.
    bool cut(const Soup& in, const Plane& plane, Soup* out) {
        beyond_.resize(in.at.size());
        std::size_t gone = 0;
        for (std::size_t i = 0; i < in.at.size(); ++i) {
            beyond_[i] = heightOf(in.at[i], plane);
            gone += beyond_[i] > 0.0 ? 1U : 0U; // on the plane is not beyond it: every cut crosses an edge
        }
        if (gone == 0) {
            return false;
        }
        out->clear();
        if (gone == in.at.size()) {
            return true;
        }
        moved_.assign(in.at.size(), None);
        crossings_.clear();
        rim_.clear();
        onPlane_.clear();
        for (const Face& face : in.faces) {
            clip(in, face, out);
        }
        weld(out);
        close(plane, out);
        return true;
    }

private:
    static double heightOf(const Vec3& p, const Plane& plane) {
        return static_cast<double>(p.x) * plane.normal.x + static_cast<double>(p.y) * plane.normal.y + static_cast<double>(p.z) * plane.normal.z - plane.offset;
    }
    std::uint32_t kept(const Soup& in, std::uint32_t at, Soup* out) {
        if (moved_[at] == None) {
            moved_[at] = static_cast<std::uint32_t>(out->at.size());
            if (beyond_[at] > -weld_) {
                onPlane_.push_back(moved_[at]);
            }
            out->at.push_back(in.at[at]);
        }
        return moved_[at];
    }
    void clip(const Soup& in, const Face& face, Soup* out) {
        const Corner* corners = in.corners.data() + face.first;
        const auto isGone = [&](std::uint32_t i) { return beyond_[corners[i].at] > 0.0; };
        std::uint32_t gone = 0;
        for (std::uint32_t i = 0; i < face.count; ++i) {
            gone += isGone(i) ? 1U : 0U;
        }
        if (gone == face.count) {
            return;
        }
        Face made{face.part, static_cast<std::uint32_t>(out->corners.size()), 0};
        leaves_.clear();
        enters_.clear();
        for (std::uint32_t i = 0; i < face.count; ++i) {
            const Corner& a = corners[i];
            if (!isGone(i)) {
                Corner stays = a;
                stays.at = kept(in, a.at, out);
                out->corners.push_back(stays);
            }
            const std::uint32_t j = (i + 1) % face.count;
            if (gone > 0 && isGone(i) != isGone(j)) {
                const Corner crossing = crossingOf(in, a, corners[j], out);
                out->corners.push_back(crossing);
                (isGone(j) ? leaves_ : enters_).push_back({crossing.at, i});
            }
        }
        made.count = static_cast<std::uint32_t>(out->corners.size()) - made.first;
        out->faces.push_back(made);
        // Along the plane from where it leaves to where it enters again; the wall the other way.
        for (std::size_t i = 0; i < leaves_.size(); ++i) {
            const auto after = std::find_if(enters_.begin(), enters_.end(), [&](const auto& e) { return e.second > leaves_[i].second; });
            rim_.emplace_back((after == enters_.end() ? enters_.front() : *after).first, leaves_[i].first);
        }
    }
    void weld(Soup* out) {
        const auto byX = [out](std::uint32_t a, std::uint32_t b) { return std::make_pair(out->at[a].x, a) < std::make_pair(out->at[b].x, b); };
        std::sort(onPlane_.begin(), onPlane_.end(), byX);
        welded_.resize(out->at.size());
        for (std::uint32_t i = 0; i < welded_.size(); ++i) {
            welded_[i] = i;
        }
        const auto rootOf = [this](std::uint32_t i) {
            while (welded_[i] != i) {
                i = welded_[i];
            }
            return i;
        };
        bool any = false;
        for (std::size_t i = 0; i < onPlane_.size(); ++i) {
            const Vec3& p = out->at[onPlane_[i]];
            for (std::size_t j = i + 1; j < onPlane_.size() && out->at[onPlane_[j]].x - p.x <= weld_; ++j) {
                if (length(out->at[onPlane_[j]] - p) <= weld_) {
                    const std::uint32_t a = rootOf(onPlane_[i]);
                    const std::uint32_t b = rootOf(onPlane_[j]);
                    welded_[std::max(a, b)] = std::min(a, b);
                    any = true;
                }
            }
        }
        if (any) {
            std::size_t corners = 0;
            std::size_t faces = 0;
            for (const Face& face : out->faces) { // without the edges that are points now
                Face made{face.part, static_cast<std::uint32_t>(corners), 0};
                for (std::uint32_t i = 0; i < face.count; ++i) {
                    Corner corner = out->corners[face.first + i];
                    corner.at = rootOf(corner.at);
                    if (corners == made.first || out->corners[corners - 1].at != corner.at) {
                        out->corners[corners++] = corner;
                    }
                }
                while (corners > made.first + 1 && out->corners[corners - 1].at == out->corners[made.first].at) {
                    --corners;
                }
                made.count = static_cast<std::uint32_t>(corners) - made.first;
                if (made.count < 3) {
                    corners = made.first;
                } else {
                    out->faces[faces++] = made;
                }
            }
            out->corners.resize(corners);
            out->faces.resize(faces);
            for (auto& [from, to] : rim_) {
                from = rootOf(from);
                to = rootOf(to);
            }
        }
        // What runs both ways encloses nothing.
        std::sort(rim_.begin(), rim_.end());
        std::vector<std::pair<std::uint32_t, std::uint32_t>>& rim = rim_;
        rimKept_.clear();
        for (std::size_t i = 0, j = 0; i < rim.size(); i = j) {
            for (j = i; j < rim.size() && rim[j] == rim[i]; ++j) {
            }
            const auto back = std::equal_range(rim.begin(), rim.end(), std::make_pair(rim[i].second, rim[i].first));
            const auto others = static_cast<std::size_t>(back.second - back.first);
            if (rim[i].first != rim[i].second) {
                for (std::size_t n = others; n < j - i; ++n) {
                    rimKept_.push_back(rim[i]);
                }
            }
        }
        rim_.swap(rimKept_);
    }
    // Both faces at an edge find the same point.
    Corner crossingOf(const Soup& in, const Corner& a, const Corner& b, Soup* out) {
        const std::uint32_t low = std::min(a.at, b.at);
        const std::uint32_t high = std::max(a.at, b.at);
        const double t = beyond_[low] / (beyond_[low] - beyond_[high]);
        const auto [known, made] = crossings_.try_emplace(static_cast<std::uint64_t>(low) << 32U | high, static_cast<std::uint32_t>(out->at.size()));
        if (made) {
            const Vec3& p = in.at[low];
            const Vec3& q = in.at[high];
            const auto between = [t](float x, float y) { return static_cast<float>(x + (static_cast<double>(y) - x) * t); };
            onPlane_.push_back(static_cast<std::uint32_t>(out->at.size()));
            out->at.push_back({between(p.x, q.x), between(p.y, q.y), between(p.z, q.z)});
        }
        const float share = static_cast<float>(a.at == low ? t : 1.0 - t);
        Corner corner;
        corner.at = known->second;
        corner.normal = normalized(a.normal * (1.0F - share) + b.normal * share);
        corner.u = a.u + (b.u - a.u) * share;
        corner.v = a.v + (b.v - a.v) * share;
        return corner;
    }

    // The wall: what the loops of the cut enclose. An open surface leaves none.
    void close(const Plane& plane, Soup* out) {
        const Vec3 u = normalized(cross(std::abs(plane.normal.y) < 0.9F ? Vec3{0.0F, 1.0F, 0.0F} : Vec3{1.0F, 0.0F, 0.0F}, plane.normal));
        const Vec3 v = cross(plane.normal, u);
        if (rim_.size() < 3) {
            return;
        }
        const auto add = [&](const std::uint32_t* corners, std::size_t count) {
            out->faces.push_back({plane.part, static_cast<std::uint32_t>(out->corners.size()), static_cast<std::uint32_t>(count)});
            for (std::size_t i = 0; i < count; ++i) {
                const Vec3& p = out->at[corners[i]];
                out->corners.push_back({corners[i], plane.normal, dot(p, u) * uvScale_, dot(p, v) * uvScale_});
            }
        };
        if (oneLoop() && isConvex(*out, loop_, u, v)) {
            add(loop_.data(), loop_.size());
        } else {
            triangulate(u, v, out, add);
        }
    }
    bool oneLoop() { // the rim, into loop_
        loop_.clear();
        std::uint32_t at = rim_.front().first;
        do {
            const auto next = std::lower_bound(rim_.begin(), rim_.end(), std::make_pair(at, 0U));
            if (next == rim_.end() || next->first != at) {
                return false;
            }
            loop_.push_back(at);
            at = next->second;
        } while (at != rim_.front().first && loop_.size() <= rim_.size());
        return loop_.size() == rim_.size();
    }
    static bool isConvex(const Soup& soup, const std::vector<std::uint32_t>& loop, const Vec3& u, const Vec3& v) {
        const Vec3& origin = soup.at[loop[0]];
        const auto place = [&](std::size_t i) {
            const Vec3 p = soup.at[loop[i % loop.size()]] - origin;
            return CDT::V2d<double>(dot(p, u), dot(p, v));
        };
        double turned = 0.0;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const auto a = place(i);
            const auto b = place(i + 1);
            const auto c = place(i + 2);
            const double x0 = b.x - a.x, y0 = b.y - a.y, x1 = c.x - b.x, y1 = c.y - b.y;
            const double bend = x0 * y1 - y0 * x1;
            if (bend < -1e-4 * std::sqrt((x0 * x0 + y0 * y0) * (x1 * x1 + y1 * y1)) - 1e-14) {
                return false;
            }
            turned += std::atan2(bend, x0 * x1 + y0 * y1);
        }
        return turned < 9.0; // once round, not twice
    }
    template <typename Add>
    void triangulate(const Vec3& u, const Vec3& v, Soup* out, const Add& add) {
        const Vec3 origin = out->at[rim_.front().first];
        std::vector<CDT::V2d<double>> points;
        std::vector<std::uint32_t> owners;
        std::vector<CDT::Edge> edges;
        std::unordered_map<std::uint32_t, CDT::VertInd> known;
        const auto pointOf = [&](std::uint32_t corner) {
            const auto [entry, made] = known.try_emplace(corner, static_cast<CDT::VertInd>(points.size()));
            if (made) {
                const Vec3 p = out->at[corner] - origin;
                points.emplace_back(dot(p, u), dot(p, v));
                owners.push_back(corner);
            }
            return entry->second;
        };
        for (const auto& [from, to] : rim_) {
            const CDT::VertInd a = pointOf(from);
            edges.emplace_back(a, pointOf(to));
        }
        try {
            CDT::Triangulation<double> net(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::TryResolve, 0.0);
            net.insertVertices(points);
            net.insertEdges(edges);
            net.eraseOuterTrianglesAndHoles();
            for (std::size_t i = owners.size(); i < net.vertices.size(); ++i) { // where loops crossed
                owners.push_back(static_cast<std::uint32_t>(out->at.size()));
                out->at.push_back(origin + u * static_cast<float>(net.vertices[i].x) + v * static_cast<float>(net.vertices[i].y));
            }
            for (const CDT::Triangle& t : net.triangles) {
                const std::uint32_t corners[3] = {owners[t.vertices[0]], owners[t.vertices[1]], owners[t.vertices[2]]};
                add(corners, 3);
            }
        } catch (const std::exception&) {
            return; // no wall here; the piece stays open
        }
    }

    float uvScale_;
    float weld_;
    std::vector<double> beyond_;
    std::vector<std::uint32_t> moved_;
    std::unordered_map<std::uint64_t, std::uint32_t> crossings_;
    std::vector<std::uint32_t> onPlane_;
    std::vector<std::uint32_t> welded_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> rim_; // edges round the wall, sorted
    std::vector<std::pair<std::uint32_t, std::uint32_t>> rimKept_;
    std::vector<std::uint32_t> loop_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> leaves_; // point, edge of the face
    std::vector<std::pair<std::uint32_t, std::uint32_t>> enters_;
};

// Vertices that lie on each other become one corner.
Soup soupOf(const RigidSolid& whole) {
    Soup soup;
    const MeshData& mesh = *whole.mesh;
    const float cell = std::max(length(mesh.boundsMax - mesh.boundsMin) * 2e-6F, 1e-9F);
    std::unordered_multimap<std::uint64_t, std::uint32_t> grid;
    grid.reserve(mesh.vertexCount());
    const auto cellOf = [&](const Vec3& p, int axis) {
        const float value = axis == 0 ? p.x - mesh.boundsMin.x : axis == 1 ? p.y - mesh.boundsMin.y : p.z - mesh.boundsMin.z;
        return static_cast<std::int64_t>(std::floor(value / cell));
    };
    const auto keyOf = [](std::int64_t x, std::int64_t y, std::int64_t z) {
        return static_cast<std::uint64_t>(x) * 73856093ULL ^ static_cast<std::uint64_t>(y) * 19349663ULL ^ static_cast<std::uint64_t>(z) * 83492791ULL;
    };
    std::vector<std::uint32_t> owner(mesh.vertexCount());
    for (std::size_t i = 0; i < owner.size(); ++i) {
        const Vec3 p{mesh.positions[i * 3], mesh.positions[i * 3 + 1], mesh.positions[i * 3 + 2]};
        const std::int64_t x = cellOf(p, 0), y = cellOf(p, 1), z = cellOf(p, 2);
        std::uint32_t found = None;
        for (int n = 0; n < 27 && found == None; ++n) {
            const auto range = grid.equal_range(keyOf(x + n % 3 - 1, y + n / 3 % 3 - 1, z + n / 9 - 1));
            for (auto it = range.first; it != range.second && found == None; ++it) {
                found = length(soup.at[it->second] - p) <= cell ? it->second : None;
            }
        }
        if (found == None) {
            found = static_cast<std::uint32_t>(soup.at.size());
            soup.at.push_back(p);
            grid.emplace(keyOf(x, y, z), found);
        }
        owner[i] = found;
    }
    const bool normals = mesh.hasNormals();
    const bool uvs = mesh.hasUvs();
    for (const RigidSolid::Range& range : whole.ranges) {
        for (std::uint32_t i = range.first; i + 2 < range.first + range.count; i += 3) {
            const std::uint32_t v[3] = {mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]};
            if (owner[v[0]] == owner[v[1]] || owner[v[1]] == owner[v[2]] || owner[v[2]] == owner[v[0]]) {
                continue;
            }
            const Vec3 flat = normalized(cross(soup.at[owner[v[1]]] - soup.at[owner[v[0]]], soup.at[owner[v[2]]] - soup.at[owner[v[0]]]));
            soup.faces.push_back({range.part, static_cast<std::uint32_t>(soup.corners.size()), 3});
            for (const std::uint32_t vertex : v) {
                const std::size_t n = static_cast<std::size_t>(vertex) * 3;
                soup.corners.push_back({owner[vertex], normals ? Vec3{mesh.normals[n], mesh.normals[n + 1], mesh.normals[n + 2]} : flat,
                                        uvs ? mesh.uvs[static_cast<std::size_t>(vertex) * 2] : 0.0F, uvs ? mesh.uvs[static_cast<std::size_t>(vertex) * 2 + 1] : 0.0F});
            }
        }
    }
    return soup;
}

// Which points lie inside: how often a line along x leaves the surface before them.
class Inside final {
public:
    explicit Inside(const Soup& soup) : soup_(soup) {}
    bool holds(const Vec3& p) const {
        int crossings = 0;
        for (const Face& face : soup_.faces) { // triangles
            const Vec3& a = soup_.at[soup_.corners[face.first].at];
            const Vec3& b = soup_.at[soup_.corners[face.first + 1].at];
            const Vec3& c = soup_.at[soup_.corners[face.first + 2].at];
            const auto side = [&](const Vec3& s, const Vec3& t) {
                return (static_cast<double>(t.y) - s.y) * (static_cast<double>(p.z) - s.z) - (static_cast<double>(t.z) - s.z) * (static_cast<double>(p.y) - s.y);
            };
            const double u = side(b, c), v = side(c, a), w = side(a, b);
            if ((u > 0.0 && v > 0.0 && w > 0.0) || (u < 0.0 && v < 0.0 && w < 0.0)) {
                crossings += (u * a.x + v * b.x + w * c.x) / (u + v + w) > p.x ? (u > 0.0 ? 1 : -1) : 0;
            }
        }
        return crossings != 0;
    }

private:
    const Soup& soup_;
};

struct Site {
    Vec3 at;
    std::int32_t cluster = -1;
};

// A Voronoi site each: inside of a closed surface, else near it.
std::vector<Site> sitesOf(const RigidSolid& whole, const Soup& soup, const RigidFracture& f) {
    const int count = std::clamp(f.pieces, 1, 20000);
    const Vec3 low = whole.pieces[0].low;
    const Vec3 size = whole.pieces[0].high - low;
    const Inside inside(soup);
    const int clusters = f.clusters > 0 ? std::min(f.clusters, count) : 0;
    std::vector<Vec3> chunks;
    const auto anywhere = [&](Random& random) { return Vec3{low.x + size.x * random.next(), low.y + size.y * random.next(), low.z + size.z * random.next()}; };
    const auto thrown = [&](Random& random, const auto& aim) { // until one is inside
        Vec3 at;
        for (int i = 0; i < 64; ++i) {
            at = aim(random);
            if (inside.holds(at)) {
                break;
            }
        }
        return at;
    };
    for (int i = 0; i < clusters; ++i) {
        Random random((static_cast<std::uint64_t>(f.seed) << 32U) ^ (0xC0000000ULL + static_cast<std::uint64_t>(i)));
        chunks.push_back(thrown(random, anywhere));
    }
    const auto nearest = [&chunks](const Vec3& p) { // two chunks
        std::pair<std::int32_t, std::int32_t> best{-1, -1};
        for (std::int32_t i = 0; i < static_cast<std::int32_t>(chunks.size()); ++i) {
            const auto distance = [&](std::int32_t c) { return c < 0 ? std::numeric_limits<float>::max() : length(chunks[static_cast<std::size_t>(c)] - p); };
            if (distance(i) < distance(best.first)) {
                best = {i, best.first};
            } else if (distance(i) < distance(best.second)) {
                best.second = i;
            }
        }
        return best;
    };
    const float finest = 0.03F * length(size);
    std::vector<Site> sites(static_cast<std::size_t>(count));
    parallelFor(count, [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            Random random((static_cast<std::uint64_t>(f.seed) << 32U) + static_cast<std::uint64_t>(i));
            const bool near = f.focused && random.next() < 0.75F;
            const bool splinter = clusters > 1 && random.next() < f.splinters;
            const auto aim = [&](Random& r) {
                Vec3 at = anywhere(r);
                if (near) {
                    const float away = r.next();
                    at = f.focus + r.inBall() * (f.spread * away * away);
                }
                if (splinter) { // onto the wall between two chunks, where they grind on each other
                    const auto [first, second] = nearest(at);
                    const Vec3 a = chunks[static_cast<std::size_t>(first)];
                    const Vec3 way = chunks[static_cast<std::size_t>(second)] - a;
                    const float span = std::max(dot(way, way), 1e-12F);
                    at = at + way * (0.5F - dot(at - a, way) / span) + r.inBall() * (finest * r.next());
                }
                return at;
            };
            Site& site = sites[static_cast<std::size_t>(i)];
            site.at = thrown(random, aim);
            site.cluster = clusters == 0 || splinter ? -1 : nearest(site.at).first;
        }
    }, 8);
    return sites;
}

struct Shard { // a piece before it joins the others
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<std::uint32_t> indices;
    std::vector<RigidSolid::Range> ranges;
    std::vector<Vec3> points;
    std::vector<RigidSolid::Bond> bonds; // to pieces after it
    RigidSolid::Piece piece;
};

// The points a hull needs, few enough for the solver.
std::vector<Vec3> hullPointsOf(const std::vector<Vec3>& all) {
    if (all.size() <= MostHullPoints) {
        return all;
    }
    std::vector<std::uint32_t> chosen;
    for (std::size_t i = 0; i < MostHullPoints; ++i) { // the farthest one in directions all round
        const float z = 1.0F - (2.0F * static_cast<float>(i) + 1.0F) / static_cast<float>(MostHullPoints);
        const float r = std::sqrt(1.0F - z * z);
        const float phi = 2.39996323F * static_cast<float>(i);
        const Vec3 way{r * std::cos(phi), r * std::sin(phi), z};
        std::uint32_t best = 0;
        for (std::uint32_t p = 1; p < all.size(); ++p) {
            best = dot(all[p], way) > dot(all[best], way) ? p : best;
        }
        chosen.push_back(best);
    }
    std::sort(chosen.begin(), chosen.end());
    chosen.erase(std::unique(chosen.begin(), chosen.end()), chosen.end());
    std::vector<Vec3> points;
    points.reserve(chosen.size());
    for (const std::uint32_t p : chosen) {
        points.push_back(all[p]);
    }
    return points;
}

// Mass, box and points of a piece from its triangles.
void measure(const std::vector<Vec3>& at, const std::vector<std::uint32_t>& triangles, RigidSolid::Piece* piece) {
    Vec3 low = at[triangles[0]];
    Vec3 high = low;
    const Vec3 origin = low;
    double volume = 0.0;
    double moment[3] = {0.0, 0.0, 0.0};
    double area = 0.0;
    double middle[3] = {0.0, 0.0, 0.0};
    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
        const Vec3 a = at[triangles[i]] - origin;
        const Vec3 b = at[triangles[i + 1]] - origin;
        const Vec3 c = at[triangles[i + 2]] - origin;
        const double six = dot(a, cross(b, c));
        const double own = 0.5 * length(cross(b - a, c - a));
        volume += six / 6.0;
        area += own;
        const double sum[3] = {static_cast<double>(a.x) + b.x + c.x, static_cast<double>(a.y) + b.y + c.y, static_cast<double>(a.z) + b.z + c.z};
        for (int axis = 0; axis < 3; ++axis) {
            moment[axis] += six / 24.0 * sum[axis];
            middle[axis] += own / 3.0 * sum[axis];
        }
        for (const Vec3& p : {a, b, c}) {
            const Vec3 q = p + origin;
            low = {std::min(low.x, q.x), std::min(low.y, q.y), std::min(low.z, q.z)};
            high = {std::max(high.x, q.x), std::max(high.y, q.y), std::max(high.z, q.z)};
        }
    }
    piece->low = low;
    piece->high = high;
    const double reach = length(high - low);
    const bool solid = volume > 1e-9 * reach * reach * reach;
    piece->closed = solid;
    // Without an inside: a sheet of a hundredth of its size.
    piece->volume = static_cast<float>(solid ? volume : std::max(area * reach * 0.005, 1e-12));
    const double* sum = solid ? moment : middle;
    const double share = solid ? volume : std::max(area, 1e-30);
    piece->centre = origin + Vec3{static_cast<float>(sum[0] / share), static_cast<float>(sum[1] / share), static_cast<float>(sum[2] / share)};
    const auto within = [](float value, float a, float b) { return std::clamp(value, a, b); };
    piece->centre = {within(piece->centre.x, low.x, high.x), within(piece->centre.y, low.y, high.y), within(piece->centre.z, low.z, high.z)};
}

void finish(const Soup& soup, std::int32_t own, Shard* shard) {
    struct Key {
        std::uint32_t at;
        float n[3];
        float uv[2];
        bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof(Key)) == 0; }
    };
    struct Hash {
        std::size_t operator()(const Key& key) const {
            Hasher64 hasher;
            hasher.add(key);
            return static_cast<std::size_t>(hasher.value());
        }
    };
    std::unordered_map<Key, std::uint32_t, Hash> known;
    std::vector<Vec3> at;
    std::vector<const Face*> faces;
    for (const Face& face : soup.faces) {
        faces.push_back(&face);
    }
    // Materials of the outside in order, then the walls.
    const auto orderOf = [](const Face* face) { return face->part >= 0 ? face->part : std::numeric_limits<std::int32_t>::max(); };
    std::stable_sort(faces.begin(), faces.end(), [&](const Face* a, const Face* b) { return orderOf(a) < orderOf(b); });
    std::map<std::int32_t, RigidSolid::Bond> bonds;
    for (const Face* face : faces) {
        const std::int32_t part = std::max(face->part, RigidSolid::Inside);
        if (shard->ranges.empty() || shard->ranges.back().part != part) {
            shard->ranges.push_back({part, static_cast<std::uint32_t>(shard->indices.size()), 0});
        }
        const auto vertexOf = [&](std::uint32_t i) {
            const Corner& corner = soup.corners[face->first + i];
            const Key key{corner.at, {corner.normal.x, corner.normal.y, corner.normal.z}, {corner.u, corner.v}};
            const auto [entry, made] = known.try_emplace(key, static_cast<std::uint32_t>(at.size()));
            if (made) {
                const Vec3& p = soup.at[corner.at];
                at.push_back(p);
                shard->positions.insert(shard->positions.end(), {p.x, p.y, p.z});
                shard->normals.insert(shard->normals.end(), {corner.normal.x, corner.normal.y, corner.normal.z});
                shard->uvs.insert(shard->uvs.end(), {corner.u, corner.v});
            }
            return entry->second;
        };
        const std::uint32_t a = vertexOf(0);
        for (std::uint32_t i = 1; i + 1 < face->count; ++i) {
            const std::uint32_t b = vertexOf(i);
            const std::uint32_t c = vertexOf(i + 1);
            const Vec3 normal = cross(at[b] - at[a], at[c] - at[a]);
            const float twice = length(normal);
            shard->indices.insert(shard->indices.end(), {a, b, c});
            shard->ranges.back().count += 3;
            if (face->part < 0 && behindWall(face->part) > own) {
                RigidSolid::Bond& bond = bonds[behindWall(face->part)];
                bond.area += 0.5F * twice;
                bond.centre = bond.centre + (at[a] + at[b] + at[c]) * (twice / 6.0F);
                bond.normal = soup.corners[face->first].normal;
            }
        }
    }
    if (shard->indices.empty()) {
        return;
    }
    for (auto& [other, bond] : bonds) {
        bond.a = own;
        bond.b = other;
        bond.centre = bond.centre * (1.0F / std::max(bond.area, 1e-30F));
        shard->bonds.push_back(bond);
    }
    measure(at, shard->indices, &shard->piece);
    std::vector<std::uint8_t> used(soup.at.size(), 0);
    std::vector<Vec3> corners;
    for (const Corner& corner : soup.corners) {
        if (!used[corner.at]) {
            used[corner.at] = 1;
            corners.push_back(soup.at[corner.at]);
        }
    }
    shard->points = hullPointsOf(corners);
}

} // namespace

RigidSolidHandle solidOf(const std::vector<RigidPart>& parts) {
    auto solid = std::make_shared<RigidSolid>();
    auto mesh = std::make_shared<MeshData>();
    for (const RigidPart& part : parts) {
        if (!part.mesh || part.mesh->indices.empty()) {
            continue;
        }
        MeshData placed = *part.mesh;
        placed.transform(part.place);
        if (!placed.hasNormals()) {
            placed.computeNormals();
        }
        const auto base = static_cast<std::uint32_t>(mesh->vertexCount());
        const auto first = static_cast<std::uint32_t>(mesh->indices.size());
        if (part.materials > 1) {
            for (std::int32_t m = 0; m < std::min(part.materials, static_cast<std::int32_t>(placed.subMeshes.size())); ++m) {
                const SubMesh& sub = placed.subMeshes[static_cast<std::size_t>(m)];
                solid->ranges.push_back({part.material + m, first + sub.firstIndex, sub.indexCount});
            }
        } else {
            solid->ranges.push_back({part.material, first, static_cast<std::uint32_t>(placed.indices.size())});
        }
        placed.uvs.resize(placed.vertexCount() * 2, 0.0F);
        mesh->positions.insert(mesh->positions.end(), placed.positions.begin(), placed.positions.end());
        mesh->normals.insert(mesh->normals.end(), placed.normals.begin(), placed.normals.end());
        mesh->uvs.insert(mesh->uvs.end(), placed.uvs.begin(), placed.uvs.end());
        for (const std::uint32_t index : placed.indices) {
            mesh->indices.push_back(base + index);
        }
    }
    if (mesh->indices.empty()) {
        return nullptr;
    }
    mesh->finalize();
    std::vector<Vec3> at;
    at.reserve(mesh->vertexCount());
    for (std::size_t i = 0; i < mesh->positions.size(); i += 3) {
        at.push_back({mesh->positions[i], mesh->positions[i + 1], mesh->positions[i + 2]});
    }
    RigidSolid::Piece piece;
    measure(at, mesh->indices, &piece);
    solid->points = hullPointsOf(at);
    piece.ranges = static_cast<std::int32_t>(solid->ranges.size());
    piece.points = static_cast<std::int32_t>(solid->points.size());
    piece.cluster = 0;
    solid->pieces.push_back(piece);
    Hasher64 hasher(mesh->contentHash);
    hasher.addArray(solid->ranges);
    solid->key = hasher.value();
    solid->mesh = std::move(mesh);
    return solid;
}

RigidSolidHandle shatter(const RigidSolid& whole, const RigidFracture& fracture) {
    const Soup soup = soupOf(whole);
    if (soup.faces.empty() || whole.pieces.empty()) {
        return nullptr;
    }
    const std::vector<Site> sites = sitesOf(whole, soup, fracture);
    std::vector<Shard> shards(sites.size());
    const Vec3 low = whole.pieces[0].low;
    const Vec3 high = whole.pieces[0].high;
    const float weld = 2e-6F * std::max({length(high - low), length(low), length(high)});
    parallelFor(static_cast<int>(sites.size()), [&](int from, int to) {
        Cutter cutter(fracture.uvScale, weld);
        Soup now;
        Soup then;
        std::vector<std::pair<float, std::int32_t>> others;
        for (int i = from; i < to; ++i) {
            const Vec3 own = sites[static_cast<std::size_t>(i)].at;
            others.clear();
            for (std::int32_t other = 0; other < static_cast<std::int32_t>(sites.size()); ++other) {
                if (other != i) {
                    others.emplace_back(length(sites[static_cast<std::size_t>(other)].at - own), other);
                }
            }
            const auto farther = [](const auto& a, const auto& b) { return a > b; };
            std::make_heap(others.begin(), others.end(), farther);
            const Soup* left = &soup;
            const auto reachOf = [&own](const Soup& s) {
                float most = 0.0F;
                for (const Vec3& p : s.at) {
                    most = std::max(most, length(p - own));
                }
                return most;
            };
            float reach = reachOf(soup);
            while (!others.empty() && !left->faces.empty()) {
                const auto [distance, other] = others.front(); // the nearest walls first
                std::pop_heap(others.begin(), others.end(), farther);
                others.pop_back();
                if (distance * 0.5F > reach) {
                    break;
                }
                if (distance <= 1e-9F) {
                    if (other < i) { // two on one place: the first has it
                        now.clear();
                        left = &now;
                    }
                    continue;
                }
                const Vec3 neighbour = sites[static_cast<std::size_t>(other)].at;
                Plane plane;
                plane.normal = (neighbour - own) * (1.0F / distance);
                const Vec3 middle = (neighbour + own) * 0.5F;
                plane.offset = static_cast<double>(middle.x) * plane.normal.x + static_cast<double>(middle.y) * plane.normal.y + static_cast<double>(middle.z) * plane.normal.z;
                plane.part = wallTo(other);
                if (cutter.cut(*left, plane, &then)) {
                    std::swap(now, then);
                    left = &now;
                    reach = reachOf(now);
                }
            }
            if (!left->faces.empty()) {
                finish(*left, i, &shards[static_cast<std::size_t>(i)]);
            }
        }
    }, 1);

    auto solid = std::make_shared<RigidSolid>();
    auto mesh = std::make_shared<MeshData>();
    std::vector<std::int32_t> rows(shards.size(), -1);
    for (std::size_t i = 0; i < shards.size(); ++i) {
        const Shard& shard = shards[i];
        if (shard.indices.empty()) {
            continue;
        }
        rows[i] = static_cast<std::int32_t>(solid->pieces.size());
        const auto base = static_cast<std::uint32_t>(mesh->vertexCount());
        const auto first = static_cast<std::uint32_t>(mesh->indices.size());
        RigidSolid::Piece piece = shard.piece;
        piece.cluster = sites[i].cluster;
        piece.firstRange = static_cast<std::int32_t>(solid->ranges.size());
        for (const RigidSolid::Range& range : shard.ranges) {
            if (range.count > 0) {
                solid->ranges.push_back({range.part, first + range.first, range.count});
            }
        }
        piece.ranges = static_cast<std::int32_t>(solid->ranges.size()) - piece.firstRange;
        piece.firstPoint = static_cast<std::int32_t>(solid->points.size());
        piece.points = static_cast<std::int32_t>(shard.points.size());
        solid->points.insert(solid->points.end(), shard.points.begin(), shard.points.end());
        solid->pieces.push_back(piece);
        mesh->positions.insert(mesh->positions.end(), shard.positions.begin(), shard.positions.end());
        mesh->normals.insert(mesh->normals.end(), shard.normals.begin(), shard.normals.end());
        mesh->uvs.insert(mesh->uvs.end(), shard.uvs.begin(), shard.uvs.end());
        for (const std::uint32_t index : shard.indices) {
            mesh->indices.push_back(base + index);
        }
    }
    for (const Shard& shard : shards) {
        for (RigidSolid::Bond bond : shard.bonds) {
            bond.a = rows[static_cast<std::size_t>(bond.a)];
            bond.b = rows[static_cast<std::size_t>(bond.b)];
            if (bond.a >= 0 && bond.b >= 0) {
                solid->bonds.push_back(bond);
            }
        }
    }
    if (solid->pieces.empty()) {
        return nullptr;
    }
    mesh->finalize();
    Hasher64 hasher(mesh->contentHash);
    hasher.addArray(solid->ranges);
    solid->key = hasher.value();
    solid->mesh = std::move(mesh);
    return solid;
}
