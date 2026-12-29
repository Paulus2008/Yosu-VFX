#include "CameraSolver.h"

#include "EpipolarGeometry.h"
#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <unordered_map>

namespace CameraSolver {

using namespace CameraGeometry;

namespace {

// --- projection with derivatives -------------------------------------------

struct Projection {
    bool ok = false;
    double u = 0.0;
    double v = 0.0;
    double dPc[2][3] = {};   // d(u, v) / d(camera point)
    double dIntr[2][5] = {}; // d(u, v) / d(fx, k1, k2, p1, p2)
};

Projection project(const V3& pc, const Intrinsics& k, double aspect) {
    Projection p;
    if (pc.z < 1e-9) {
        return p;
    }
    const double iz = 1.0 / pc.z;
    const double x = pc.x * iz;
    const double y = pc.y * iz;
    const double r2 = x * x + y * y;
    const double radial = 1.0 + k.k1 * r2 + k.k2 * r2 * r2;
    const double dr = 2.0 * k.k1 + 4.0 * k.k2 * r2; // d radial / dx = dr * x
    const double xd = x * radial + 2.0 * k.p1 * x * y + k.p2 * (r2 + 2.0 * x * x);
    const double yd = y * radial + k.p1 * (r2 + 2.0 * y * y) + 2.0 * k.p2 * x * y;
    const double dxdx = radial + x * dr * x + 2.0 * k.p1 * y + 6.0 * k.p2 * x;
    const double dxdy = x * dr * y + 2.0 * k.p1 * x + 2.0 * k.p2 * y;
    const double dydx = y * dr * x + 2.0 * k.p1 * x + 2.0 * k.p2 * y;
    const double dydy = radial + y * dr * y + 6.0 * k.p1 * y + 2.0 * k.p2 * x;
    p.u = k.cx + k.fx * xd;
    p.v = k.cy + k.fy * yd;
    const double dudx = k.fx * dxdx;
    const double dudy = k.fx * dxdy;
    const double dvdx = k.fy * dydx;
    const double dvdy = k.fy * dydy;
    // d(x, y) / dPc = [[iz, 0, -x iz], [0, iz, -y iz]].
    p.dPc[0][0] = dudx * iz;
    p.dPc[0][1] = dudy * iz;
    p.dPc[0][2] = -(dudx * x + dudy * y) * iz;
    p.dPc[1][0] = dvdx * iz;
    p.dPc[1][1] = dvdy * iz;
    p.dPc[1][2] = -(dvdx * x + dvdy * y) * iz;
    p.dIntr[0][0] = xd;
    p.dIntr[1][0] = aspect * yd;
    p.dIntr[0][1] = k.fx * x * r2;
    p.dIntr[1][1] = k.fy * y * r2;
    p.dIntr[0][2] = k.fx * x * r2 * r2;
    p.dIntr[1][2] = k.fy * y * r2 * r2;
    p.dIntr[0][3] = k.fx * 2.0 * x * y;
    p.dIntr[1][3] = k.fy * (r2 + 2.0 * y * y);
    p.dIntr[0][4] = k.fx * (r2 + 2.0 * x * x);
    p.dIntr[1][4] = k.fy * 2.0 * x * y;
    p.ok = std::isfinite(p.u) && std::isfinite(p.v);
    return p;
}

// d(u, v) / d(rotation vector, translation) for Pc' = exp(w) Pc + dt.
void poseJacobian(const Projection& p, const V3& pc, double out[2][6]) {
    // -[Pc]x
    const double s[3][3] = {{0.0, pc.z, -pc.y}, {-pc.z, 0.0, pc.x}, {pc.y, -pc.x, 0.0}};
    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r][c] = p.dPc[r][0] * s[0][c] + p.dPc[r][1] * s[1][c] + p.dPc[r][2] * s[2][c];
            out[r][3 + c] = p.dPc[r][c];
        }
    }
}

void applyPoseStep(Pose* pose, const double* step) {
    const M3 delta = rotationFromVector({step[0], step[1], step[2]});
    pose->rotation = orthonormalized(delta * pose->rotation);
    pose->translation = delta * pose->translation + V3{step[3], step[4], step[5]};
}

double huberCost(double e, double delta) {
    return e <= delta ? e * e : 2.0 * delta * e - delta * delta;
}

double huberWeight(double e, double delta) {
    return e <= delta ? 1.0 : delta / e;
}

// Profile (envelope) Cholesky of the lower triangle of `a` (n x n, row
// major), in place. `first[i]`: the first column of row i that can be
// non-zero (the reduced camera system of a long shot is a band: a camera
// only shares points with nearby keyframes). Entries left of it are exactly
// zero and stay zero in L, so the skipped terms are exact zeros: the result
// equals the dense factorisation bit for bit, at O(n b^2) instead of n^3/3.
bool cholesky(int n, std::vector<double>& a, const std::vector<int>& first) {
    const auto N = static_cast<std::size_t>(n);
    for (std::size_t i = 0; i < N; ++i) {
        const auto fi = static_cast<std::size_t>(first[i]);
        double* ri = &a[i * N];
        for (std::size_t j = fi; j < i; ++j) {
            const double* rj = &a[j * N];
            double s = ri[j];
            for (std::size_t k = std::max(fi, static_cast<std::size_t>(first[j])); k < j; ++k) {
                s -= ri[k] * rj[k];
            }
            ri[j] = s * (1.0 / rj[j]);
        }
        double d = ri[i];
        for (std::size_t k = fi; k < i; ++k) {
            d -= ri[k] * ri[k];
        }
        if (!(d > 1e-300)) {
            return false;
        }
        ri[i] = std::sqrt(d);
    }
    return true;
}

void choleskySolve(int n, const std::vector<double>& l, const std::vector<int>& first, std::vector<double>& b) {
    const auto N = static_cast<std::size_t>(n);
    for (std::size_t i = 0; i < N; ++i) {
        double s = b[i];
        for (std::size_t k = static_cast<std::size_t>(first[i]); k < i; ++k) {
            s -= l[i * N + k] * b[k];
        }
        b[i] = s / l[i * N + i];
    }
    for (std::size_t i = N; i-- > 0;) {
        double s = b[i];
        for (std::size_t k = i + 1; k < N; ++k) {
            if (static_cast<std::size_t>(first[k]) <= i) {
                s -= l[k * N + i] * b[k];
            }
        }
        b[i] = s / l[i * N + i];
    }
}

// Dense: every row starts at column 0.
bool cholesky(int n, std::vector<double>& a) {
    return cholesky(n, a, std::vector<int>(static_cast<std::size_t>(n), 0));
}

void choleskySolve(int n, const std::vector<double>& l, std::vector<double>& b) {
    choleskySolve(n, l, std::vector<int>(static_cast<std::size_t>(n), 0), b);
}

bool invert3(const double m[9], double out[9]) {
    const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
                       m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (!(std::abs(det) > 1e-300)) {
        return false;
    }
    const double i = 1.0 / det;
    out[0] = (m[4] * m[8] - m[5] * m[7]) * i;
    out[1] = (m[2] * m[7] - m[1] * m[8]) * i;
    out[2] = (m[1] * m[5] - m[2] * m[4]) * i;
    out[3] = (m[5] * m[6] - m[3] * m[8]) * i;
    out[4] = (m[0] * m[8] - m[2] * m[6]) * i;
    out[5] = (m[2] * m[3] - m[0] * m[5]) * i;
    out[6] = (m[3] * m[7] - m[4] * m[6]) * i;
    out[7] = (m[1] * m[6] - m[0] * m[7]) * i;
    out[8] = (m[0] * m[4] - m[1] * m[3]) * i;
    return true;
}

