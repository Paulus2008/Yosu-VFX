// Volumes of which only the bricks that hold something are there: what they cost, that
// smoke leaves the size of its solver, that a step without room is noticed and done again;
// several volumes beside each other; blasts; and the same volume on finer voxels.

#include "SimulationLab.h"

#include <QGuiApplication>

#include <set>

namespace {

using namespace simlab;

double massOf(const std::vector<float>& scalars, const SimulationGrid& g) {
    double sum = 0.0;
    for (std::size_t i = 0; i < scalars.size(); i += 4) {
        sum += static_cast<double>(scalars[i]);
    }
    return sum * std::pow(static_cast<double>(g.voxel), 3.0);
}
SimulationRow emptied(SimulationRow row) { // gives off nothing any more
    row.values[SourceValues::Density] = row.values[SourceValues::Temperature] = 0.0F;
    return row;
}

// Every brick has a place of its own, and the table says the same as the list.
void testBricks(Lab& lab) {
    const SimulationMoment moment = volumeOf({solver(7, 2.0F), source(0.3F, 0.4F, 2.0F, 1.0F)}); // 1024
    SimulationState state;
    const double ms = lab.run([&](int) { return moment; }, 6, &state);
    const VolumeState& volume = state.volumes[0];
    std::vector<VolumeBricks::Row> rows;
    const VolumeBricks::Head head = lab.bricks(volume, &rows);
    std::set<std::uint32_t> places;
    std::set<std::uint32_t> given;
    for (const VolumeBricks::Row& row : rows) {
        places.insert(row.brick);
        given.insert(row.slot);
    }
    const double dense = static_cast<double>(volume.grid.voxels()) * 20.0 / 1048576.0;
    const double kept = static_cast<double>(volume.bytes()) / 1048576.0;
    std::printf("  1024^3: %u of %llu bricks, %.0f MB instead of %.0f MB, %.1f ms a frame\n", head.used, static_cast<unsigned long long>(volume.domain()), kept, dense, ms);
    check(volume.grid.size[0] == 1024 && head.lost == 0 && head.used > 100, "1024 along an edge, all of it with room");
    check(places.size() == rows.size() && given.size() == rows.size() && given.count(0) == 0, "no place is given away twice, and never the empty one");
    check(*given.rbegin() < static_cast<std::uint32_t>(volume.room), "all of them within the atlases");
    check(kept < 0.05 * dense, "less than a twentieth of a dense grid");
    lab.drop(state);
}

// The same smoke in a solver of its own size and in one it may leave.
void testExpand(Lab& lab) {
    const auto rising = [&](bool expands) {
        SimulationRow box = solver(0, 1.0F);
        box.values[SolverValues::Buoyancy] = 3.0F;
        box.values[SolverValues::Expand] = expands ? 1.0F : 0.0F;
        SimulationMoment feeding = volumeOf({box, source(0.6F, 0.3F, 4.0F, 1.0F)});
        SimulationMoment done = feeding;
        done.rows[1] = emptied(done.rows[1]);
        SimulationState state;
        lab.run([&](int frame) { return frame <= 6 ? feeding : done; }, 30, &state);
        const SimulationGrid g = state.volumes[0].grid;
        const std::vector<float> scalars = lab.scalars(state);
        double above = 0.0;
        for (int z = 0; z < g.size[2]; ++z) {
            for (int y = 0; y < g.size[1]; ++y) {
                for (int x = 0; x < g.size[0]; ++x) {
                    const std::size_t cell = static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z));
                    above += g.origin.y + (static_cast<float>(y) + 0.5F) * g.voxel > 1.0F ? static_cast<double>(scalars[cell * 4]) : 0.0;
                }
            }
        }
        const double mass = massOf(scalars, g);
        lab.drop(state);
        return std::array<double, 3>{mass, above * std::pow(static_cast<double>(g.voxel), 3.0) / std::max(mass, 1e-9), static_cast<double>(g.size[0])};
    };
    const auto bound = rising(false);
    const auto free = rising(true);
    const double fed = 4.0 * 4.0 / 3.0 * 3.14159265 * std::pow(0.15, 3.0) * 6.0 / 24.0;
    std::printf("  leaving the size: %.4f of %.4f kept instead of %.4f, %.0f %% of it above\n", free[0], fed, bound[0], free[1] * 100.0);
    check(free[2] == 3.0 * bound[2], "three times as far in every direction");
    check(free[1] > 0.5 && std::abs(free[0] / fed - 1.0) < 0.15, "smoke rises out of the size and all of it is there");
    check(bound[0] < 0.6 * free[0], "without Expand it is gone at the edge");
}

