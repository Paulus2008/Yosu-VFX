// Particles beyond the memory of the GPU: chunk by chunk through a few megabytes gives the
// very bits of all of them at once, whatever they do; the force between neighbours; files
// larger than memory; frames read ahead.

#include "LiquidRows.h"
#include "SimulationLab.h"

#include "backend/Simulation/BakedFrames.h"
#include "backend/Simulation/SimulationFile.h"

#include <QDir>
#include <QFile>
#include <QBuffer>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QThread>

#include <thread>

#include <random>

using namespace simlab;

namespace {

constexpr std::uint64_t Megabyte = 1 << 20;

SimulationRow cloud(float rate, float most) {
    SimulationRow row = emitter(rate, most, 3.0F);
    row.values[EmitterValues::Shape] = static_cast<float>(EmitterShape::Box);
    set(row, EmitterValues::Position, {0.0F, 2.0F, 0.0F});
    set(row, EmitterValues::Size, {4.0F, 1.0F, 4.0F});
    row.values[EmitterValues::SpeedVariation] = 0.5F;
    row.values[EmitterValues::Spread] = 60.0F;
    row.values[EmitterValues::LifeVariation] = 0.4F;
    row.values[EmitterValues::Life] = 0.4F;
    return row;
}
SimulationRow childrenOf(SpawnTrigger trigger, float amount, float most, float rate = 0.0F) {
    SimulationRow row = rowOf(SimulationOp::Spawn, SpawnValues::Count);
    set(row, SpawnValues::Trigger, {static_cast<float>(trigger), amount, rate, most, 0.08F, 0.3F, 1.0F, 0.5F, 40.0F, 0.5F});
    row.values[SpawnValues::Group] = 1.0F;
    return row;
}
SimulationRow floorOf() {
    SimulationRow row = rowOf(SimulationOp::Collision, CollisionValues::Group + 1);
    row.values[CollisionValues::Source] = 1.0F;
    row.values[CollisionValues::Bounce] = 0.5F;
    row.values[CollisionValues::Floor] = 0.0F;
    return row;
}

struct Budgets {
    std::shared_ptr<MemoryTierManager> memory;
    ParticlePager::Budget paged;
};
Budgets budgets(std::uint64_t device, std::uint64_t host, const QString& directory) {
    MemoryTierManager::Settings settings;
    settings.hostBytes = host;
    settings.scratchDirectory = directory;
    Budgets out;
    out.memory = MemoryTierManager::create(settings);
    out.paged = {device, out.memory};
    return out;
}

void same(Lab& lab, const QString& what, const Lab::Timeline& at, int frames, int substeps, std::uint64_t device, std::uint64_t host, bool drive) {
    QTemporaryDir folder;
    QElapsedTimer clock;
    clock.start();
    const SimulationFrame whole = lab.bake(at, frames, substeps, {});
    const Budgets small = budgets(device, host, folder.path());
    ParticlePager::Statistics pages;
    const SimulationFrame paged = lab.bake(at, frames, substeps, small.paged, &pages);
    const MemoryTierManager::Statistics tiers = small.memory->statistics();
    std::int64_t alive = 0;
    std::int64_t different = 0;
    for (std::size_t b = 0; b < std::min(whole.blocks.size(), paged.blocks.size()); ++b) {
        for (std::int32_t i = 0; i < whole.blocks[b].count; ++i) {
            const ParticleRecord x = whole.blocks[b].at(i);
            const ParticleRecord y = i < paged.blocks[b].count ? paged.blocks[b].at(i) : ParticleRecord();
            alive += x.alive() ? 1 : 0;
            if (std::memcmp(&x, &y, sizeof x) != 0 && different++ < 3) {
                std::printf("block %zu, place %d: %g %g %g  %g %g %g  age %g of %g  %x %x\n          instead of %g %g %g  %g %g %g  age %g of %g  %x %x\n", b, i, y.x, y.y, y.z, y.vx, y.vy, y.vz,
                            y.age, y.life, y.sizeSeed, y.color, x.x, x.y, x.z, x.vx, x.vy, x.vz, x.age, x.life, x.sizeSeed, x.color);
            }
        }
    }
    check(pages.chunks > 0 && alive > 100000, QStringLiteral("%1: %2 of %3 particles live, %4 chunks went through").arg(what).arg(alive).arg(whole.particles()).arg(pages.chunks));
    for (std::size_t s = 0, b = 0; s < whole.systems.size(); ++s) {
        std::int64_t living = 0;
        for (std::int32_t from = 0; from < whole.systems[s].used; from += ParticleChunk::Particles, ++b) {
            for (std::int32_t i = 0; i < whole.blocks[b].count; ++i) {
                living += whole.blocks[b].at(i).alive() ? 1 : 0;
            }
        }
        check(living > 1000, QStringLiteral("%1: system %2 has %3").arg(what).arg(s).arg(living));
    }
    check(whole == paged, QStringLiteral("%1: the same bits chunk by chunk (%2 differ)").arg(what).arg(different));
    check(pages.deviceBytes <= device, QStringLiteral("%1: %2 of %3 MB on the GPU").arg(what).arg(pages.deviceBytes / Megabyte).arg(device / Megabyte));
    check(tiers.peakBytes <= host, QStringLiteral("%1: %2 of %3 MB in RAM").arg(what).arg(tiers.peakBytes / Megabyte).arg(host / Megabyte));
    check(!drive || (tiers.written > 0 && tiers.read > 0), QStringLiteral("%1: %2 MB to the drive, %3 MB back").arg(what).arg(tiers.written / Megabyte).arg(tiers.read / Megabyte));
    std::printf("%s: %d frames, %llu chunks, %llu MB moved, waited %.2f s, %lld ms with the comparison\n", qPrintable(what), frames, static_cast<unsigned long long>(pages.chunks),
                static_cast<unsigned long long>(pages.moved / Megabyte), pages.waited, static_cast<long long>(clock.elapsed()));
}

void testPages(Lab& lab) {
    SimulationMoment plain = systemOf({cloud(12e6F, 1.9e6F), force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F}), force(ForceKind::Turbulence, 4.0F, {0.0F, 0.0F, 0.0F}, 2.0F), floorOf()});
    same(lab, QStringLiteral("a stream that takes its oldest places again"), [&](int) { return plain; }, 6, 3, 21 * Megabyte, 60 * Megabyte, true);

    SimulationMoment two = plain;
    two.rows.push_back(cloud(5e6F, 700000.0F));
    two.systems.push_back({4, {1}, {3}});
    same(lab, QStringLiteral("two streams"), [&](int) { return two; }, 5, 2, 11 * Megabyte, 80 * Megabyte, true);

    for (const SpawnTrigger trigger : {SpawnTrigger::Birth, SpawnTrigger::Trail, SpawnTrigger::Collision, SpawnTrigger::Death}) {
        SimulationMoment family = systemOf({cloud(3e6F, 600000.0F), force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F}), floorOf()});
        family.rows[0].values[EmitterValues::Position + 1] = 0.6F;
        family.rows[0].values[EmitterValues::Life] = 0.15F;
        family.rows[0].values[EmitterValues::Direction + 1] = -1.0F;
        family.rows.push_back(childrenOf(trigger, 2.0F, 700000.0F, 8.0F));
        family.rows.push_back(childrenOf(SpawnTrigger::Death, 1.0F, 300000.0F));
        family.systems.push_back({3, {1}, {}, 0});
        family.systems.push_back({4, {1}, {}, 1});
        same(lab, QStringLiteral("children and grandchildren (%1)").arg(static_cast<int>(trigger)), [&](int) { return family; }, 5, 2, 64 * Megabyte, 100 * Megabyte, false);
    }

    SimulationMoment smoke = systemOf({cloud(6e6F, 800000.0F), force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F})});
    smoke.rows.push_back(solver(4, 6.0F)); // 384
    SimulationRow feed = rowOf(SimulationOp::ParticleSource, ParticleSourceValues::Group + 1);
    set(feed, ParticleSourceValues::Radius, {0.1F, 1.0F, 1.0F, 0.0F, 0.5F});
    smoke.rows.push_back(feed);
    smoke.volumes.push_back({2, {}, {{3, {0}}}});
    SimulationRow advect = rowOf(SimulationOp::Advect, AdvectValues::Group + 1);
    advect.values[AdvectValues::Weight] = 0.7F;
    advect.values[AdvectValues::Frequency] = 3.0F;
    smoke.rows.push_back(advect);
    smoke.systems[0].forces.push_back(4);
    smoke.systems[0].flows = {-1, 0};
    same(lab, QStringLiteral("feeding a volume whose flow carries them"), [&](int) { return smoke; }, 4, 2, 31 * Megabyte, 60 * Megabyte, false);
}

