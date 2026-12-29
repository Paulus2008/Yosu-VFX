#include "RobustMotionFit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace {

// Gaussian elimination with partial pivoting; `a` is n x n row major.
bool solveLinear(std::vector<double>& a, std::vector<double>& b, int n) {
    for (int column = 0; column < n; ++column) {
        int pivot = column;
        double best = std::abs(a[static_cast<std::size_t>(column * n + column)]);
        for (int row = column + 1; row < n; ++row) {
            const double value = std::abs(a[static_cast<std::size_t>(row * n + column)]);
            if (value > best) {
                best = value;
                pivot = row;
            }
        }
        if (!(best > 1e-15)) {
            return false;
        }
        if (pivot != column) {
            for (int k = 0; k < n; ++k) {
                std::swap(a[static_cast<std::size_t>(pivot * n + k)],
                          a[static_cast<std::size_t>(column * n + k)]);
            }
            std::swap(b[static_cast<std::size_t>(pivot)], b[static_cast<std::size_t>(column)]);
        }
        const double diagonal = a[static_cast<std::size_t>(column * n + column)];
        for (int row = column + 1; row < n; ++row) {
            const double factor = a[static_cast<std::size_t>(row * n + column)] / diagonal;
            if (factor == 0.0) {
                continue;
            }
            for (int k = column; k < n; ++k) {
                a[static_cast<std::size_t>(row * n + k)] -=
                    factor * a[static_cast<std::size_t>(column * n + k)];
            }
            b[static_cast<std::size_t>(row)] -= factor * b[static_cast<std::size_t>(column)];
        }
    }
    for (int row = n - 1; row >= 0; --row) {
        double sum = b[static_cast<std::size_t>(row)];
        for (int k = row + 1; k < n; ++k) {
            sum -= a[static_cast<std::size_t>(row * n + k)] * b[static_cast<std::size_t>(k)];
        }
        b[static_cast<std::size_t>(row)] = sum / a[static_cast<std::size_t>(row * n + row)];
        if (!std::isfinite(b[static_cast<std::size_t>(row)])) {
            return false;
        }
    }
    return true;
}

// Weighted normal equations: rows of the design matrix with their target.
class NormalEquations final {
public:
    explicit NormalEquations(int n) : n_(n), a_(static_cast<std::size_t>(n * n), 0.0),
                                       b_(static_cast<std::size_t>(n), 0.0) {}
    void add(const double* row, double target, double weight) {
        for (int i = 0; i < n_; ++i) {
            const double wi = weight * row[i];
            for (int j = 0; j < n_; ++j) {
                a_[static_cast<std::size_t>(i * n_ + j)] += wi * row[j];
            }
            b_[static_cast<std::size_t>(i)] += wi * target;
        }
    }
    std::optional<std::vector<double>> solve() {
        if (!solveLinear(a_, b_, n_)) {
            return std::nullopt;
        }
        return b_;
    }

private:
    int n_;
    std::vector<double> a_;
    std::vector<double> b_;
};

// Hartley normalisation: centroid to 0, mean distance sqrt(2).
struct Normalisation {
    double cx = 0.0;
    double cy = 0.0;
    double scale = 1.0;

    MotionMatrix matrix() const {
        MotionMatrix m;
        m.m = {scale, 0.0, -scale * cx, 0.0, scale, -scale * cy, 0.0, 0.0, 1.0};
        return m;
    }
};

Normalisation normalisation(const std::vector<Correspondence>& points, bool later) {
    Normalisation n;
    double weight = 0.0;
    for (const Correspondence& p : points) {
        n.cx += p.weight * (later ? p.x1 : p.x0);
        n.cy += p.weight * (later ? p.y1 : p.y0);
        weight += p.weight;
    }
    if (weight <= 0.0) {
        return n;
    }
    n.cx /= weight;
    n.cy /= weight;
    double distance = 0.0;
    for (const Correspondence& p : points) {
        distance += p.weight * std::hypot((later ? p.x1 : p.x0) - n.cx, (later ? p.y1 : p.y0) - n.cy);
    }
    distance /= weight;
    n.scale = distance > 1e-12 ? std::sqrt(2.0) / distance : 1.0;
    return n;
}