// Too little room is noticed, and the step is made again with more.
void testRoom(Lab& lab) {
    const SimulationMoment moment = volumeOf({solver(5, 2.0F), source(1.0F, 1.5F, 2.0F, 1.0F)}); // 512: some 65 000 bricks at once
    std::vector<std::uint64_t> steps;
    const std::vector<SimulationFrame> tight = lab.shown(moment, {3}, 0.02F, &steps);
    const std::vector<SimulationFrame> ample = lab.shown(moment, {3}, 1.0F);
    std::printf("  room: %zu bricks, %llu steps for 3\n", ample[0].volumes[0].bricks.size(), static_cast<unsigned long long>(steps[0]));
    check(ample[0].volumes[0].bricks.size() > 8000 && steps[0] > 3, "there was too little room at first");
    check(tight[0].volumes[0] == ample[0].volumes[0], "in the end it is the same, bit by bit");
}

// Forwards, back, and on again.
void testRepeats(Lab& lab) {
    SimulationRow row = solver(0, 2.0F);
    row.values[SolverValues::Vorticity] = 0.5F;
    const SimulationMoment moment = volumeOf({row, source(0.3F, 0.4F, 2.0F, 1.0F)});
    const std::vector<SimulationFrame> frames = lab.shown(moment, {22, 11, 22}, 1.0F);
    check(frames[0].volumes[0] == frames[2].volumes[0] && !(frames[1].volumes[0] == frames[0].volumes[0]), "from a mark on, wherever its bricks lie then: the same bits");
    const std::vector<SimulationFrame> baked = lab.shown(moment, {22}, 1.0F, nullptr, std::make_shared<const SimulationFrame>(frames[0]));
    check(baked[0].volumes[0] == frames[0].volumes[0], "and a bake on the GPU is what it was");
}

// Two solvers in one container do not know of each other.
void testSeveral(Lab& lab) {
    SimulationRow thin = solver(0, 2.0F);
    SimulationRow heavy = solver(1, 1.5F);
    heavy.values[SolverValues::Weight] = 3.0F;
    const SimulationRow smoke = source(0.3F, 0.4F, 2.0F, 1.0F);
    const SimulationRow dust = source(0.9F, 0.3F, 6.0F, 0.0F);
    SimulationMoment both;
    both.rows = {thin, smoke, heavy, dust};
    both.volumes.push_back({0, {1}});
    both.volumes.push_back({2, {3}});
    const SimulationFrame together = lab.shown(both, {14}, 1.0F)[0];
    const SimulationFrame first = lab.shown(volumeOf({thin, smoke}), {14}, 1.0F)[0];
    const SimulationFrame second = lab.shown(volumeOf({heavy, dust}), {14}, 1.0F)[0];
    require(together.volumes.size() == 2, "two volumes");
    check(together.volumes[0] == first.volumes[0] && together.volumes[1] == second.volumes[0], "each as if it were alone, bit by bit");
}