// Spray, foam and bubbles of a dam that breaks: born where the liquid says, whichever chunk
// that is. A liquid keeps no order, so what counts is the crowd, not who has which place.
void testWhitewater(Lab& lab) {
    using namespace WhitewaterValues;
    SimulationRow water = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
    water.values[LiquidSolverValues::Walls] = 1.0F;
    SimulationRow white = rowOf(SimulationOp::Whitewater, WhitewaterValues::Count);
    set(white, Amount, {300.0F, 1.0F, 1.0F, 1.0F, 12.0F, 20.0F, 1.5F, 0.5F, 3.0F, 1900000.0F, 5.0F, 0.2F, 0.1F, 2.0F, 7.0F});
    SimulationMoment dam = liquidOf({water, liquidSource(LiquidShape::Box, {-0.55F, 0.35F, 0.0F}, {0.5F, 0.7F, 0.64F})});
    dam.rows.push_back(white);
    dam.rows.push_back(floorOf());
    SimulationMoment::System system;
    system.emitter = 2;
    system.colliders = {3};
    dam.systems.push_back(system);
    SimulationMoment crowd = dam; // whose velocities are read before anything moves
    crowd.rows.push_back(force(ForceKind::Neighbours, 0.2F, {0.0F, 0.0F, 0.0F}));
    crowd.rows.back().values[ForceValues::Radius] = 0.02F;
    crowd.systems[0].forces.push_back(4);
    const std::pair<QString, const SimulationMoment*> scenes[] = {{QStringLiteral("whitewater"), &dam}, {QStringLiteral("whitewater whose drops push each other"), &crowd}};
    for (const auto& [what, scene] : scenes) {
        const auto at = [moment = scene](int) { return *moment; };
        const auto crowdOf = [&](const ParticlePager::Budget& budget, ParticlePager::Statistics* pages) {
            std::vector<std::array<std::uint32_t, ParticleChunk::Streams>> all;
            for (const ParticleRecord& p : lab.bake(at, 15, 2, budget, pages).records()) {
                if (p.alive()) {
                    std::memcpy(all.emplace_back().data(), &p, sizeof p);
                }
            }
            std::sort(all.begin(), all.end());
            return all;
        };
        QTemporaryDir folder;
        const Budgets small = budgets(48 * Megabyte, 60 * Megabyte, folder.path());
        ParticlePager::Statistics pages;
        const auto whole = crowdOf({}, nullptr);
        const auto paged = crowdOf(small.paged, &pages);
        std::printf("%s: %zu live, %zu chunk by chunk, %llu chunks\n", qPrintable(what), whole.size(), paged.size(), static_cast<unsigned long long>(pages.chunks));
        check(whole.size() > 300000 && whole.size() < 1900000 && pages.chunks > 60, QStringLiteral("%1: more than one chunk of them, and room for all").arg(what));
        check(whole == paged, QStringLiteral("%1: the same crowd chunk by chunk, bit by bit").arg(what));
        check(pages.deviceBytes <= 48 * Megabyte, QStringLiteral("%1: %2 of 48 MB on the GPU").arg(what).arg(pages.deviceBytes / Megabyte));
    }

    // Far more than there is room for: the oldest places are taken again, and mist trails them.
    SimulationMoment mist = dam;
    mist.rows[2].values[Amount] = 900.0F;
    mist.rows[2].values[Most] = 900000.0F;
    mist.rows.push_back(childrenOf(SpawnTrigger::Trail, 1.0F, 500000.0F, 6.0F));
    mist.systems.push_back({4, {}, {}, 0});
    QTemporaryDir folder;
    const Budgets small = budgets(48 * Megabyte, 100 * Megabyte, folder.path());
    std::int64_t live[2] = {};
    for (int run = 0; run < 2; ++run) {
        const SimulationFrame frame = lab.bake([&](int) { return mist; }, 15, 2, run == 0 ? ParticlePager::Budget() : small.paged);
        for (const ParticleRecord& p : frame.records()) {
            live[run] += p.alive() ? 1 : 0;
        }
    }
    std::printf("mist behind whitewater: %lld live, %lld chunk by chunk\n", static_cast<long long>(live[0]), static_cast<long long>(live[1]));
    check(live[0] > 1000000 && std::abs(live[0] - live[1]) < live[0] / 200, "as many chunk by chunk as at once when room runs out");
}

