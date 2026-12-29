#include "CompositionPlan.h"

#include <algorithm>
#include <limits>

namespace {

// Halos may add this share of work before the steps are cut into stages;
// the later values only when nothing else fits into the budget.
constexpr std::array<double, 3> Overheads{0.5, 1.5, 4.0};
// Tiles are not made smaller than this.
constexpr int MinimumTile = 16;

constexpr std::array<std::array<int, 2>, 6> Grids{{{2, 1}, {2, 2}, {4, 2}, {4, 4}, {8, 4}, {8, 8}}};

class Planner final {
public:
    Planner(const CompositionProgram& program, int bytesPerPixel)
        : program_(program), bytesPerPixel_(bytesPerPixel), written_(program.sizes.size(), -1),
          read_(program.sizes.size(), -1), regions_(program.sizes.size()), targets_(program.steps.size()) {
        const int count = stepCount();
        for (int index = 0; index < count; ++index) {
            const auto& step = stepAt(index);
            written_[at(step.output)] = index;
            for (const int input : step.inputs) {
                if (input >= 0) {
                    read_[at(input)] = index;
                }
            }
        }
        read_[at(program.result)] = count; // read by the caller
    }

    CompositionPlan plan(int columns, int rows, double overhead) {
        plan_ = {};
        overhead_ = overhead;
        plan_.columns = columns;
        plan_.rows = rows;
        plan_.stages = 0;
        lifetimes_.clear();
        for (int first = 0; first < stepCount();) {
            const int last = plan_.isTiled() ? stageEnd(first) : stepCount();
            addStage(first, last);
            first = last;
            ++plan_.stages;
        }
        assignImages();
        return std::move(plan_);
    }

private:
    struct Lifetime {
        int value = 0;
        int first = 0; // steps
        int last = 0;
        QSize extent;
    };

    static std::size_t at(int index) { return static_cast<std::size_t>(index); }
    int stepCount() const { return static_cast<int>(program_.steps.size()); }
    const CompositionProgram::Step& stepAt(int index) const { return program_.steps[at(index)]; }

    PixelRegion tileOf(const QSize& size, int tile) const {
        const int column = tile % plan_.columns;
        const int row = tile / plan_.columns;
        const auto edge = [](int length, int index, int count) {
            return static_cast<int>(std::int64_t(length) * index / count);
        };
        return PixelRegion{edge(size.width(), column, plan_.columns), edge(size.height(), row, plan_.rows),
                           edge(size.width(), column + 1, plan_.columns), edge(size.height(), row + 1, plan_.rows)}
            .within(size);
    }

    // Backwards through the steps [first, last): what each must write for
    // `tile`. Returns the pixels written.
    std::int64_t follow(int first, int last, int tile) {
        for (int index = first; index < last; ++index) {
            regions_[at(stepAt(index).output)] = {};
        }
        std::int64_t work = 0;
        for (int index = last - 1; index >= first; --index) {
            const auto& step = stepAt(index);
            const QSize size = program_.sizes[at(step.output)];
            PixelRegion& region = regions_[at(step.output)];
            if (!plan_.isTiled()) {
                region = PixelRegion::whole(size);
            } else if (read_[at(step.output)] >= last) {
                region = region.united(tileOf(size, tile)); // kept whole: every tile does its part
            }
            targets_[at(index)] = region;
            work += region.area();
            for (int i = 0; i < CompositionProgram::MaximumInputs; ++i) {
                const int input = step.inputs[at(i)];
                if (input >= 0 && written_[at(input)] >= first) {
                    regions_[at(input)] = regions_[at(input)].united(program_.inputRegion(step, i, region));
                }
            }
        }
        return work;
    }

    bool affordable(int first, int last) {
        std::int64_t whole = 0;
        for (int index = first; index < last; ++index) {
            whole += PixelRegion::whole(program_.sizes[at(stepAt(index).output)]).area();
        }
        const auto limit = static_cast<std::int64_t>(static_cast<double>(whole) * (1.0 + overhead_));
        std::int64_t work = 0;
        for (int tile = 0; tile < plan_.columns * plan_.rows; ++tile) {
            work += follow(first, last, tile);
            if (work > limit) {
                return false;
            }
        }
        return true;
    }

    // The longest stage from `first` whose halos stay affordable.
    int stageEnd(int first) {
        int good = first + 1; // one step alone has no halo
        int bad = stepCount() + 1;
        for (int length = 2; good < stepCount(); length *= 2) {
            const int last = std::min(first + length, stepCount());
            if (!affordable(first, last)) {
                bad = last;
                break;
            }
            good = last;
        }
        while (bad <= stepCount() && bad - good > 1) {
            const int middle = (good + bad) / 2;
            (affordable(first, middle) ? good : bad) = middle;
        }
        return good;
    }