// Expansion: air streams out of the source on all sides, as much as it says.
void testBlast(Lab& lab) {
    SimulationRow blast = source(1.0F, 0.5F, 1.0F, 0.0F);
    blast.values[SourceValues::Expansion] = 6.0F;
    SimulationRow box = solver(0, 2.0F);
    box.values[SolverValues::Buoyancy] = 0.0F;
    box.values[SolverValues::Iterations] = 300.0F;
    const SimulationMoment moment = volumeOf({box, blast});
    SimulationState state;
    lab.run([&](int) { return moment; }, 2, &state);
    const SimulationGrid g = state.volumes[0].grid;
    const std::vector<float> flow = lab.velocity(state);
    const auto at = [&](int x, int y, int z, int part) {
        return static_cast<double>(flow[(static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z))) * 4 + static_cast<std::size_t>(part)]);
    };
    // Through the faces of a box round it.
    const int low = 64 - 20;
    const int high = 64 + 20;
    double out = 0.0;
    for (int a = low; a < high; ++a) {
        for (int b = low; b < high; ++b) {
            out += at(high, a, b, 0) - at(low, a, b, 0) + at(a, high, b, 1) - at(a, low, b, 1) + at(a, b, high, 2) - at(a, b, low, 2);
        }
    }
    out *= static_cast<double>(g.voxel) * static_cast<double>(g.voxel);
    const double meant = 6.0 * 4.0 / 3.0 * 3.14159265 * std::pow(0.25, 3.0);
    std::printf("  blast: %.3f m^3/s of %.3f, %.2f m/s beside it\n", out, meant, at(high, 64, 64, 0));
    check(std::abs(out / meant - 1.0) < 0.1, "as much air comes out as there comes to be");
    check(at(high, 64, 64, 0) > 0.1 && at(low, 64, 64, 0) < -0.1 && at(64, low, 64, 1) < -0.1, "on all sides");
    lab.drop(state);
}

// A front: air moves in it alone, outwards, as fast as it says, also if it crosses many
// cells in a step.
void testFront(Lab& lab) {
    SimulationRow box = solver(0, 2.0F);
    box.values[SolverValues::Buoyancy] = 0.0F;
    box.values[SolverValues::Iterations] = 300.0F;
    SimulationRow wave = rowOf(SimulationOp::Shockwave, ShockwaveValues::Count);
    constexpr float Speed = 6.0F;
    constexpr float Strength = 10.0F;
    constexpr float Width = 0.15F;
    constexpr float Reach = 2.0F;
    set(wave, ShockwaveValues::Position, {0.0F, 1.0F, 0.0F, 0.0F, Speed, Strength, Width, Reach});
    SimulationState state;
    lab.run([&](int) { return volumeOf({box, wave}); }, 2, &state);
    const SimulationGrid g = state.volumes[0].grid;
    const std::vector<float> flow = lab.velocity(state);
    const double from = Speed / 24.0; // where it was when the last step began, and at its end
    const double until = 2.0 * from;
    double off = 0.0;
    double most = 0.0;
    for (int x = 66; x < 120; ++x) { // along x through the middle
        const double r = (x - 64) * static_cast<double>(g.voxel);
        double wanted = 0.0; // the mean of the step, summed up
        constexpr int Parts = 2000;
        for (int i = 0; i < Parts; ++i) {
            const double q = (r - from - (until - from) * (i + 0.5) / Parts) / Width;
            wanted += std::abs(q) < 1.0 ? (1.0 - q * q) * (1.0 - q * q) / Parts : 0.0;
        }
        wanted *= Strength * std::pow(1.0 - r / Reach, 2.0);
        const std::size_t cell = static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (64U + static_cast<std::size_t>(g.size[1]) * 64U);
        const double got = static_cast<double>(flow[cell * 4]);
        off = std::max(off, std::abs(got - wanted));
        most = std::max(most, wanted);
    }
    std::printf("  front: at most %.2f m/s, off by %.2f\n", most, off);
    check(most > 1.0 && off < 0.12 * most, "the air in a front moves as worked out, before and behind it hardly");
    lab.drop(state);
}

SimulationRow upres(int finer, float turbulence) {
    SimulationRow row = rowOf(SimulationOp::VolumeUpres, UpresValues::Count);
    set(row, UpresValues::Finer, {static_cast<float>(finer), turbulence, 3.0F, 0.6F, 1.0F, 1.0F});
    return row;
}

