#include "EpipolarGeometry.h"

#include <algorithm>
#include <cmath>

namespace EpipolarGeometry {

using namespace CameraGeometry;

namespace {

constexpr double Pi = 3.14159265358979323846;

double determinant(const M3& m) {
    return dot(cross(m.column(0), m.column(1)), m.column(2));
}

// Similarity that moves a point set to centroid 0, mean distance sqrt 2.
M3 normalisation(const std::vector<Match>& matches, const std::vector<int>& indices, bool second) {
    double cx = 0.0;
    double cy = 0.0;
    for (const int i : indices) {
        cx += second ? matches[static_cast<std::size_t>(i)].x1 : matches[static_cast<std::size_t>(i)].x0;
        cy += second ? matches[static_cast<std::size_t>(i)].y1 : matches[static_cast<std::size_t>(i)].y0;
    }
    const double n = static_cast<double>(std::max<std::size_t>(1, indices.size()));
    cx /= n;
    cy /= n;
    double distance = 0.0;
    for (const int i : indices) {
        const Match& m = matches[static_cast<std::size_t>(i)];
        distance += std::hypot((second ? m.x1 : m.x0) - cx, (second ? m.y1 : m.y0) - cy);
    }
    distance /= n;
    const double s = distance > 1e-15 ? std::sqrt(2.0) / distance : 1.0;
    M3 t;
    t.m = {s, 0, -s * cx, 0, s, -s * cy, 0, 0, 1};
    return t;
}

std::optional<M3> eightPoint(const std::vector<Match>& matches, const std::vector<int>& indices, bool essential) {
    if (indices.size() < 8) {
        return std::nullopt;
    }
    const M3 t0 = normalisation(matches, indices, false);
    const M3 t1 = normalisation(matches, indices, true);
    std::vector<double> ata(81, 0.0);
    for (const int i : indices) {
        const Match& m = matches[static_cast<std::size_t>(i)];
        const V3 p0 = t0 * V3{m.x0, m.y0, 1.0};
        const V3 p1 = t1 * V3{m.x1, m.y1, 1.0};
        const double row[9] = {p1.x * p0.x, p1.x * p0.y, p1.x, p1.y * p0.x, p1.y * p0.y, p1.y, p0.x, p0.y, 1.0};
        for (int a = 0; a < 9; ++a) {
            for (int b = 0; b < 9; ++b) {
                ata[static_cast<std::size_t>(a * 9 + b)] += row[a] * row[b];
            }
        }
    }
    std::vector<double> values;
    std::vector<double> vectors;
    symmetricEigen(9, ata, &values, &vectors);
    M3 f;
    for (int i = 0; i < 9; ++i) {
        f.m[static_cast<std::size_t>(i)] = vectors[static_cast<std::size_t>(i)];
    }
    M3 u;
    M3 v;
    V3 s;
    svd3(f, &u, &s, &v);
    const M3 sigma = [&] {
        M3 d;
        d.m = {s.x, 0, 0, 0, s.y, 0, 0, 0, 0};
        return d;
    }();
    f = u * sigma * v.transposed();
    f = t1.transposed() * f * t0;
    if (essential) {
        svd3(f, &u, &s, &v);
        M3 d;
        d.m = {1, 0, 0, 0, 1, 0, 0, 0, 0};
        f = u * d * v.transposed();
    }
    for (const double value : f.m) {
        if (!std::isfinite(value)) {
            return std::nullopt;
        }
    }
    return f;
}

std::optional<M3> homographyOf(const std::vector<Match>& matches, const std::vector<int>& indices) {
    const M3 t0 = normalisation(matches, indices, false);
    const M3 t1 = normalisation(matches, indices, true);
    std::vector<double> ata(81, 0.0);
    for (const int i : indices) {
        const Match& m = matches[static_cast<std::size_t>(i)];
        const V3 p0 = t0 * V3{m.x0, m.y0, 1.0};
        const V3 p1 = t1 * V3{m.x1, m.y1, 1.0};
        const double rows[2][9] = {{p0.x, p0.y, 1.0, 0.0, 0.0, 0.0, -p1.x * p0.x, -p1.x * p0.y, -p1.x},
                                   {0.0, 0.0, 0.0, p0.x, p0.y, 1.0, -p1.y * p0.x, -p1.y * p0.y, -p1.y}};
        for (const auto& row : rows) {
            for (int a = 0; a < 9; ++a) {
                for (int b = 0; b < 9; ++b) {
                    ata[static_cast<std::size_t>(a * 9 + b)] += row[a] * row[b];
                }
            }
        }
    }
    std::vector<double> values;
    std::vector<double> vectors;
    symmetricEigen(9, ata, &values, &vectors);
    M3 h;
    std::copy_n(vectors.begin(), 9, h.m.begin());
    M3 back; // t1^-1
    back.m = {1.0 / t1(0, 0), 0, -t1(0, 2) / t1(0, 0), 0, 1.0 / t1(1, 1), -t1(1, 2) / t1(1, 1), 0, 0, 1};
    h = back * h * t0;
    const bool finite = std::all_of(h.m.begin(), h.m.end(), [](double value) { return std::isfinite(value); });
    return finite ? std::optional<M3>(h) : std::nullopt;
}

int transferInliers(const M3& h, const std::vector<Match>& matches, double threshold2, std::vector<char>* mask) {
    mask->assign(matches.size(), 0);
    int count = 0;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        const V3 p = h * V3{matches[i].x0, matches[i].y0, 1.0};
        const double dx = p.x / p.z - matches[i].x1;
        const double dy = p.y / p.z - matches[i].y1;
        if (dx * dx + dy * dy < threshold2) { // false for NaN
            (*mask)[i] = 1;
            ++count;
        }
    }
    return count;
}

int countInliers(const M3& f, const std::vector<Match>& matches, double threshold2, std::vector<char>* mask) {
    int count = 0;
    if (mask) {
        mask->assign(matches.size(), 0);
    }
    for (std::size_t i = 0; i < matches.size(); ++i) {
        if (sampson(f, matches[i]) < threshold2) {
            ++count;
            if (mask) {
                (*mask)[i] = 1;
            }
        }
    }
    return count;
}

// Two-view triangulation in the frame of view 0 (identity) and view 1.
bool triangulatePair(const Pose& second, const Match& m, V3* point) {
    static const Pose identity;
    return triangulate({{&identity, m.x0, m.y0}, {&second, m.x1, m.y1}}, point);
}

} // namespace

