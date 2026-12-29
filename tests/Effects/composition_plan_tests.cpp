// CompositionProgram and CompositionPlan: a composition as dispatches over
// images. Checked by playing the plan with rectangles: every pixel a
// dispatch reads was written before by the right step and is still there.
// Then the memory of large graphs at 8K and the cost of planning. No GPU
// (the pictures: vulkan_tile_tests).

#include "Support/TestCheck.h"
#include "Support/TileGraphs.h"
#include "backend/Effects/Composition/CompositionPlan.h"

#include <chrono>
#include <vector>

using fxtest::check;

namespace {

constexpr std::uint64_t Megabyte = 1024 * 1024;

// Plays the plan; every image as one byte per pixel naming the value that
// lies there (small pictures only).
bool plays(const CompositionProgram& program, const CompositionPlan& plan) {
    struct Canvas {
        QSize size;
        std::vector<int> value; // -1 = nothing
        std::vector<int> x;     // picture position of the pixel
        std::vector<int> y;
    };
    std::vector<Canvas> images;
    for (const QSize& size : plan.imageSizes) {
        const auto count = static_cast<std::size_t>(size.width() * size.height());
        images.push_back({size, std::vector<int>(count, -1), std::vector<int>(count), std::vector<int>(count)});
    }
    const auto visit = [&](int value, const PixelRegion& area, const std::array<int, 2>& origin, bool write) {
        Canvas& image = images[static_cast<std::size_t>(plan.images[static_cast<std::size_t>(value)])];
        for (int y = area.y0; y < area.y1; ++y) {
            for (int x = area.x0; x < area.x1; ++x) {
                const int ix = x - origin[0];
                const int iy = y - origin[1];
                if (ix < 0 || iy < 0 || ix >= image.size.width() || iy >= image.size.height()) {
                    return false;
                }
                const auto at = static_cast<std::size_t>(iy * image.size.width() + ix);
                if (write) {
                    image.value[at] = value;
                    image.x[at] = x;
                    image.y[at] = y;
                } else if (image.value[at] != value || image.x[at] != x || image.y[at] != y) {
                    return false;
                }
            }
        }
        return true;
    };
    for (const CompositionPlan::Dispatch& dispatch : plan.dispatches) {
        const CompositionProgram::Step& step = program.steps[static_cast<std::size_t>(dispatch.step)];
        for (int i = 0; i < CompositionProgram::MaximumInputs; ++i) {
            const auto index = static_cast<std::size_t>(i);
            if (step.inputs[index] < 0 || program.isExternal(step.inputs[index])) {
                continue;
            }
            if (!visit(step.inputs[index], program.inputRegion(step, i, dispatch.target),
                       dispatch.inputOrigins[index], false)) {
                return false;
            }
        }
        if (!visit(step.output, dispatch.target, dispatch.targetOrigin, true)) {
            return false;
        }
    }
    const QSize size = program.sizes[static_cast<std::size_t>(program.result)];
    return plan.imageSizes[static_cast<std::size_t>(plan.images[static_cast<std::size_t>(program.result)])] == size &&
           visit(program.result, PixelRegion::whole(size), {0, 0}, false);
}

void testPlay() {
    const QSize size(200, 120);
    for (const TileGraph& graph : tileGraphs(size)) {
        CompositionInputs inputs;
        inputs.primary = {size, false};
        inputs.secondary = {graph.composition.hasSecondary ? QSize(90, 70) : QSize(), true};
        inputs.primaryMedia.assign(graph.composition.primaryMedia().size(), {QSize(64, 48), true});
        const CompositionProgram program = CompositionProgram::build(graph.composition, inputs);
        check(program.valid && !program.steps.empty(), QStringLiteral("%1: no program").arg(graph.name));
        const CompositionPlan whole = CompositionPlan::create(program, 16, ~std::uint64_t(0));
        check(!whole.isTiled() && whole.dispatches.size() == program.steps.size() && plays(program, whole),
              QStringLiteral("%1: the plan without tiles is wrong.").arg(graph.name));
        for (const std::uint64_t share : {2, 4, 1000}) {
            const CompositionPlan tiles = CompositionPlan::create(program, 16, whole.bytes / share);
            check(plays(program, tiles), QStringLiteral("%1: the plan with %2 x %3 tiles is wrong.")
                                             .arg(graph.name).arg(tiles.columns).arg(tiles.rows));
            check(tiles.bytes <= whole.bytes, QStringLiteral("%1: tiles need more memory.").arg(graph.name));
        }
    }
}

// Graphs of 20 and 50 nodes at 8K DCI in 32-bit float.
void testMemory() {
    const QSize size(8192, 4320);
    for (const int nodes : {20, 50}) {
        const FrameComposition composition = branchedGraph(nodes, size);
        CompositionInputs inputs;
        inputs.primary = {size, false};
        const CompositionProgram program = CompositionProgram::build(composition, inputs);
        const CompositionPlan whole = CompositionPlan::create(program, 16, ~std::uint64_t(0));
        const std::uint64_t budget = 4096 * Megabyte;
        const auto start = std::chrono::steady_clock::now();
        const CompositionPlan tiles = CompositionPlan::create(program, 16, budget);
        const double milliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::int64_t work = 0;
        std::int64_t least = 0;
        for (const auto& dispatch : tiles.dispatches) {
            work += dispatch.target.area();
        }
        for (const auto& dispatch : whole.dispatches) {
            least += dispatch.target.area();
        }
        std::printf("8K, %d nodes (%zu passes): %llu MB whole, %llu MB in %d x %d tiles, %d stages, %.0f %% more "
                    "pixels, planned in %.2f ms\n",
                    nodes, program.steps.size(), static_cast<unsigned long long>(whole.bytes / Megabyte),
                    static_cast<unsigned long long>(tiles.bytes / Megabyte), tiles.columns, tiles.rows, tiles.stages,
                    100.0 * (static_cast<double>(work) / static_cast<double>(least) - 1.0), milliseconds);
        check(whole.bytes > budget && tiles.bytes <= budget,
              QStringLiteral("The 8K graph with %1 nodes does not fit into 4 GB.").arg(nodes));
        check(work < least * (nodes > 20 ? 3 : 2), QStringLiteral("The halos cost too much."));
        check(milliseconds < 20.0, QStringLiteral("Planning takes %1 ms.").arg(milliseconds));
    }
}

} // namespace

int main() {
    testPlay();
    testMemory();
    return fxtest::finish("composition_plan_tests");
}