    void addStage(int first, int last) {
        const bool tiled = plan_.isTiled();
        const std::size_t begin = lifetimes_.size();
        for (int index = first; index < last; ++index) {
            const int value = stepAt(index).output;
            const int end = read_[at(value)];
            const bool kept = tiled && end >= last;
            // Kept values are written by every tile of this stage and read by
            // every tile of the stage that needs them last.
            lifetimes_.push_back({value, kept ? first : index, end, kept ? program_.sizes[at(value)] : QSize(1, 1)});
        }
        for (int tile = 0; tile < plan_.columns * plan_.rows; ++tile) {
            follow(first, last, tile);
            for (int index = first; index < last; ++index) {
                const auto& step = stepAt(index);
                CompositionPlan::Dispatch dispatch;
                dispatch.step = index;
                dispatch.target = targets_[at(index)];
                Lifetime& lifetime = lifetimes_[begin + at(index - first)];
                lifetime.extent = lifetime.extent.expandedTo({dispatch.target.width(), dispatch.target.height()});
                dispatch.targetOrigin = origin(step.output, first, last);
                for (int i = 0; i < CompositionProgram::MaximumInputs; ++i) {
                    if (step.inputs[at(i)] >= 0) {
                        dispatch.inputOrigins[at(i)] = origin(step.inputs[at(i)], first, last);
                    }
                }
                plan_.dispatches.push_back(dispatch);
            }
        }
        if (tiled) {
            // Values from earlier stages stay until the last tile has read them.
            for (std::size_t i = 0; i < begin; ++i) {
                if (lifetimes_[i].last >= first && lifetimes_[i].last < last) {
                    lifetimes_[i].last = last - 1;
                }
            }
        }
    }

    std::array<int, 2> origin(int value, int first, int last) const {
        if (written_[at(value)] < first || read_[at(value)] >= last) {
            return {0, 0}; // whole
        }
        return {regions_[at(value)].x0, regions_[at(value)].y0};
    }

    // Linear scan: an image is reused as soon as its value is read for the
    // last time. A free image that is too small grows if that costs less than
    // another one.
    void assignImages() {
        plan_.images.assign(program_.sizes.size(), -1);
        std::stable_sort(lifetimes_.begin(), lifetimes_.end(),
                         [](const Lifetime& a, const Lifetime& b) { return a.first < b.first; });
        std::vector<int> busyUntil;
        const auto area = [](const QSize& size) { return std::int64_t(size.width()) * size.height(); };
        for (const Lifetime& lifetime : lifetimes_) {
            const bool result = lifetime.value == program_.result;
            int best = -1;
            std::int64_t bestGrowth = std::numeric_limits<std::int64_t>::max();
            for (std::size_t image = 0; image < busyUntil.size(); ++image) {
                const QSize size = plan_.imageSizes[image];
                // The caller reads the result as an image of its own size.
                if (busyUntil[image] >= lifetime.first || (result && size != lifetime.extent)) {
                    continue;
                }
                const std::int64_t growth = area(size.expandedTo(lifetime.extent)) - area(size);
                if (growth < bestGrowth) {
                    best = static_cast<int>(image);
                    bestGrowth = growth;
                }
            }
            if (best < 0 || bestGrowth >= area(lifetime.extent)) {
                best = static_cast<int>(busyUntil.size());
                busyUntil.push_back(-1);
                plan_.imageSizes.push_back(lifetime.extent);
            }
            plan_.imageSizes[at(best)] = plan_.imageSizes[at(best)].expandedTo(lifetime.extent);
            busyUntil[at(best)] = lifetime.last;
            plan_.images[at(lifetime.value)] = best;
        }
        for (const QSize& size : plan_.imageSizes) {
            plan_.bytes += static_cast<std::uint64_t>(area(size)) * static_cast<std::uint64_t>(bytesPerPixel_);
        }
    }

    const CompositionProgram& program_;
    const int bytesPerPixel_;
    std::vector<int> written_; // step that writes a value, -1 = an input
    std::vector<int> read_;    // last step that reads it
    std::vector<PixelRegion> regions_; // of the current tile, by value
    std::vector<PixelRegion> targets_; // of the current tile, by step
    std::vector<Lifetime> lifetimes_;
    CompositionPlan plan_;
    double overhead_ = 0.0;
};

} // namespace

CompositionPlan CompositionPlan::create(const CompositionProgram& program, int bytesPerPixel, std::uint64_t budget) {
    CompositionPlan best;
    if (program.steps.empty()) {
        best.images.assign(program.sizes.size(), -1);
        return best;
    }
    const QSize size = program.sizes[static_cast<std::size_t>(program.result)];
    Planner planner(program, bytesPerPixel);
    best = planner.plan(1, 1, 0.0);
    for (const double overhead : Overheads) {
        for (const auto& [columns, rows] : Grids) {
            if (best.bytes <= budget) {
                return best;
            }
            if (size.width() / columns < MinimumTile || size.height() / rows < MinimumTile) {
                break;
            }
            CompositionPlan plan = planner.plan(columns, rows, overhead);
            if (plan.bytes < best.bytes) {
                best = std::move(plan);
            }
        }
    }
    return best;
}