std::optional<MotionMatrix> solveTranslation(const std::vector<Correspondence>& points) {
    double sx = 0.0;
    double sy = 0.0;
    double weight = 0.0;
    for (const Correspondence& p : points) {
        sx += p.weight * (p.x1 - p.x0);
        sy += p.weight * (p.y1 - p.y0);
        weight += p.weight;
    }
    if (weight <= 0.0) {
        return std::nullopt;
    }
    return MotionMatrix::translation(sx / weight, sy / weight);
}

// x' = a x - b y + tx, y' = b x + a y + ty (in normalised coordinates).
std::optional<MotionMatrix> solveSimilarity(const std::vector<Correspondence>& points) {
    const Normalisation n0 = normalisation(points, false);
    const Normalisation n1 = normalisation(points, true);
    NormalEquations equations(4);
    for (const Correspondence& p : points) {
        const double x = (p.x0 - n0.cx) * n0.scale;
        const double y = (p.y0 - n0.cy) * n0.scale;
        const double u = (p.x1 - n1.cx) * n1.scale;
        const double v = (p.y1 - n1.cy) * n1.scale;
        const double rowX[4] = {x, -y, 1.0, 0.0};
        const double rowY[4] = {y, x, 0.0, 1.0};
        equations.add(rowX, u, p.weight);
        equations.add(rowY, v, p.weight);
    }
    const auto s = equations.solve();
    if (!s) {
        return std::nullopt;
    }
    MotionMatrix normalised;
    normalised.m = {(*s)[0], -(*s)[1], (*s)[2], (*s)[1], (*s)[0], (*s)[3], 0.0, 0.0, 1.0};
    const auto inverse1 = n1.matrix().inverse();
    if (!inverse1) {
        return std::nullopt;
    }
    return (*inverse1 * normalised * n0.matrix()).normalized();
}

std::optional<MotionMatrix> solveAffine(const std::vector<Correspondence>& points) {
    const Normalisation n0 = normalisation(points, false);
    const Normalisation n1 = normalisation(points, true);
    NormalEquations ex(3);
    NormalEquations ey(3);
    for (const Correspondence& p : points) {
        const double x = (p.x0 - n0.cx) * n0.scale;
        const double y = (p.y0 - n0.cy) * n0.scale;
        const double row[3] = {x, y, 1.0};
        ex.add(row, (p.x1 - n1.cx) * n1.scale, p.weight);
        ey.add(row, (p.y1 - n1.cy) * n1.scale, p.weight);
    }
    const auto sx = ex.solve();
    const auto sy = ey.solve();
    if (!sx || !sy) {
        return std::nullopt;
    }
    MotionMatrix normalised;
    normalised.m = {(*sx)[0], (*sx)[1], (*sx)[2], (*sy)[0], (*sy)[1], (*sy)[2], 0.0, 0.0, 1.0};
    const auto inverse1 = n1.matrix().inverse();
    if (!inverse1) {
        return std::nullopt;
    }
    return (*inverse1 * normalised * n0.matrix()).normalized();
}

// Linear DLT with h33 = 1 on normalised points.
std::optional<MotionMatrix> solveHomography(const std::vector<Correspondence>& points) {
    const Normalisation n0 = normalisation(points, false);
    const Normalisation n1 = normalisation(points, true);
    NormalEquations equations(8);
    for (const Correspondence& p : points) {
        const double x = (p.x0 - n0.cx) * n0.scale;
        const double y = (p.y0 - n0.cy) * n0.scale;
        const double u = (p.x1 - n1.cx) * n1.scale;
        const double v = (p.y1 - n1.cy) * n1.scale;
        const double rowX[8] = {x, y, 1.0, 0.0, 0.0, 0.0, -x * u, -y * u};
        const double rowY[8] = {0.0, 0.0, 0.0, x, y, 1.0, -x * v, -y * v};
        equations.add(rowX, u, p.weight);
        equations.add(rowY, v, p.weight);
    }
    const auto s = equations.solve();
    if (!s) {
        return std::nullopt;
    }
    MotionMatrix normalised;
    normalised.m = {(*s)[0], (*s)[1], (*s)[2], (*s)[3], (*s)[4], (*s)[5], (*s)[6], (*s)[7], 1.0};
    const auto inverse1 = n1.matrix().inverse();
    if (!inverse1) {
        return std::nullopt;
    }
    const MotionMatrix result = (*inverse1 * normalised * n0.matrix()).normalized();
    if (!result.isFinite()) {
        return std::nullopt;
    }
    return result;
}