// The free intrinsics as a vector (fx, k1, k2, p1, p2 order).
std::vector<int> freeIndices(const FreeIntrinsics& free) {
    std::vector<int> indices;
    if (free.focal) {
        indices.push_back(0);
    }
    if (free.k1) {
        indices.push_back(1);
    }
    if (free.k2) {
        indices.push_back(2);
    }
    if (free.tangential) {
        indices.push_back(3);
        indices.push_back(4);
    }
    return indices;
}

void applyIntrinsicStep(Intrinsics* k, double aspect, const std::vector<int>& indices, const double* step) {
    for (std::size_t i = 0; i < indices.size(); ++i) {
        switch (indices[i]) {
        case 0:
            k->fx = std::max(1.0, k->fx + step[i]);
            k->fy = k->fx * aspect;
            break;
        case 1: k->k1 += step[i]; break;
        case 2: k->k2 += step[i]; break;
        case 3: k->p1 += step[i]; break;
        case 4: k->p2 += step[i]; break;
        default: break;
        }
    }
}

double intrinsicValue(const Intrinsics& k, int index) {
    switch (index) {
    case 0: return k.fx;
    case 1: return k.k1;
    case 2: return k.k2;
    case 3: return k.p1;
    default: return k.p2;
    }
}

double problemCost(const BundleProblem& problem, double* rms) {
    double cost = 0.0;
    double squares = 0.0;
    int count = 0;
    for (const Observation& o : problem.observations) {
        const V3 pc = problem.cameras[static_cast<std::size_t>(o.camera)].toCamera(
            problem.points[static_cast<std::size_t>(o.point)]);
        double u = 0.0;
        double v = 0.0;
        if (!problem.intrinsics.project(pc, &u, &v)) {
            continue;
        }
        const double e = std::hypot(o.u - u, o.v - v);
        cost += huberCost(e, problem.huber);
        squares += e * e;
        ++count;
    }
    if (rms) {
        *rms = count > 0 ? std::sqrt(squares / count) : 0.0;
    }
    return cost;
}

} // namespace

double reprojectionError(const Pose& pose, const V3& point, const Intrinsics& intrinsics, double u, double v) {
    double pu = 0.0;
    double pv = 0.0;
    if (!intrinsics.project(pose.toCamera(point), &pu, &pv)) {
        return -1.0;
    }
    return std::hypot(u - pu, v - pv);
}