double sampson(const M3& f, const Match& m) {
    const V3 p0{m.x0, m.y0, 1.0};
    const V3 p1{m.x1, m.y1, 1.0};
    const V3 fp0 = f * p0;
    const V3 ftp1 = f.transposed() * p1;
    const double e = dot(p1, fp0);
    const double d = fp0.x * fp0.x + fp0.y * fp0.y + ftp1.x * ftp1.x + ftp1.y * ftp1.y;
    return d > 1e-300 ? e * e / d : 0.0;
}

EpipolarFit fitEpipolar(const std::vector<Match>& matches, double threshold, bool essential, int iterations) {
    EpipolarFit fit;
    const int n = static_cast<int>(matches.size());
    if (n < 8) {
        return fit;
    }
    const double threshold2 = threshold * threshold;
    Random random(0xC0FFEEULL + static_cast<std::uint64_t>(n));
    int best = -1;
    M3 bestMatrix;
    std::vector<int> sample(8);
    for (int iteration = 0; iteration < iterations; ++iteration) {
        for (int k = 0; k < 8; ++k) {
            int candidate = 0;
            do {
                candidate = random.below(n);
            } while (std::find(sample.begin(), sample.begin() + k, candidate) != sample.begin() + k);
            sample[static_cast<std::size_t>(k)] = candidate;
        }
        const std::optional<M3> f = eightPoint(matches, sample, essential);
        if (!f) {
            continue;
        }
        const int count = countInliers(*f, matches, threshold2, nullptr);
        if (count > best) {
            best = count;
            bestMatrix = *f;
            if (count == n) {
                break;
            }
        }
    }
    if (best < 8) {
        return fit;
    }
    // Refit on every inlier, twice (the inlier set settles).
    std::vector<char> mask;
    countInliers(bestMatrix, matches, threshold2, &mask);
    for (int round = 0; round < 2; ++round) {
        std::vector<int> all;
        for (int i = 0; i < n; ++i) {
            if (mask[static_cast<std::size_t>(i)]) {
                all.push_back(i);
            }
        }
        const std::optional<M3> refit = eightPoint(matches, all, essential);
        if (!refit) {
            break;
        }
        std::vector<char> refitMask;
        const int count = countInliers(*refit, matches, threshold2, &refitMask);
        if (count < best) {
            break;
        }
        best = count;
        bestMatrix = *refit;
        mask = std::move(refitMask);
    }
    fit.ok = true;
    fit.matrix = bestMatrix;
    fit.inliers = std::move(mask);
    fit.inlierCount = best;
    return fit;
}