// A coarse cell of the finer volume holds on average what the coarse one says, and in it
// there is more than an interpolation of that.
void testUpres(Lab& lab) {
    SimulationRow coarse = solver(0, 2.0F);
    coarse.values[SolverValues::Vorticity] = 0.5F;
    const SimulationRow smoke = source(0.3F, 0.4F, 6.0F, 2.0F);
    const SimulationFrame plain = lab.shown(volumeOf({coarse, smoke}), {24}, 1.0F)[0];
    double detail[2] = {};
    for (int finer = 0; finer < static_cast<int>(std::size(UpresFactors)); ++finer) {
        for (const float turbulence : {0.0F, 1.0F}) {
            SimulationMoment moment = volumeOf({coarse, smoke});
            SimulationMoment::Volume fine;
            fine.guide = 0;
            fine.solver = 2;
            fine.shown = true;
            moment.rows.push_back(upres(finer, turbulence));
            moment.volumes.push_back(fine);
            SimulationState state;
            const double ms = lab.run([&](int) { return moment; }, 24, &state);
            const int n = UpresFactors[finer];
            const SimulationGrid g = state.volumes[0].grid;
            const SimulationGrid f = state.volumes[1].grid;
            require(f.size[0] == g.size[0] * n, "so many times as fine");
            const std::vector<float> from = lab.scalars(state);
            // The middle of the plume alone: the whole of 1024^3 is 16 GB of floats.
            const VolumeFrame made = lab.frame(state).volumes[1];
            check(made.velocity.empty(), "it keeps no flow of its own");
            std::vector<double> means(from.size() / 4, 0.0);
            double sharp = 0.0;
            for (std::size_t b = 0; b < made.bricks.size(); ++b) {
                const std::int32_t across = f.size[0] / 8;
                const int bx = made.bricks[b] % across;
                const int by = made.bricks[b] / across % (f.size[1] / 8);
                const int bz = made.bricks[b] / across / (f.size[1] / 8);
                float cells[512];
                for (int c = 0; c < 512; ++c) {
                    qfloat16 h;
                    std::memcpy(&h, &made.scalars[(b * 512 + static_cast<std::size_t>(c)) * 4], 2);
                    cells[c] = static_cast<float>(h);
                    const int x = (bx * 8 + c % 8) / n;
                    const int y = (by * 8 + c / 8 % 8) / n;
                    const int z = (bz * 8 + c / 64) / n;
                    means[static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z))] += static_cast<double>(cells[c]) / (n * n * n);
                }
                for (int c = 0; c < 512; ++c) { // the second differences along x: what no straight line explains
                    sharp += c % 8 > 0 && c % 8 < 7 ? std::pow(static_cast<double>(cells[c - 1] - 2.0F * cells[c] + cells[c + 1]), 2.0) : 0.0;
                }
            }
            double off = 0.0;
            double all = 0.0;
            for (std::size_t i = 0; i < means.size(); ++i) {
                off += std::abs(means[i] - static_cast<double>(from[i * 4]));
                all += static_cast<double>(from[i * 4]);
            }
            detail[turbulence > 0.0F ? 1 : 0] = sharp;
            std::printf("  %d x finer, detail %.0f: shape off by %.2f %%, %.1f ms a frame, %.0f MB\n", n, static_cast<double>(turbulence), 100.0 * off / all, ms,
                        static_cast<double>(state.volumes[1].bytes()) / 1048576.0);
            check(off < 0.005 * all, QStringLiteral("%1 x: the coarse shape is kept, off by %2 %").arg(n).arg(100.0 * off / all));
            if (finer == 0) {
                check(lab.frame(state).volumes[0] == plain.volumes[0], "the coarse volume does not notice");
            }
            lab.drop(state);
        }
        check(detail[1] > (finer == 0 ? 1.2 : 1.5) * detail[0], QStringLiteral("%1 x: there is new detail, %2 times").arg(UpresFactors[finer]).arg(detail[1] / detail[0]));
    }
}

} // namespace

void testShared(Lab& lab) {
    SimulationRow row = solver(5, 2.0F);
    row.values[SolverValues::Vorticity] = 0.5F;
    lab.checkShared("smoke, 512", volumeOf({row, source(1.0F, 1.5F, 2.0F, 1.0F)}), 3, 2600ULL << 20);
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("no Vulkan device, skipped: %s\n", qPrintable(error));
        return finish("sparse_volume_upres_tests");
    }
    Lab lab;
    testBricks(lab);
    testExpand(lab);
    testRoom(lab);
    testRepeats(lab);
    testSeveral(lab);
    testBlast(lab);
    testFront(lab);
    testUpres(lab);
    testShared(lab);
    return finish("sparse_volume_upres_tests");
}