BundleReport bundleAdjust(BundleProblem* problem, int maximumIterations) {
    BundleReport report;
    BundleProblem& p = *problem;
    const int cameraCount = static_cast<int>(p.cameras.size());
    std::vector<int> block(static_cast<std::size_t>(cameraCount), -1);
    int freeCameras = 0;
    for (int c = 0; c < cameraCount; ++c) {
        if (c >= static_cast<int>(p.fixed.size()) || !p.fixed[static_cast<std::size_t>(c)]) {
            block[static_cast<std::size_t>(c)] = freeCameras++;
        }
    }
    const std::vector<int> intrinsicIndex = freeIndices(p.free);
    const int ni = static_cast<int>(intrinsicIndex.size());
    const int n = 6 * freeCameras + ni;
    const auto N = static_cast<std::size_t>(n);
    const int intrinsicOffset = 6 * freeCameras;
    // Observations grouped by point (CSR).
    const std::size_t pointCount = p.points.size();
    std::vector<int> start(pointCount + 1, 0);
    for (const Observation& o : p.observations) {
        ++start[static_cast<std::size_t>(o.point) + 1];
    }
    std::partial_sum(start.begin(), start.end(), start.begin());
    std::vector<int> order(p.observations.size());
    {
        std::vector<int> fill(start.begin(), start.end() - 1);
        for (std::size_t i = 0; i < p.observations.size(); ++i) {
            order[static_cast<std::size_t>(fill[static_cast<std::size_t>(p.observations[i].point)]++)] =
                static_cast<int>(i);
        }
    }
    // The profile of the reduced camera system: a camera row starts at the
    // earliest free camera it shares a point with; the intrinsics (last
    // rows) couple to everything.
    std::vector<int> first(N, 0);
    for (int c = 0; c < freeCameras; ++c) {
        for (int r = 0; r < 6; ++r) {
            first[static_cast<std::size_t>(6 * c + r)] = 6 * c;
        }
    }
    for (std::size_t point = 0; point < pointCount; ++point) {
        int lowest = freeCameras;
        for (int k = start[point]; k < start[point + 1]; ++k) {
            const int cb = block[static_cast<std::size_t>(p.observations[static_cast<std::size_t>(order[static_cast<std::size_t>(k)])].camera)];
            if (cb >= 0) {
                lowest = std::min(lowest, cb);
            }
        }
        for (int k = start[point]; k < start[point + 1]; ++k) {
            const int cb = block[static_cast<std::size_t>(p.observations[static_cast<std::size_t>(order[static_cast<std::size_t>(k)])].camera)];
            if (cb >= 0) {
                for (int r = 0; r < 6; ++r) {
                    int& f = first[static_cast<std::size_t>(6 * cb + r)];
                    f = std::min(f, 6 * lowest);
                }
            }
        }
    }
    // Weak priors keep the intrinsics where the data says nothing (a
    // focal length of a pure pan, the distortion of a narrow lens).
    const Intrinsics startIntrinsics = p.intrinsics;
    const double observationCount = static_cast<double>(std::max<std::size_t>(1, p.observations.size()));
    const auto priorWeight = [&](int index) {
        return index == 0 ? 1e-4 * observationCount / (startIntrinsics.fx * startIntrinsics.fx)
                          : 1e-6 * observationCount * startIntrinsics.fx * startIntrinsics.fx;
    };

    double rms = 0.0;
    double cost = problemCost(p, &rms);
    report.initialRms = rms;
    report.finalRms = rms;
    if (n == 0 && pointCount == 0) {
        return report;
    }
    double lambda = 1e-3;
    std::vector<double> u(N * N);
    std::vector<double> bc(N);
    // Per observation: the camera and intrinsics blocks of W (6 x 3, ni x 3)
    // and per point V (3 x 3) and its gradient.
    std::vector<double> wCamera(p.observations.size() * 18);
    std::vector<double> wIntrinsics(pointCount * static_cast<std::size_t>(std::max(1, ni)) * 3);
    std::vector<double> v(pointCount * 9);
    std::vector<double> bp(pointCount * 3);
    std::vector<double> s;
    std::vector<double> rhs;
    for (int iteration = 0; iteration < maximumIterations; ++iteration) {
        report.iterations = iteration + 1;
        std::fill(u.begin(), u.end(), 0.0);
        std::fill(bc.begin(), bc.end(), 0.0);
        std::fill(wIntrinsics.begin(), wIntrinsics.end(), 0.0);
        std::fill(v.begin(), v.end(), 0.0);
        std::fill(bp.begin(), bp.end(), 0.0);
        std::fill(wCamera.begin(), wCamera.end(), 0.0);
        for (std::size_t point = 0; point < pointCount; ++point) {
            double* vp = &v[point * 9];
            double* bpp = &bp[point * 3];
            double* wi = &wIntrinsics[point * static_cast<std::size_t>(std::max(1, ni)) * 3];
            for (int k = start[point]; k < start[point + 1]; ++k) {
                const std::size_t oi = static_cast<std::size_t>(order[static_cast<std::size_t>(k)]);
                const Observation& o = p.observations[oi];
                const Pose& pose = p.cameras[static_cast<std::size_t>(o.camera)];
                const V3 pc = pose.toCamera(p.points[point]);
                const Projection pr = project(pc, p.intrinsics, p.pixelAspect);
                if (!pr.ok) {
                    continue;
                }
                const double r[2] = {o.u - pr.u, o.v - pr.v};
                const double w = huberWeight(std::hypot(r[0], r[1]), p.huber);
                double jc[2][6];
                poseJacobian(pr, pc, jc);
                if (p.rotationOnly) {
                    for (auto& row : jc) {
                        row[3] = row[4] = row[5] = 0.0;
                    }
                }
                double jp[2][3];
                for (int row = 0; row < 2; ++row) {
                    for (int c = 0; c < 3; ++c) {
                        jp[row][c] = pr.dPc[row][0] * pose.rotation(0, c) + pr.dPc[row][1] * pose.rotation(1, c) +
                                     pr.dPc[row][2] * pose.rotation(2, c);
                    }
                }
                double ji[2][5];
                for (int row = 0; row < 2; ++row) {
                    for (int i = 0; i < ni; ++i) {
                        ji[row][i] = pr.dIntr[row][intrinsicIndex[static_cast<std::size_t>(i)]];
                    }
                }
                // Point block.
                for (int a = 0; a < 3; ++a) {
                    for (int b = 0; b < 3; ++b) {
                        vp[a * 3 + b] += w * (jp[0][a] * jp[0][b] + jp[1][a] * jp[1][b]);
                    }
                    bpp[a] += w * (jp[0][a] * r[0] + jp[1][a] * r[1]);
                }
                const int cb = block[static_cast<std::size_t>(o.camera)];
                if (cb >= 0) {
                    const std::size_t offset = static_cast<std::size_t>(6 * cb);
                    for (int a = 0; a < 6; ++a) {
                        for (int b = 0; b < 6; ++b) {
                            u[(offset + a) * N + offset + b] += w * (jc[0][a] * jc[0][b] + jc[1][a] * jc[1][b]);
                        }
                        bc[offset + a] += w * (jc[0][a] * r[0] + jc[1][a] * r[1]);
                        for (int b = 0; b < 3; ++b) {
                            wCamera[oi * 18 + static_cast<std::size_t>(a * 3 + b)] =
                                w * (jc[0][a] * jp[0][b] + jc[1][a] * jp[1][b]);
                        }
                        for (int i = 0; i < ni; ++i) {
                            const double value = w * (jc[0][a] * ji[0][i] + jc[1][a] * ji[1][i]);
                            u[(offset + a) * N + intrinsicOffset + i] += value;
                            u[(intrinsicOffset + i) * N + offset + a] += value;
                        }
                    }
                }
                for (int i = 0; i < ni; ++i) {
                    for (int j = 0; j < ni; ++j) {
                        u[(intrinsicOffset + i) * N + intrinsicOffset + j] +=
                            w * (ji[0][i] * ji[0][j] + ji[1][i] * ji[1][j]);
                    }
                    bc[static_cast<std::size_t>(intrinsicOffset + i)] += w * (ji[0][i] * r[0] + ji[1][i] * r[1]);
                    for (int b = 0; b < 3; ++b) {
                        wi[i * 3 + b] += w * (ji[0][i] * jp[0][b] + ji[1][i] * jp[1][b]);
                    }
                }
            }
        }
        for (int i = 0; i < ni; ++i) {
            const int index = intrinsicIndex[static_cast<std::size_t>(i)];
            const double weight = priorWeight(index);
            u[static_cast<std::size_t>(intrinsicOffset + i) * N + intrinsicOffset + i] += weight;
            bc[static_cast<std::size_t>(intrinsicOffset + i)] +=
                weight * (intrinsicValue(startIntrinsics, index) - intrinsicValue(p.intrinsics, index));
        }

        // Try steps with growing damping until one lowers the cost.
        bool accepted = false;
        for (int attempt = 0; attempt < 8 && !accepted; ++attempt) {
            s = u;
            for (std::size_t i = 0; i < N; ++i) {
                s[i * N + i] += lambda * s[i * N + i] + 1e-9;
            }
            rhs = bc;
            std::vector<double> vInverse(pointCount * 9, 0.0);
            std::vector<char> pointOk(pointCount, 0);
            for (std::size_t point = 0; point < pointCount; ++point) {
                double damped[9];
                std::copy(&v[point * 9], &v[point * 9] + 9, damped);
                for (int d = 0; d < 3; ++d) {
                    damped[d * 4] += lambda * damped[d * 4] + 1e-9;
                }
                pointOk[point] = invert3(damped, &vInverse[point * 9]) ? 1 : 0;
            }
            // Schur complement: S -= W V^-1 W^T, rhs -= W V^-1 bp, per point.
            struct Entry {
                std::size_t offset;
                int rows;
                const double* w; // rows x 3
            };
            std::vector<Entry> entries;
            std::vector<double> y;
            for (std::size_t point = 0; point < pointCount; ++point) {
                if (!pointOk[point]) {
                    continue;
                }
                entries.clear();
                for (int k = start[point]; k < start[point + 1]; ++k) {
                    const std::size_t oi = static_cast<std::size_t>(order[static_cast<std::size_t>(k)]);
                    const int cb = block[static_cast<std::size_t>(p.observations[oi].camera)];
                    if (cb >= 0) {
                        entries.push_back({static_cast<std::size_t>(6 * cb), 6, &wCamera[oi * 18]});
                    }
                }
                if (ni > 0) {
                    entries.push_back({static_cast<std::size_t>(intrinsicOffset), ni,
                                       &wIntrinsics[point * static_cast<std::size_t>(ni) * 3]});
                }
                const double* vi = &vInverse[point * 9];
                const double* bpp = &bp[point * 3];
                // Y = W V^-1 for every entry.
                std::size_t rowsTotal = 0;
                for (const Entry& e : entries) {
                    rowsTotal += static_cast<std::size_t>(e.rows);
                }
                y.assign(rowsTotal * 3, 0.0);
                std::size_t base = 0;
                for (const Entry& e : entries) {
                    for (int r = 0; r < e.rows; ++r) {
                        for (int c = 0; c < 3; ++c) {
                            y[(base + r) * 3 + c] = e.w[r * 3 + 0] * vi[0 * 3 + c] + e.w[r * 3 + 1] * vi[1 * 3 + c] +
                                                    e.w[r * 3 + 2] * vi[2 * 3 + c];
                        }
                        rhs[e.offset + r] -= y[(base + r) * 3 + 0] * bpp[0] + y[(base + r) * 3 + 1] * bpp[1] +
                                             y[(base + r) * 3 + 2] * bpp[2];
                    }
                    base += static_cast<std::size_t>(e.rows);
                }
                // Only the lower triangle (Cholesky reads nothing else).
                std::size_t baseA = 0;
                for (const Entry& a : entries) {
                    for (const Entry& b : entries) {
                        if (b.offset > a.offset) {
                            continue;
                        }
                        for (int r = 0; r < a.rows; ++r) {
                            const double* ya = &y[(baseA + r) * 3];
                            double* row = &s[(a.offset + r) * N + b.offset];
                            for (int c = 0; c < b.rows; ++c) {
                                row[c] -= ya[0] * b.w[c * 3 + 0] + ya[1] * b.w[c * 3 + 1] + ya[2] * b.w[c * 3 + 2];
                            }
                        }
                    }
                    baseA += static_cast<std::size_t>(a.rows);
                }
            }
            std::vector<double> step = rhs;
            if (n > 0) {
                if (!cholesky(n, s, first)) {
                    lambda *= 10.0;
                    continue;
                }
                choleskySolve(n, s, first, step);
            }
            // Back substitution and trial update.
            BundleProblem trial = p;
            for (int c = 0; c < cameraCount; ++c) {
                const int cb = block[static_cast<std::size_t>(c)];
                if (cb >= 0) {
                    applyPoseStep(&trial.cameras[static_cast<std::size_t>(c)], &step[static_cast<std::size_t>(6 * cb)]);
                }
            }
            if (ni > 0) {
                applyIntrinsicStep(&trial.intrinsics, p.pixelAspect, intrinsicIndex, &step[static_cast<std::size_t>(intrinsicOffset)]);
            }
            for (std::size_t point = 0; point < pointCount; ++point) {
                if (!pointOk[point]) {
                    continue;
                }
                double g[3] = {bp[point * 3], bp[point * 3 + 1], bp[point * 3 + 2]};
                for (int k = start[point]; k < start[point + 1]; ++k) {
                    const std::size_t oi = static_cast<std::size_t>(order[static_cast<std::size_t>(k)]);
                    const int cb = block[static_cast<std::size_t>(p.observations[oi].camera)];
                    if (cb < 0) {
                        continue;
                    }
                    const double* w = &wCamera[oi * 18];
                    for (int a = 0; a < 6; ++a) {
                        const double d = step[static_cast<std::size_t>(6 * cb + a)];
                        g[0] -= w[a * 3 + 0] * d;
                        g[1] -= w[a * 3 + 1] * d;
                        g[2] -= w[a * 3 + 2] * d;
                    }
                }
                if (ni > 0) {
                    const double* w = &wIntrinsics[point * static_cast<std::size_t>(ni) * 3];
                    for (int i = 0; i < ni; ++i) {
                        const double d = step[static_cast<std::size_t>(intrinsicOffset + i)];
                        g[0] -= w[i * 3 + 0] * d;
                        g[1] -= w[i * 3 + 1] * d;
                        g[2] -= w[i * 3 + 2] * d;
                    }
                }
                const double* vi = &vInverse[point * 9];
                const V3 delta{vi[0] * g[0] + vi[1] * g[1] + vi[2] * g[2], vi[3] * g[0] + vi[4] * g[1] + vi[5] * g[2],
                               vi[6] * g[0] + vi[7] * g[1] + vi[8] * g[2]};
                trial.points[point] = trial.points[point] + delta;
            }
            double trialRms = 0.0;
            const double trialCost = problemCost(trial, &trialRms);
            if (std::isfinite(trialCost) && trialCost < cost) {
                const double decrease = (cost - trialCost) / std::max(cost, 1e-300);
                p.cameras = std::move(trial.cameras);
                p.points = std::move(trial.points);
                p.intrinsics = trial.intrinsics;
                cost = trialCost;
                report.finalRms = trialRms;
                lambda = std::max(1e-9, lambda / 3.0);
                accepted = true;
                if (decrease < 1e-7) {
                    return report;
                }
            } else {
                lambda *= 4.0;
            }
        }
        if (!accepted) {
            break;
        }
    }
    return report;
}