EpipolarFit fitHomography(const std::vector<Match>& matches, double threshold, int iterations) {
    EpipolarFit fit;
    const int n = static_cast<int>(matches.size());
    if (n < 8) {
        return fit;
    }
    const double threshold2 = threshold * threshold;
    Random random(0x91A7EULL + static_cast<std::uint64_t>(n));
    std::vector<char> mask;
    const auto consider = [&](const std::vector<int>& indices) {
        const std::optional<M3> h = homographyOf(matches, indices);
        const int count = h ? transferInliers(*h, matches, threshold2, &mask) : 0;
        if (count > fit.inlierCount || (count == fit.inlierCount && indices.size() > 4)) {
            fit.inlierCount = count;
            fit.matrix = h.value_or(M3());
            fit.inliers = mask;
        }
    };
    std::vector<int> sample(4);
    for (int iteration = 0; iteration < iterations && fit.inlierCount < n; ++iteration) {
        for (int k = 0; k < 4; ++k) {
            do {
                sample[static_cast<std::size_t>(k)] = random.below(n);
            } while (std::find(sample.begin(), sample.begin() + k, sample[static_cast<std::size_t>(k)]) != sample.begin() + k);
        }
        consider(sample);
    }
    for (int round = 0; round < 2 && fit.inlierCount >= 8; ++round) {
        std::vector<int> all;
        for (int i = 0; i < n; ++i) {
            if (fit.inliers[static_cast<std::size_t>(i)]) {
                all.push_back(i);
            }
        }
        consider(all);
    }
    fit.ok = fit.inlierCount >= 8;
    return fit;
}

// Ma, Soatto, Kosecka, Sastry: An Invitation to 3-D Vision, 5.3.
std::vector<Pose> decomposeHomography(const M3& homography, const std::vector<Match>& matches,
                                      const std::vector<char>& inliers) {
    M3 u;
    M3 v;
    V3 s;
    svd3(homography, &u, &s, &v);
    if (!(s.y > 1e-12)) {
        return {};
    }
    M3 h = homography;
    int positive = 0;
    int negative = 0;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        if (inliers.empty() || inliers[i]) {
            const V3 p = h * V3{matches[i].x0, matches[i].y0, 1.0};
            ++(p.x * matches[i].x1 + p.y * matches[i].y1 + p.z > 0.0 ? positive : negative);
        }
    }
    const double scale = (positive >= negative ? 1.0 : -1.0) / s.y;
    for (double& value : h.m) {
        value *= scale;
    }
    const double largest = s.x / s.y;
    const double smallest = s.z / s.y;
    const double spread = largest * largest - smallest * smallest;
    if (!(spread > 1e-9)) {
        return {}; // a rotation: no baseline
    }
    const double a = std::sqrt(std::max(0.0, 1.0 - smallest * smallest) / spread);
    const double b = std::sqrt(std::max(0.0, largest * largest - 1.0) / spread);
    const V3 middle = v.column(1);
    std::vector<Pose> poses;
    for (const double sign : {1.0, -1.0}) {
        const V3 inPlane = v.column(0) * a + v.column(2) * (sign * b);
        const V3 hMiddle = h * middle;
        const V3 hInPlane = h * inPlane;
        V3 normal = cross(middle, inPlane);
        Pose pose;
        pose.rotation = orthonormalized(M3::fromColumns(hMiddle, hInPlane, cross(hMiddle, hInPlane)) *
                                        M3::fromColumns(middle, inPlane, normal).transposed());
        V3 translation = h * normal - pose.rotation * normal;
        if (normal.z < 0.0) { // the plane lies before the camera
            translation = -translation;
        }
        if (norm(translation) > 1e-9) {
            pose.translation = normalized(translation);
            poses.push_back(pose);
        }
    }
    return poses;
}