// Two particles, and a cloud of them.
void testNeighbours(Lab& lab) {
    SimulationRow push = force(ForceKind::Neighbours, 2.0F, {0.0F, 0.0F, 0.0F});
    push.values[ForceValues::Radius] = 0.2F;
    SimulationRow source = cloud(10000.0F, 10000.0F);
    set(source, EmitterValues::Size, {0.5F, 0.5F, 0.5F});
    source.values[EmitterValues::Speed] = 0.0F;
    source.values[EmitterValues::Life] = 100.0F;
    const auto spread = [&](float strength) {
        SimulationMoment moment = systemOf({source, push});
        moment.rows[1].values[ForceValues::Strength] = strength;
        const std::vector<ParticleRecord> all = lab.bake([&](int) { return moment; }, 24, 1, {}).records();
        double sum = 0.0;
        double way[3] = {};
        for (const ParticleRecord& p : all) {
            sum += p.x * p.x + (p.y - 2.0F) * (p.y - 2.0F) + p.z * p.z;
            way[0] += p.vx;
            way[1] += p.vy;
            way[2] += p.vz;
        }
        const double count = static_cast<double>(std::max<std::size_t>(all.size(), 1));
        return std::pair(std::sqrt(sum / count), std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]) / count);
    };
    const auto still = spread(0.0F);
    const auto apart = spread(2.0F);
    const auto together = spread(-2.0F);
    check(apart.first > still.first * 1.05, QStringLiteral("neighbours push each other apart: %1 -> %2 m").arg(still.first).arg(apart.first));
    check(together.first < still.first * 0.98, QStringLiteral("and pull each other in: %1 m").arg(together.first));
    std::printf("neighbours: %.4f m apart, %.4f still, %.4f drawn together\n", apart.first, still.first, together.first);
    check(apart.second < 0.05 * apart.first, QStringLiteral("the cloud as a whole stays where it is: %1 m/s").arg(apart.second));

    SimulationMoment many = systemOf({cloud(4e6F, 600000.0F), push});
    same(lab, QStringLiteral("neighbours in other chunks"), [&](int) { return many; }, 4, 2, 21 * Megabyte, 40 * Megabyte, false);
}