double refinePose(Pose* pose, const std::vector<V3>& points, const std::vector<std::pair<double, double>>& pixels,
                  const Intrinsics& intrinsics, double threshold, int* inliers) {
    const auto evaluate = [&](const Pose& candidate, double* robust, int* count) {
        double squares = 0.0;
        int n = 0;
        double cost = 0.0;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const double e = reprojectionError(candidate, points[i], intrinsics, pixels[i].first, pixels[i].second);
            if (e < 0.0) {
                cost += 4.0 * threshold * threshold * 16.0; // behind: worst
                continue;
            }
            cost += huberCost(e, threshold);
            if (e <= 3.0 * threshold) {
                squares += e * e;
                ++n;
            }
        }
        *robust = cost;
        *count = n;
        return n > 0 ? std::sqrt(squares / n) : 1e9;
    };
    double cost = 0.0;
    int count = 0;
    double rms = evaluate(*pose, &cost, &count);
    for (int iteration = 0; iteration < 12; ++iteration) {
        double h[36] = {};
        double g[6] = {};
        for (std::size_t i = 0; i < points.size(); ++i) {
            const V3 pc = pose->toCamera(points[i]);
            const Projection pr = project(pc, intrinsics, intrinsics.fy / intrinsics.fx);
            if (!pr.ok) {
                continue;
            }
            const double r[2] = {pixels[i].first - pr.u, pixels[i].second - pr.v};
            const double w = huberWeight(std::hypot(r[0], r[1]), threshold);
            double j[2][6];
            poseJacobian(pr, pc, j);
            for (int a = 0; a < 6; ++a) {
                for (int b = 0; b < 6; ++b) {
                    h[a * 6 + b] += w * (j[0][a] * j[0][b] + j[1][a] * j[1][b]);
                }
                g[a] += w * (j[0][a] * r[0] + j[1][a] * r[1]);
            }
        }
        std::vector<double> l(h, h + 36);
        for (int d = 0; d < 6; ++d) {
            l[static_cast<std::size_t>(d * 7)] += 1e-6 * (1.0 + l[static_cast<std::size_t>(d * 7)]);
        }
        if (!cholesky(6, l)) {
            break;
        }
        std::vector<double> step(g, g + 6);
        choleskySolve(6, l, step);
        bool improved = false;
        for (double scale = 1.0; scale > 0.05 && !improved; scale *= 0.5) {
            Pose trial = *pose;
            double scaled[6];
            for (int a = 0; a < 6; ++a) {
                scaled[a] = step[static_cast<std::size_t>(a)] * scale;
            }
            applyPoseStep(&trial, scaled);
            double trialCost = 0.0;
            int trialCount = 0;
            const double trialRms = evaluate(trial, &trialCost, &trialCount);
            if (trialCost < cost) {
                const double decrease = (cost - trialCost) / std::max(cost, 1e-300);
                *pose = trial;
                cost = trialCost;
                count = trialCount;
                rms = trialRms;
                improved = true;
                if (decrease < 1e-8) {
                    iteration = 1000;
                }
            }
        }
        if (!improved) {
            break;
        }
    }
    if (inliers) {
        *inliers = count;
    }
    return rms;
}

} // namespace CameraSolver

// --- the segment solver ------------------------------------------------------

namespace {

using namespace CameraGeometry;
using namespace CameraSolver;
using EpipolarGeometry::Match;
using EpipolarGeometry::View;

struct SegmentInput {
    std::vector<const FeatureFrame*> frames; // contiguous frames of one segment
};

struct TrackObservation {
    int frame = 0; // local frame index
    double u = 0.0;
    double v = 0.0;
};

class SegmentSolver final {
public:
    SegmentSolver(const SegmentInput& input, const CameraSolveSettings& settings, const Intrinsics& intrinsics,
                  double pixelAspect, int height, const std::atomic<bool>* cancel)
        : input_(input), settings_(settings), k_(intrinsics), aspect_(pixelAspect), height_(height),
          cancel_(cancel) {
        const int count = static_cast<int>(input_.frames.size());
        for (int f = 0; f < count; ++f) {
            for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(f)]->points) {
                tracks_[o.id].push_back({f, o.x, o.y});
            }
        }
        poses_.assign(static_cast<std::size_t>(count), std::nullopt);
        threshold_ = settings_.outlierThreshold;
    }

    bool cancelled() const { return cancel_ && cancel_->load(); }

    // The whole segment: true if any camera was solved.
    bool solve() {
        const int count = static_cast<int>(input_.frames.size());
        if (count < 2) {
            return false;
        }
        chooseKeyframes();
        const std::vector<Start> starts = findStarts();
        if (starts.empty()) {
            nodal_ = true;
            return solveNodal();
        }
        // A flat scene has two starts that fit the first keyframes alike: each
        // is solved to the end, the whole segment decides.
        std::vector<Solution> solutions;
        for (const Start& start : starts) {
            solutions.push_back(solveFrom(start));
            if (cancelled()) {
                return false;
            }
        }
        Solution& best = *std::min_element(solutions.begin(), solutions.end(), [](const Solution& a, const Solution& b) {
            return a.misfit < b.misfit;
        });
        poses_ = std::move(best.poses);
        points_ = std::move(best.points);
        k_ = best.intrinsics;
        resectAll();
        return true;
    }

    const std::vector<std::optional<Pose>>& poses() const { return poses_; }
    const std::map<std::int32_t, V3>& points() const { return points_; }
    const Intrinsics& intrinsics() const { return k_; }
    int keyframeCount() const { return registeredKeyframes(); }
    bool nodal() const { return nodal_; }
    CameraFocalOrigin focalOrigin() const { return focalOrigin_; }
    double rotationDegrees() const { return rotationDegrees_; }
    double threshold() const { return threshold_; }