class Random final {
public:
    explicit Random(std::uint32_t seed) : state_(seed ? seed : 1U) {}
    std::uint32_t next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint32_t>(n)); }

private:
    std::uint32_t state_;
};

// A minimal sample that cannot define the model (points on top of each
// other or, for 3+, collinear).
bool degenerate(const std::vector<Correspondence>& sample) {
    for (std::size_t i = 0; i < sample.size(); ++i) {
        for (std::size_t j = i + 1; j < sample.size(); ++j) {
            if (std::hypot(sample[i].x0 - sample[j].x0, sample[i].y0 - sample[j].y0) < 1e-6) {
                return true;
            }
        }
    }
    for (std::size_t i = 0; i + 2 < sample.size(); ++i) {
        for (std::size_t j = i + 1; j < sample.size(); ++j) {
            for (std::size_t k = j + 1; k < sample.size(); ++k) {
                const double area = (sample[j].x0 - sample[i].x0) * (sample[k].y0 - sample[i].y0) -
                                    (sample[k].x0 - sample[i].x0) * (sample[j].y0 - sample[i].y0);
                if (std::abs(area) < 1e-10) {
                    return true;
                }
            }
        }
    }
    return false;
}

// A fit that folds or flips the picture is no camera motion.
bool plausible(const MotionMatrix& motion) {
    if (!motion.isFinite()) {
        return false;
    }
    const MotionMatrix h = motion.normalized();
    const double determinant = h.m[0] * h.m[4] - h.m[1] * h.m[3];
    return determinant > 0.05 && determinant < 20.0 && std::abs(h.m[6]) < 5.0 &&
           std::abs(h.m[7]) < 5.0;
}

} // namespace

double residual(const MotionMatrix& motion, const Correspondence& point) {
    const auto mapped = motion.map(point.x0, point.y0);
    if (!mapped) {
        return 1e30;
    }
    return std::hypot(mapped->first - point.x1, mapped->second - point.y1);
}

std::optional<MotionMatrix> solveMotion(const std::vector<Correspondence>& points,
                                        MotionModel model) {
    if (static_cast<int>(points.size()) < minimumPoints(model)) {
        return std::nullopt;
    }
    std::optional<MotionMatrix> result;
    switch (model) {
    case MotionModel::Translation: result = solveTranslation(points); break;
    case MotionModel::TRS: result = solveSimilarity(points); break;
    case MotionModel::Affine: result = solveAffine(points); break;
    case MotionModel::Perspective: result = solveHomography(points); break;
    }
    if (result && !plausible(*result)) {
        return std::nullopt;
    }
    return result;
}