SimulationFrame randomFrame(std::int32_t step, std::int32_t particles) {
    std::mt19937 random(static_cast<std::uint32_t>(step));
    std::vector<ParticleRecord> records(static_cast<std::size_t>(particles));
    for (ParticleRecord& r : records) {
        const float v = static_cast<float>(random()) * 1e-9F;
        r = {v, v * 2.0F, -v, 1.0F, 0.0F, v, 0.5F, 1.0F, random(), random()};
    }
    SimulationFrame frame;
    frame.step = step;
    frame.add(records, particles + 5);
    frame.add({records.begin(), records.begin() + 10}, 10);
    return frame;
}

void testFiles() {
    QTemporaryDir folder;
    QString error;
    const std::int32_t large = 9 * ParticleChunk::Particles + 1234;
    const SimulationFrame frame = randomFrame(7, large);
    const QString path = folder.filePath(QStringLiteral("large.yosusim"));
    {
        QFile file(path);
        require(file.open(QIODevice::ReadWrite) && SimulationFile::write(file, frame, &error), error);
    }
    const auto paged = SimulationFile::read(path, false, &error);
    require(paged != nullptr, error);
    check(paged->pages && paged->blocks.empty(), "a frame of more than two million particles stays in its file");
    bool equal = paged->systems == frame.systems;
    for (std::size_t i = 0; i < frame.blocks.size(); ++i) {
        equal = equal && paged->block(i, &error) == frame.blocks[i];
    }
    check(equal, "and every chunk of it reads back bit by bit");
    const auto whole = SimulationFile::read(path, true, &error);
    check(whole && *whole == frame, "also all at once");
    QBuffer again;
    again.open(QIODevice::ReadWrite);
    QFile written(path);
    check(SimulationFile::write(again, *paged, &error) && written.open(QIODevice::ReadOnly) && again.data() == written.readAll(),
          "written from its pages it is the same file");

    const auto few = SimulationFile::thinned(paged, 500000, &error);
    require(few != nullptr, error);
    check(few->particles() <= 500000 && few->particles() > 400000, QStringLiteral("a preview has %1 of them").arg(few->particles()));
    check(std::abs(few->share * static_cast<double>(few->particles()) / static_cast<double>(frame.particles()) - 1.0) < 0.02,
          QStringLiteral("each stands for %1").arg(few->share));

    written.close();
    { // one bit in the middle
        QFile file(path);
        require(file.open(QIODevice::ReadWrite), "open");
        file.seek(file.size() / 2);
        char byte = 0;
        file.getChar(&byte);
        file.seek(file.size() / 2);
        file.putChar(static_cast<char>(byte ^ 1));
    }
    int broken = 0;
    const auto damaged = SimulationFile::read(path, false, &error);
    for (std::size_t i = 0; damaged && i < frame.blocks.size(); ++i) {
        broken += damaged->block(i, &error).words ? 0 : 1;
    }
    check(damaged && broken == 1, QStringLiteral("one wrong bit spoils one chunk and is noticed (%1)").arg(broken));
}