bool decomposeEssential(const M3& e, const std::vector<Match>& matches, const std::vector<char>& inliers, Pose* second,
                        std::vector<V3>* points, std::vector<char>* valid) {
    M3 u;
    M3 v;
    V3 s;
    svd3(e, &u, &s, &v);
    if (determinant(u) < 0.0) {
        u = M3::fromColumns(u.column(0), u.column(1), -u.column(2));
    }
    if (determinant(v) < 0.0) {
        v = M3::fromColumns(v.column(0), v.column(1), -v.column(2));
    }
    M3 w;
    w.m = {0, -1, 0, 1, 0, 0, 0, 0, 1};
    const M3 rotations[2] = {u * w * v.transposed(), u * w.transposed() * v.transposed()};
    const V3 baseline = u.column(2);
    int bestCount = -1;
    for (const M3& rotation : rotations) {
        for (const double sign : {1.0, -1.0}) {
            Pose candidate;
            candidate.rotation = rotation;
            candidate.translation = baseline * sign;
            std::vector<V3> triangulated(matches.size());
            std::vector<char> good(matches.size(), 0);
            int count = 0;
            for (std::size_t i = 0; i < matches.size(); ++i) {
                if (!inliers.empty() && !inliers[i]) {
                    continue;
                }
                V3 point;
                if (!triangulatePair(candidate, matches[i], &point)) {
                    continue;
                }
                if (point.z > 0.0 && candidate.toCamera(point).z > 0.0) {
                    triangulated[i] = point;
                    good[i] = 1;
                    ++count;
                }
            }
            if (count > bestCount) {
                bestCount = count;
                *second = candidate;
                *points = std::move(triangulated);
                *valid = std::move(good);
            }
        }
    }
    return bestCount >= 8;
}

bool triangulate(const std::vector<View>& views, V3* point) {
    if (views.size() < 2) {
        return false;
    }
    std::vector<double> ata(16, 0.0);
    for (const View& view : views) {
        const M3& r = view.pose->rotation;
        const V3& t = view.pose->translation;
        const double p[3][4] = {{r(0, 0), r(0, 1), r(0, 2), t.x},
                                {r(1, 0), r(1, 1), r(1, 2), t.y},
                                {r(2, 0), r(2, 1), r(2, 2), t.z}};
        double rows[2][4];
        for (int c = 0; c < 4; ++c) {
            rows[0][c] = view.x * p[2][c] - p[0][c];
            rows[1][c] = view.y * p[2][c] - p[1][c];
        }
        for (const auto& row : rows) {
            for (int a = 0; a < 4; ++a) {
                for (int b = 0; b < 4; ++b) {
                    ata[static_cast<std::size_t>(a * 4 + b)] += row[a] * row[b];
                }
            }
        }
    }
    std::vector<double> values;
    std::vector<double> vectors;
    symmetricEigen(4, ata, &values, &vectors);
    const double w = vectors[3];
    if (std::abs(w) < 1e-12) {
        return false;
    }
    *point = {vectors[0] / w, vectors[1] / w, vectors[2] / w};
    return std::isfinite(point->x) && std::isfinite(point->y) && std::isfinite(point->z);
}

double triangulationAngle(const std::vector<View>& views, const V3& point) {
    double best = 0.0;
    const auto rayOf = [&point](const View& view) { return normalized(point - view.pose->centre()); };
    const std::size_t n = views.size();
    const std::size_t anchors[2] = {0, n - 1};
    for (const std::size_t anchor : anchors) {
        const V3 a = rayOf(views[anchor]);
        for (std::size_t i = 0; i < n; ++i) {
            const double c = std::clamp(dot(a, rayOf(views[i])), -1.0, 1.0);
            best = std::max(best, std::acos(c));
        }
    }
    return best * 180.0 / Pi;
}