RobustFitResult fitMotion(const std::vector<Correspondence>& points,
                          const RobustFitSettings& settings) {
    RobustFitResult result;
    const int needed = minimumPoints(settings.model);
    const int count = static_cast<int>(points.size());
    if (count < needed) {
        return result;
    }
    double totalWeight = 0.0;
    for (const Correspondence& p : points) {
        totalWeight += p.weight;
    }
    if (totalWeight <= 0.0) {
        return result;
    }
    const double threshold = settings.threshold;
    const auto score = [&](const MotionMatrix& motion, std::vector<char>* mask) {
        double weight = 0.0;
        for (int i = 0; i < count; ++i) {
            const bool inlier = residual(motion, points[static_cast<std::size_t>(i)]) <= threshold;
            if (inlier) {
                weight += points[static_cast<std::size_t>(i)].weight;
            }
            if (mask) {
                (*mask)[static_cast<std::size_t>(i)] = inlier ? 1 : 0;
            }
        }
        return weight;
    };
    // 1. RANSAC: the largest weighted consensus of a minimal model.
    Random random(settings.seed ^ static_cast<std::uint32_t>(count * 2654435761U));
    MotionMatrix best = MotionMatrix::identity();
    double bestScore = -1.0;
    std::vector<Correspondence> sample(static_cast<std::size_t>(needed));
    int iterations = settings.iterations;
    for (int iteration = 0; iteration < iterations; ++iteration) {
        std::array<int, 4> picked{-1, -1, -1, -1};
        for (int k = 0; k < needed; ++k) {
            int index = 0;
            do {
                index = random.below(count);
            } while (std::find(picked.begin(), picked.begin() + k, index) != picked.begin() + k);
            picked[static_cast<std::size_t>(k)] = index;
            sample[static_cast<std::size_t>(k)] = points[static_cast<std::size_t>(index)];
            sample[static_cast<std::size_t>(k)].weight = 1.0;
        }
        if (needed > 1 && degenerate(sample)) {
            continue;
        }
        const std::optional<MotionMatrix> candidate = solveMotion(sample, settings.model);
        if (!candidate) {
            continue;
        }
        const double candidateScore = score(*candidate, nullptr);
        if (candidateScore > bestScore) {
            bestScore = candidateScore;
            best = *candidate;
            // Adaptive end: enough samples for 99 % confidence.
            const double ratio = std::clamp(candidateScore / totalWeight, 1e-6, 1.0 - 1e-9);
            // (A weak first consensus asks for billions: clamp before the
            // conversion, it would overflow int and end the search.)
            const double needIterations = std::min(
                static_cast<double>(settings.iterations),
                std::log(0.01) / std::log1p(-std::pow(ratio, static_cast<double>(needed))));
            iterations = std::min(iterations,
                                  std::max(iteration + 1, static_cast<int>(needIterations) + 8));
        }
    }
    if (bestScore <= 0.0) {
        return result;
    }
    // 2. IRLS with Huber weights on the consensus (and whatever joins it).
    MotionMatrix motion = best;
    const double huber = std::max(1e-12, settings.huber * threshold);
    std::vector<Correspondence> weighted;
    for (int refinement = 0; refinement < settings.refinements; ++refinement) {
        weighted.clear();
        for (const Correspondence& p : points) {
            const double r = residual(motion, p);
            if (r > 2.0 * threshold) {
                continue; // outlier of the current model
            }
            Correspondence q = p;
            q.weight = p.weight * (r <= huber ? 1.0 : huber / r);
            weighted.push_back(q);
        }
        const std::optional<MotionMatrix> refined = solveMotion(weighted, settings.model);
        if (!refined) {
            break;
        }
        const double change = refined->distance(motion);
        motion = *refined;
        if (change < 1e-9) {
            break;
        }
    }
    result.inlierMask.assign(points.size(), 0);
    const double inlierWeight = score(motion, &result.inlierMask);
    if (inlierWeight < bestScore * 0.8) {
        // The refinement drifted off the consensus: keep the RANSAC model.
        motion = best;
        score(motion, &result.inlierMask);
    }
    double squared = 0.0;
    double weight = 0.0;
    int inliers = 0;
    for (int i = 0; i < count; ++i) {
        if (!result.inlierMask[static_cast<std::size_t>(i)]) {
            continue;
        }
        const Correspondence& p = points[static_cast<std::size_t>(i)];
        const double r = residual(motion, p);
        squared += p.weight * r * r;
        weight += p.weight;
        ++inliers;
    }
    result.ok = inliers >= needed;
    result.motion = motion.normalized();
    result.inliers = inliers;
    result.inlierWeight = weight / totalWeight;
    result.rms = weight > 0.0 ? std::sqrt(squared / weight) : 0.0;
    return result;
}