// A drive that refuses a frame for a moment does not end the bake.
void testRepeatedWrites() {
    QTemporaryDir folder;
    SimulationStore store(folder.path());
    QString error;
    require(store.begin(7, &error), error);
    const SimulationFrame frame = randomFrame(0, 1000);
    require(store.write(7, frame, &error), error);
    const QStringList found = QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    require(found.size() == 1, "one bake");
    const QDir bake(QDir(store.directory()).filePath(found.front()));
    const QString path = bake.filePath(bake.entryList({QStringLiteral("frame_*")}, QDir::Files).value(0));
    QFile::remove(path);
    require(QDir().mkpath(path), "something is in the way");
    std::thread away([&path] {
        QThread::msleep(250);
        QDir().rmdir(path);
    });
    const bool written = store.write(7, frame, &error);
    away.join();
    const auto back = SimulationFile::read(path, true, &error);
    check(written && back && *back == frame, QStringLiteral("a frame is written again after a failure (%1)").arg(error));
    QFile::remove(path);
    require(QDir().mkpath(path), "in the way for good");
    error.clear();
    check(!store.write(7, frame, &error) && !error.isEmpty(), "what never works is an error in the end");
}

void testReadAhead() {
    QTemporaryDir folder;
    SimulationStore store(folder.path());
    QString error;
    constexpr std::int32_t Last = 11;
    require(store.begin(5, &error), error);
    std::vector<SimulationFrame> frames;
    for (std::int32_t step = 0; step <= Last; ++step) {
        frames.push_back(randomFrame(step, 300000));
        require(store.write(5, frames.back(), &error), error);
    }
    require(store.finish({5, Last, QStringLiteral("test"), false, 0, false}, &error), error);
    BakedFrames played(store);
    bool right = true;
    QElapsedTimer clock;
    double slowest = 0.0;
    const auto show = [&](std::int32_t step) {
        clock.start();
        const auto frame = played.frame(5, step, false, &error);
        slowest = std::max(slowest, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
        right = right && frame && *frame == frames[static_cast<std::size_t>(std::clamp(step, 0, Last))];
    };
    show(0);
    slowest = 0.0;
    for (std::int32_t step = 1; step <= Last; ++step) {
        QThread::msleep(41);
        show(step);
    }
    const std::uint64_t forwards = played.ready();
    check(right && forwards >= 9, QStringLiteral("played at 24 a second %1 of 11 frames were there already, the longest wait %2 ms").arg(forwards).arg(slowest, 0, 'f', 1));
    for (std::int32_t step = Last - 1; step >= 0; --step) {
        QThread::msleep(41);
        show(step);
    }
    check(right && played.ready() >= forwards + 8, QStringLiteral("backwards as well (%1)").arg(played.ready() - forwards));
    show(8);
    show(2);
    show(99);
    check(right, "jumps give the right frame");
    store.remove(5);
    check(!played.frame(5, 3, false, &error) && !error.isEmpty(), "a removed bake is gone");
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testFiles();
    testRepeatedWrites();
    testReadAhead();
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("no Vulkan device, simulations skipped: %s\n", qPrintable(error));
        return finish("particle_engine_tests");
    }
    Lab lab;
    testPages(lab);
    testWhitewater(lab);
    testNeighbours(lab);
    return finish("particle_engine_tests");
}