std::optional<Pose> resectLinear(const std::vector<Correspondence3>& correspondences, double threshold,
                                 int iterations) {
    const int n = static_cast<int>(correspondences.size());
    if (n < 6) {
        return std::nullopt;
    }
    // Condition the points: centroid 0, mean distance 1.
    V3 centroid;
    for (const Correspondence3& c : correspondences) {
        centroid = centroid + c.point;
    }
    centroid = centroid * (1.0 / n);
    double spread = 0.0;
    for (const Correspondence3& c : correspondences) {
        spread += norm(c.point - centroid);
    }
    spread = std::max(1e-12, spread / n);

    const auto solve = [&](const std::vector<int>& indices) -> std::optional<Pose> {
        std::vector<double> ata(144, 0.0);
        for (const int i : indices) {
            const Correspondence3& c = correspondences[static_cast<std::size_t>(i)];
            const V3 p = (c.point - centroid) * (1.0 / spread);
            const double rows[2][12] = {{p.x, p.y, p.z, 1, 0, 0, 0, 0, -c.x * p.x, -c.x * p.y, -c.x * p.z, -c.x},
                                        {0, 0, 0, 0, p.x, p.y, p.z, 1, -c.y * p.x, -c.y * p.y, -c.y * p.z, -c.y}};
            for (const auto& row : rows) {
                for (int a = 0; a < 12; ++a) {
                    for (int b = 0; b < 12; ++b) {
                        ata[static_cast<std::size_t>(a * 12 + b)] += row[a] * row[b];
                    }
                }
            }
        }
        std::vector<double> values;
        std::vector<double> vectors;
        symmetricEigen(12, ata, &values, &vectors);
        double p[12];
        for (int i = 0; i < 12; ++i) {
            p[i] = vectors[static_cast<std::size_t>(i)];
        }
        M3 m;
        m.m = {p[0], p[1], p[2], p[4], p[5], p[6], p[8], p[9], p[10]};
        V3 t{p[3], p[7], p[11]};
        if (determinant(m) < 0.0) {
            for (double& value : m.m) {
                value = -value;
            }
            t = -t;
        }
        M3 u;
        M3 v;
        V3 s;
        svd3(m, &u, &s, &v);
        const double scale = (s.x + s.y + s.z) / 3.0;
        if (!(scale > 1e-15)) {
            return std::nullopt;
        }
        Pose pose;
        pose.rotation = orthonormalized(m);
        const V3 tNormalised = t * (1.0 / scale);
        // Undo the conditioning: Pc ~ R (X - c) / s + t'  =>  R X + (s t' - R c).
        pose.translation = tNormalised * spread - pose.rotation * centroid;
        return pose;
    };
    const auto inliersOf = [&](const Pose& pose, std::vector<int>* list) {
        int count = 0;
        if (list) {
            list->clear();
        }
        for (int i = 0; i < n; ++i) {
            const Correspondence3& c = correspondences[static_cast<std::size_t>(i)];
            const V3 pc = pose.toCamera(c.point);
            if (pc.z <= 1e-9) {
                continue;
            }
            if (std::hypot(pc.x / pc.z - c.x, pc.y / pc.z - c.y) < threshold) {
                ++count;
                if (list) {
                    list->push_back(i);
                }
            }
        }
        return count;
    };
    Random random(0xBADC0DEULL + static_cast<std::uint64_t>(n));
    std::optional<Pose> best;
    int bestCount = -1;
    std::vector<int> sample(6);
    for (int iteration = 0; iteration < iterations; ++iteration) {
        for (int k = 0; k < 6; ++k) {
            int candidate = 0;
            do {
                candidate = random.below(n);
            } while (std::find(sample.begin(), sample.begin() + k, candidate) != sample.begin() + k);
            sample[static_cast<std::size_t>(k)] = candidate;
        }
        const std::optional<Pose> pose = solve(sample);
        if (!pose) {
            continue;
        }
        const int count = inliersOf(*pose, nullptr);
        if (count > bestCount) {
            bestCount = count;
            best = pose;
        }
    }
    if (!best || bestCount < 6) {
        return std::nullopt;
    }
    std::vector<int> all;
    inliersOf(*best, &all);
    if (const std::optional<Pose> refit = solve(all); refit && inliersOf(*refit, nullptr) >= bestCount) {
        best = refit;
    }
    return best;
}

M3 alignRotation(const std::vector<V3>& from, const std::vector<V3>& to) {
    M3 h;
    h.m.fill(0.0);
    for (std::size_t i = 0; i < from.size() && i < to.size(); ++i) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                h(r, c) += to[i][r] * from[i][c];
            }
        }
    }
    M3 u;
    M3 v;
    V3 s;
    svd3(h, &u, &s, &v);
    M3 d;
    d.m = {1, 0, 0, 0, 1, 0, 0, 0, determinant(u * v.transposed()) < 0.0 ? -1.0 : 1.0};
    return u * d * v.transposed();
}

} // namespace EpipolarGeometry