private:
    void chooseKeyframes() {
        const int count = static_cast<int>(input_.frames.size());
        double spacing = settings_.keyframeSpacing * height_;
        for (int round = 0; round < 6; ++round) {
            keyframes_.assign(1, 0);
            int last = 0;
            for (int f = 1; f < count; ++f) {
                const FeatureFrame& a = *input_.frames[static_cast<std::size_t>(last)];
                const FeatureFrame& b = *input_.frames[static_cast<std::size_t>(f)];
                std::unordered_map<std::int32_t, std::pair<float, float>> at;
                for (const FeatureObservation& o : a.points) {
                    at.emplace(o.id, std::pair{o.x, o.y});
                }
                std::vector<double> shift;
                for (const FeatureObservation& o : b.points) {
                    const auto found = at.find(o.id);
                    if (found != at.end()) {
                        shift.push_back(std::hypot(o.x - found->second.first, o.y - found->second.second));
                    }
                }
                double median = 0.0;
                if (!shift.empty()) {
                    std::nth_element(shift.begin(), shift.begin() + static_cast<long>(shift.size() / 2), shift.end());
                    median = shift[shift.size() / 2];
                }
                const bool lostMany = static_cast<double>(shift.size()) < 0.6 * static_cast<double>(a.points.size());
                if (median >= spacing || (lostMany && f - last >= 2) || f == count - 1) {
                    if (f == count - 1 && median < 0.25 * spacing && f - last < 2) {
                        continue; // the last frame is resected like any other
                    }
                    keyframes_.push_back(f);
                    last = f;
                }
            }
            if (keyframes_.size() <= 150) {
                break;
            }
            spacing *= 1.6;
        }
    }

    std::vector<Match> normalisedMatches(int a, int b, std::vector<std::int32_t>* ids) const {
        std::vector<Match> matches;
        ids->clear();
        const FeatureFrame& fa = *input_.frames[static_cast<std::size_t>(a)];
        std::unordered_map<std::int32_t, std::pair<float, float>> at;
        for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(b)]->points) {
            at.emplace(o.id, std::pair{o.x, o.y});
        }
        for (const FeatureObservation& o : fa.points) {
            const auto found = at.find(o.id);
            if (found == at.end()) {
                continue;
            }
            Match m;
            k_.normalize(o.x, o.y, &m.x0, &m.y0);
            k_.normalize(found->second.first, found->second.second, &m.x1, &m.y1);
            matches.push_back(m);
            ids->push_back(o.id);
        }
        return matches;
    }

    // Two solved keyframes, the first and `key`, and the points between them.
    struct Start {
        int key = 0;
        Pose second;
        std::vector<std::pair<std::int32_t, V3>> points;
        double score = 0.0;
    };

    // The start a second camera gives: enough points before both cameras, seen
    // under enough parallax.
    std::optional<Start> startOf(int key, const Pose& second, const std::vector<Match>& matches,
                                 const std::vector<std::int32_t>& ids, const std::vector<char>& inliers) const {
        const Pose first;
        Start start;
        start.key = key;
        start.second = second;
        std::vector<double> angles;
        for (std::size_t i = 0; i < matches.size(); ++i) {
            const std::vector<View> views{{&first, matches[i].x0, matches[i].y0}, {&second, matches[i].x1, matches[i].y1}};
            V3 point;
            if (!inliers[i] || !EpipolarGeometry::triangulate(views, &point) || point.z <= 0.0 ||
                second.toCamera(point).z <= 0.0) {
                continue;
            }
            angles.push_back(EpipolarGeometry::triangulationAngle(views, point));
            if (angles.back() > 0.5) {
                start.points.emplace_back(ids[i], point);
            }
        }
        if (angles.size() < 16 || start.points.size() < 12) {
            return std::nullopt;
        }
        std::nth_element(angles.begin(), angles.begin() + static_cast<long>(angles.size() / 2), angles.end());
        const double median = angles[angles.size() / 2];
        if (median < 1.0) {
            return std::nullopt;
        }
        start.score = static_cast<double>(start.points.size()) * std::min(median, 5.0);
        return start;
    }

    // The starts of the best pair of keyframes: one, for a flat scene up to
    // three; none without parallax.
    std::vector<Start> findStarts() const {
        std::vector<Start> starts;
        double bestScore = 0.0;
        const int candidates = std::min<int>(static_cast<int>(keyframes_.size()) - 1, 10);
        const double normalisedThreshold = threshold_ / k_.fx;
        for (int j = 1; j <= candidates; ++j) {
            std::vector<std::int32_t> ids;
            const std::vector<Match> matches = normalisedMatches(keyframes_[0], keyframes_[static_cast<std::size_t>(j)], &ids);
            if (matches.size() < 16) {
                continue;
            }
            std::vector<Start> found;
            const EpipolarGeometry::EpipolarFit fit =
                EpipolarGeometry::fitEpipolar(matches, normalisedThreshold, true, 256);
            const int explained = fit.ok ? fit.inlierCount : 0;
            Pose second;
            std::vector<V3> triangulated;
            std::vector<char> valid;
            if (explained >= 16 && EpipolarGeometry::decomposeEssential(fit.matrix, matches, fit.inliers, &second,
                                                                        &triangulated, &valid)) {
                if (std::optional<Start> start = startOf(keyframes_[static_cast<std::size_t>(j)], second, matches, ids, fit.inliers)) {
                    found.push_back(std::move(*start));
                }
            }
            // A plane explains nearly all of it: the essential matrix is then
            // any of many, the homography leaves two. Not while the focal length
            // is unknown: a pan under a wrong one looks like a plane.
            const EpipolarGeometry::EpipolarFit plane =
                settings_.solveFocal ? EpipolarGeometry::EpipolarFit{}
                                     : EpipolarGeometry::fitHomography(matches, normalisedThreshold);
            if (plane.ok && plane.inlierCount >= 16 && 10 * plane.inlierCount >= 9 * explained) {
                for (const Pose& pose : EpipolarGeometry::decomposeHomography(plane.matrix, matches, plane.inliers)) {
                    if (std::optional<Start> start = startOf(keyframes_[static_cast<std::size_t>(j)], pose, matches, ids, plane.inliers)) {
                        found.push_back(std::move(*start));
                    }
                }
            }
            const double before = bestScore;
            for (const Start& start : found) {
                bestScore = std::max(bestScore, start.score);
            }
            if (bestScore > before) {
                starts = std::move(found);
            }
        }
        return starts;
    }

    struct Solution {
        std::vector<std::optional<Pose>> poses; // of the keyframes
        std::map<std::int32_t, V3> points;
        Intrinsics intrinsics;
        double misfit = 0.0;
    };

    // The whole segment from one start: growth and global adjustment.
    Solution solveFrom(const Start& start) {
        const Intrinsics given = k_;
        poses_.assign(input_.frames.size(), std::nullopt);
        poses_[static_cast<std::size_t>(keyframes_[0])] = Pose{};
        poses_[static_cast<std::size_t>(start.key)] = start.second;
        points_ = {start.points.begin(), start.points.end()};
        adjust(false, 20);
        grow();
        if (!cancelled()) {
            finalAdjustment();
        }
        Solution solution{poses_, points_, k_, misfit()};
        k_ = given;
        return solution;
    }

    // Pixels per observation at the keyframes, each at most four thresholds; what
    // the solve does not explain counts as those.
    double misfit() const {
        const double most = 4.0 * threshold_;
        double sum = 0.0;
        std::size_t count = 0;
        for (const int f : keyframes_) {
            const auto& pose = poses_[static_cast<std::size_t>(f)];
            for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(f)]->points) {
                const auto point = points_.find(o.id);
                const double e = pose && point != points_.end() ? reprojectionError(*pose, point->second, k_, o.x, o.y) : -1.0;
                sum += e < 0.0 ? most : std::min(e, most);
                ++count;
            }
        }
        return count > 0 ? sum / static_cast<double>(count) : most;
    }

    int registeredKeyframes() const {
        int count = 0;
        for (const int f : keyframes_) {
            count += poses_[static_cast<std::size_t>(f)] ? 1 : 0;
        }
        return count;
    }

    // The pose of frame `f` from the triangulated points it sees, starting
    // at `prior`; nullopt with too few inliers.
    std::optional<Pose> resect(int f, const std::optional<Pose>& prior, double* rms, int* inliers) const {
        std::vector<V3> points;
        std::vector<std::pair<double, double>> pixels;
        std::vector<EpipolarGeometry::Correspondence3> normalised;
        for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(f)]->points) {
            const auto found = points_.find(o.id);
            if (found == points_.end()) {
                continue;
            }
            points.push_back(found->second);
            pixels.emplace_back(o.x, o.y);
            EpipolarGeometry::Correspondence3 c;
            c.point = found->second;
            k_.normalize(o.x, o.y, &c.x, &c.y);
            normalised.push_back(c);
        }
        if (points.size() < 8) {
            return std::nullopt;
        }
        std::optional<Pose> best;
        double bestRms = 1e18;
        int bestInliers = 0;
        const auto consider = [&](Pose pose) {
            int count = 0;
            const double error = refinePose(&pose, points, pixels, k_, threshold_, &count);
            if (count > bestInliers || (count == bestInliers && error < bestRms)) {
                best = pose;
                bestRms = error;
                bestInliers = count;
            }
        };
        if (prior) {
            consider(*prior);
        }
        // A poor prior (or none): the linear resection as a second start.
        if (!best || bestInliers < static_cast<int>(0.7 * static_cast<double>(points.size())) || bestRms > threshold_) {
            if (const std::optional<Pose> linear =
                    EpipolarGeometry::resectLinear(normalised, 2.0 * threshold_ / k_.fx, 128)) {
                consider(*linear);
            }
        }
        if (!best || bestInliers < 8) {
            return std::nullopt;
        }
        *rms = bestRms;
        *inliers = bestInliers;
        return best;
    }

    void triangulateNew(int f) {
        for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(f)]->points) {
            if (points_.count(o.id)) {
                continue;
            }
            std::vector<View> views;
            std::vector<std::pair<double, double>> pixels;
            const auto& observations = tracks_.at(o.id);
            for (const TrackObservation& t : observations) {
                const auto& pose = poses_[static_cast<std::size_t>(t.frame)];
                if (!pose || !isKeyframe(t.frame)) {
                    continue;
                }
                double x = 0.0;
                double y = 0.0;
                k_.normalize(t.u, t.v, &x, &y);
                views.push_back({&*pose, x, y});
                pixels.emplace_back(t.u, t.v);
            }
            if (views.size() < 2) {
                continue;
            }
            V3 point;
            if (!EpipolarGeometry::triangulate(views, &point) ||
                EpipolarGeometry::triangulationAngle(views, point) < 1.0) {
                continue;
            }
            bool good = true;
            for (std::size_t i = 0; i < views.size() && good; ++i) {
                const double e = reprojectionError(*views[i].pose, point, k_, pixels[i].first, pixels[i].second);
                good = e >= 0.0 && e < 2.0 * threshold_;
            }
            if (good) {
                points_[o.id] = point;
            }
        }
    }

    bool isKeyframe(int f) const { return std::binary_search(keyframes_.begin(), keyframes_.end(), f); }

    void grow() {
        triangulateNew(keyframes_[0]);
        int sinceAdjust = 0;
        for (std::size_t i = 1; i < keyframes_.size(); ++i) {
            if (cancelled()) {
                return;
            }
            const int f = keyframes_[i];
            if (!poses_[static_cast<std::size_t>(f)]) {
                // Prior: the nearest registered keyframe.
                std::optional<Pose> prior;
                for (std::size_t back = i; back-- > 0;) {
                    if (poses_[static_cast<std::size_t>(keyframes_[back])]) {
                        prior = poses_[static_cast<std::size_t>(keyframes_[back])];
                        break;
                    }
                }
                double rms = 0.0;
                int inliers = 0;
                const std::optional<Pose> pose = resect(f, prior, &rms, &inliers);
                if (!pose || inliers < 12) {
                    continue;
                }
                poses_[static_cast<std::size_t>(f)] = pose;
            }
            triangulateNew(f);
            if (++sinceAdjust >= 6) {
                adjust(false, 8);
                sinceAdjust = 0;
            }
        }
    }

    // A bundle adjustment over the registered keyframes and the points.
    void adjust(bool withIntrinsics, int iterations) {
        BundleProblem problem;
        std::vector<int> frameOf;
        std::map<int, int> cameraOf;
        for (const int f : keyframes_) {
            if (poses_[static_cast<std::size_t>(f)]) {
                cameraOf[f] = static_cast<int>(problem.cameras.size());
                problem.cameras.push_back(*poses_[static_cast<std::size_t>(f)]);
                problem.fixed.push_back(problem.cameras.size() == 1 ? 1 : 0);
                frameOf.push_back(f);
            }
        }
        std::vector<std::int32_t> ids;
        for (const auto& [id, point] : points_) {
            ids.push_back(id);
            problem.points.push_back(point);
        }
        for (std::size_t p = 0; p < ids.size(); ++p) {
            for (const TrackObservation& t : tracks_.at(ids[p])) {
                const auto camera = cameraOf.find(t.frame);
                if (camera != cameraOf.end()) {
                    problem.observations.push_back({camera->second, static_cast<int>(p), t.u, t.v});
                }
            }
        }
        problem.intrinsics = k_;
        problem.pixelAspect = aspect_;
        problem.huber = threshold_;
        if (withIntrinsics) {
            problem.free.focal = settings_.solveFocal;
            problem.free.k1 = settings_.distortion >= CameraDistortionMode::SolveK1;
            problem.free.k2 = settings_.distortion >= CameraDistortionMode::SolveK1K2;
            problem.free.tangential = settings_.distortion == CameraDistortionMode::SolveAll;
        }
        bundleAdjust(&problem, iterations);
        for (std::size_t c = 0; c < frameOf.size(); ++c) {
            poses_[static_cast<std::size_t>(frameOf[c])] = problem.cameras[c];
        }
        for (std::size_t p = 0; p < ids.size(); ++p) {
            points_[ids[p]] = problem.points[p];
        }
        k_ = problem.intrinsics;
    }

    void removeOutliers() {
        // Observations at keyframes above the threshold; points left with
        // fewer than two good keyframe observations or behind a camera.
        for (auto it = points_.begin(); it != points_.end();) {
            int good = 0;
            int bad = 0;
            for (const TrackObservation& t : tracks_.at(it->first)) {
                const auto& pose = poses_[static_cast<std::size_t>(t.frame)];
                if (!pose || !isKeyframe(t.frame)) {
                    continue;
                }
                const double e = reprojectionError(*pose, it->second, k_, t.u, t.v);
                if (e >= 0.0 && e <= threshold_) {
                    ++good;
                } else {
                    ++bad;
                }
            }
            if (good < 2 || bad > good) {
                it = points_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Global adjustment. When intrinsics are refined, tracks rejected under
    // the start lens (e.g. distorted ones near the edges) are triangulated
    // again with the refined lens, so the lens is fitted on the whole
    // picture, not only its centre.
    void finalAdjustment() {
        const bool intrinsics = settings_.solveFocal || settings_.distortion >= CameraDistortionMode::SolveK1;
        const int rounds = intrinsics ? 3 : 1;
        for (int round = 0; round < rounds && !cancelled(); ++round) {
            adjust(true, 40);
            for (const int f : keyframes_) {
                if (poses_[static_cast<std::size_t>(f)]) {
                    triangulateNew(f);
                }
            }
            removeOutliers();
        }
        adjust(true, 40);
    }

    void resectAll() {
        const int count = static_cast<int>(input_.frames.size());
        std::optional<Pose> previous;
        for (int f = 0; f < count; ++f) {
            if (cancelled()) {
                return;
            }
            const std::optional<Pose> keyPose = isKeyframe(f) ? poses_[static_cast<std::size_t>(f)] : std::nullopt;
            std::optional<Pose> prior = keyPose ? keyPose : previous;
            if (!prior) {
                for (const int k : keyframes_) {
                    if (poses_[static_cast<std::size_t>(k)]) {
                        prior = poses_[static_cast<std::size_t>(k)];
                        break;
                    }
                }
            }
            double rms = 0.0;
            int inliers = 0;
            std::optional<Pose> pose = keyPose;
            if (!keyPose) {
                pose = resect(f, prior, &rms, &inliers);
            }
            poses_[static_cast<std::size_t>(f)] = pose;
            if (pose) {
                previous = pose;
            }
        }
    }

    // A segment without parallax: rotation about the optical centre.
    // The largest rotation (degrees) between any two of `cameras`.
    static double largestRotation(const std::vector<Pose>& cameras) {
        double largest = 0.0;
        for (std::size_t i = 0; i < cameras.size(); ++i) {
            for (std::size_t j = i + 1; j < cameras.size(); ++j) {
                const M3 relative = cameras[i].rotation * cameras[j].rotation.transposed();
                const double c = std::clamp((relative(0, 0) + relative(1, 1) + relative(2, 2) - 1.0) * 0.5, -1.0, 1.0);
                largest = std::max(largest, std::acos(c) * 180.0 / 3.14159265358979323846);
            }
        }
        return largest;
    }

    bool solveNodal() {
        focalOrigin_ = settings_.solveFocal ? CameraFocalOrigin::StartValue : CameraFocalOrigin::Fixed;
        const int count = static_cast<int>(input_.frames.size());
        std::map<std::int32_t, V3> directions;
        const auto rayOf = [this](double u, double v) {
            double x = 0.0;
            double y = 0.0;
            k_.normalize(u, v, &x, &y);
            return normalized(V3{x, y, 1.0});
        };
        Pose current;
        for (int f = 0; f < count; ++f) {
            if (cancelled()) {
                return false;
            }
            const FeatureFrame& frame = *input_.frames[static_cast<std::size_t>(f)];
            if (f > 0) {
                std::vector<V3> from;
                std::vector<V3> to;
                for (const FeatureObservation& o : frame.points) {
                    const auto found = directions.find(o.id);
                    if (found != directions.end()) {
                        from.push_back(found->second);
                        to.push_back(rayOf(o.x, o.y));
                    }
                }
                if (from.size() < 8) {
                    poses_[static_cast<std::size_t>(f)] = std::nullopt;
                    continue;
                }
                M3 rotation = EpipolarGeometry::alignRotation(from, to);
                // One robust round: drop rays off by more than the threshold.
                const double limit = 2.0 * threshold_ / k_.fx;
                std::vector<V3> keptFrom;
                std::vector<V3> keptTo;
                for (std::size_t i = 0; i < from.size(); ++i) {
                    if (norm(rotation * from[i] - to[i]) < limit) {
                        keptFrom.push_back(from[i]);
                        keptTo.push_back(to[i]);
                    }
                }
                if (keptFrom.size() < 8) {
                    poses_[static_cast<std::size_t>(f)] = std::nullopt;
                    continue;
                }
                current.rotation = EpipolarGeometry::alignRotation(keptFrom, keptTo);
            }
            poses_[static_cast<std::size_t>(f)] = current;
            for (const FeatureObservation& o : frame.points) {
                if (!directions.count(o.id)) {
                    directions[o.id] = current.rotation.transposed() * rayOf(o.x, o.y);
                }
            }
        }
        // Points at a nominal distance along their direction (the depth of a
        // nodal shot is unknown); used for the error and the overlay.
        for (const auto& [id, direction] : directions) {
            points_[id] = direction * NodalDistance;
        }
        // A rotation-only adjustment over the keyframes tightens the result.
        BundleProblem problem;
        std::vector<int> frameOf;
        std::map<int, int> cameraOf;
        for (const int f : keyframes_) {
            if (poses_[static_cast<std::size_t>(f)]) {
                cameraOf[f] = static_cast<int>(problem.cameras.size());
                problem.cameras.push_back(*poses_[static_cast<std::size_t>(f)]);
                problem.fixed.push_back(problem.cameras.size() == 1 ? 1 : 0);
                frameOf.push_back(f);
            }
        }
        if (problem.cameras.size() >= 2) {
            std::vector<std::int32_t> ids;
            for (const auto& [id, point] : points_) {
                ids.push_back(id);
                problem.points.push_back(point);
            }
            for (std::size_t p = 0; p < ids.size(); ++p) {
                for (const TrackObservation& t : tracks_.at(ids[p])) {
                    const auto camera = cameraOf.find(t.frame);
                    if (camera != cameraOf.end()) {
                        problem.observations.push_back({camera->second, static_cast<int>(p), t.u, t.v});
                    }
                }
            }
            problem.intrinsics = k_;
            problem.pixelAspect = aspect_;
            problem.huber = threshold_;
            problem.rotationOnly = true;
            bundleAdjust(&problem, 20);
            // The focal length of a pan: a pure rotation still measures it
            // (how far the picture moves per degree), but only with enough
            // rotation; below that the start value (lens settings / camera
            // profile) stays and the segment says so (CameraFocalOrigin).
            rotationDegrees_ = largestRotation(problem.cameras);
            if (settings_.solveFocal) {
                if (rotationDegrees_ >= CameraTrackSegment::MinimumNodalFocalPan) {
                    BundleProblem focal = problem;
                    focal.free.focal = true;
                    const BundleReport report = bundleAdjust(&focal, 40);
                    const double ratio = focal.intrinsics.fx / k_.fx;
                    if (std::isfinite(ratio) && ratio > 0.25 && ratio < 4.0 &&
                        report.finalRms <= report.initialRms * 1.001) {
                        problem = std::move(focal);
                        k_ = problem.intrinsics;
                        focalOrigin_ = CameraFocalOrigin::Solved;
                    } else {
                        focalOrigin_ = CameraFocalOrigin::StartValue;
                    }
                } else {
                    focalOrigin_ = CameraFocalOrigin::StartValue;
                }
            }
            for (std::size_t p = 0; p < ids.size(); ++p) {
                points_[ids[p]] = normalized(problem.points[p]) * NodalDistance;
            }
            // Every frame's rotation again against the adjusted directions.
            for (int f = 0; f < count; ++f) {
                if (!poses_[static_cast<std::size_t>(f)]) {
                    continue;
                }
                std::vector<V3> from;
                std::vector<V3> to;
                for (const FeatureObservation& o : input_.frames[static_cast<std::size_t>(f)]->points) {
                    const auto found = points_.find(o.id);
                    if (found != points_.end()) {
                        const V3 predicted = poses_[static_cast<std::size_t>(f)]->rotation * normalized(found->second);
                        const V3 ray = rayOf(o.x, o.y);
                        if (norm(predicted - ray) < 2.0 * threshold_ / k_.fx) {
                            from.push_back(normalized(found->second));
                            to.push_back(ray);
                        }
                    }
                }
                if (from.size() >= 8) {
                    poses_[static_cast<std::size_t>(f)]->rotation = EpipolarGeometry::alignRotation(from, to);
                }
            }
        }
        return true;
    }

public:
    static constexpr double NodalDistance = 10.0;

private:
    const SegmentInput& input_;
    const CameraSolveSettings& settings_;
    Intrinsics k_;
    double aspect_ = 1.0;
    int height_ = 0;
    const std::atomic<bool>* cancel_ = nullptr;
    double threshold_ = 2.0;
    bool nodal_ = false;
    CameraFocalOrigin focalOrigin_ = CameraFocalOrigin::Fixed;
    double rotationDegrees_ = 0.0;
    std::map<std::int32_t, std::vector<TrackObservation>> tracks_;
    std::vector<int> keyframes_;
    std::vector<std::optional<Pose>> poses_;
    std::map<std::int32_t, V3> points_;
};

} // namespace

CameraTrackData solveCameraTrack(const FeatureTrackCache& features, const CameraSolveSettings& settings,
                                 const FrameRate& rate, const std::atomic<bool>* cancel,
                                 const std::function<void(const CameraSolveProgress&)>& progress) {
    CameraTrackData data;
    data.rate = rate;
    data.width = features.width;
    data.height = features.height;
    data.lens.focalMm = settings.focalMm;
    data.lens.filmbackWidthMm = settings.filmbackWidthMm;
    data.lens.filmbackHeightMm = settings.filmbackHeightMm;
    data.lens.pixelAspect = settings.pixelAspect;
    data.lens.k1 = settings.k1;
    data.lens.k2 = settings.k2;
    data.lens.p1 = settings.p1;
    data.lens.p2 = settings.p2;
    // Every frame gets an entry (status), solved or not.
    for (const FeatureFrame& frame : features.frames) {
        CameraTrackFrame out;
        out.frame = frame.frame;
        out.segment = frame.segment;
        out.flags = frame.flags & (CameraTrackFlags::SegmentStart | CameraTrackFlags::SceneCut |
                                   CameraTrackFlags::Dropout);
        out.focalMm = settings.focalMm;
        data.frames.push_back(out);
    }
    // Segments: runs of frames with the same segment id.
    std::vector<SegmentInput> segments;
    std::vector<std::pair<std::size_t, std::size_t>> ranges; // frame indices
    for (std::size_t i = 0; i < features.frames.size();) {
        const std::int32_t segment = features.frames[i].segment;
        std::size_t end = i + 1;
        while (end < features.frames.size() && features.frames[end].segment == segment) {
            ++end;
        }
        if (segment >= 0) {
            SegmentInput input;
            for (std::size_t f = i; f < end; ++f) {
                input.frames.push_back(&features.frames[f]);
            }
            segments.push_back(std::move(input));
            ranges.emplace_back(i, end);
        }
        i = end;
    }
    const Intrinsics start = intrinsicsOf(data.lens, data.width, data.height);
    double totalSquares = 0.0;
    int totalCount = 0;
    CameraLens solvedLens = data.lens;
    bool lensTaken = false;
    for (std::size_t s = 0; s < segments.size(); ++s) {
        if (cancel && cancel->load()) {
            break;
        }
        if (progress) {
            progress({static_cast<int>(s), static_cast<int>(segments.size())});
        }
        SegmentSolver solver(segments[s], settings, start, settings.pixelAspect, data.height, cancel);
        CameraTrackSegment summary;
        summary.first = segments[s].frames.front()->frame;
        summary.last = segments[s].frames.back()->frame;
        summary.solved = solver.solve();
        summary.nodal = solver.nodal();
        summary.rotationDegrees = solver.rotationDegrees();
        summary.focal = solver.nodal() ? solver.focalOrigin()
                        : settings.solveFocal ? CameraFocalOrigin::Solved
                                              : CameraFocalOrigin::Fixed;
        if (summary.solved) {
            const Intrinsics& k = solver.intrinsics();
            const double focalMm = focalMmOf(k.fx, data.lens, data.width);
            summary.focalMm = focalMm;
            if (!lensTaken) {
                // The lens of the package: the first solved segment's.
                solvedLens.focalMm = focalMm;
                solvedLens.k1 = k.k1;
                solvedLens.k2 = k.k2;
                solvedLens.p1 = k.p1;
                solvedLens.p2 = k.p2;
                lensTaken = true;
            }
            // Per frame: pose, error, confidence; per point: error.
            std::map<std::int32_t, std::pair<double, int>> pointErrors;
            double squares = 0.0;
            int count = 0;
            const auto& poses = solver.poses();
            const double threshold = solver.threshold();
            for (std::size_t f = 0; f < poses.size(); ++f) {
                CameraTrackFrame& out = data.frames[ranges[s].first + f];
                out.focalMm = focalMm;
                if (!poses[f]) {
                    out.flags |= CameraTrackFlags::FewFeatures;
                    continue;
                }
                double frameSquares = 0.0;
                int inliers = 0;
                for (const FeatureObservation& o : segments[s].frames[f]->points) {
                    const auto point = solver.points().find(o.id);
                    if (point == solver.points().end()) {
                        continue;
                    }
                    const double e = reprojectionError(*poses[f], point->second, k, o.x, o.y);
                    if (e < 0.0 || e > 3.0 * threshold) {
                        continue;
                    }
                    frameSquares += e * e;
                    ++inliers;
                    auto& entry = pointErrors[o.id];
                    entry.first += e * e;
                    ++entry.second;
                }
                if (inliers < 8) {
                    out.flags |= CameraTrackFlags::FewFeatures;
                    continue;
                }
                toTrackFrame(*poses[f], &out);
                out.flags |= CameraTrackFlags::Solved;
                out.tracks = inliers;
                out.error = static_cast<float>(std::sqrt(frameSquares / inliers));
                if (out.error > threshold) {
                    out.flags |= CameraTrackFlags::HighError;
                }
                const double share = std::min(1.0, inliers / 40.0);
                const double fit = std::exp(-0.5 * std::pow(out.error / threshold, 2.0));
                out.confidence = static_cast<float>(std::clamp(share * fit, 0.0, 1.0));
                squares += frameSquares;
                count += inliers;
            }
            for (const auto& [id, position] : solver.points()) {
                CameraTrackPoint point;
                point.id = id;
                point.segment = segments[s].frames.front()->segment;
                point.position = {position.x, position.y, position.z};
                const auto found = pointErrors.find(id);
                if (found != pointErrors.end() && found->second.second > 0) {
                    point.error = static_cast<float>(std::sqrt(found->second.first / found->second.second));
                    point.observations = found->second.second;
                }
                data.points.push_back(point);
            }
            summary.error = count > 0 ? std::sqrt(squares / count) : 0.0;
            summary.keyframes = solver.keyframeCount();
            summary.points = static_cast<std::int32_t>(solver.points().size());
            totalSquares += squares;
            totalCount += count;
            summary.solved = count > 0;
        } else {
            for (std::size_t f = ranges[s].first; f < ranges[s].second; ++f) {
                data.frames[f].flags |= CameraTrackFlags::FewFeatures;
            }
        }
        data.segments.push_back(summary);
    }
    data.lens = solvedLens;
    data.error = totalCount > 0 ? std::sqrt(totalSquares / totalCount) : 0.0;
    std::sort(data.points.begin(), data.points.end(),
              [](const CameraTrackPoint& a, const CameraTrackPoint& b) { return a.id < b.id; });
    return data;
}
