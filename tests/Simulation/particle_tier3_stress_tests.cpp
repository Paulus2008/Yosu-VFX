// A hundred million particles through a budget that holds a fraction of them: GPU, RAM and
// scratch drive, simulated, drawn, written and read again, each one counted. The numbers
// are those of docs/ARCHITECTURE.md. Needs about 12 GB on the drive of the temporary files.

#include "SimulationStage.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Simulation/SimulationFile.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTimer>

#include <atomic>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

using namespace simstage;

namespace {

constexpr std::uint64_t Megabyte = 1 << 20;
constexpr std::int32_t Hundred = 100000000;
constexpr std::int32_t Seed = 7;

std::uint64_t ownMemory() { // of the process, in RAM
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    return counters.WorkingSetSize;
#else
    return 0;
#endif
}

// The least free and the most used while it lives.
class Watch final {
public:
    explicit Watch(const VulkanContext& context) : context_(context), free_(context.availableDeviceMemory()), least_(free_), before_(ownMemory()), most_(before_) {
        thread_ = std::thread([this] {
            while (!done_) {
                least_ = std::min(least_.load(), context_.availableDeviceMemory());
                most_ = std::max(most_.load(), ownMemory());
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
    }
    ~Watch() {
        done_ = true;
        thread_.join();
    }
    std::uint64_t device() const { return free_ > least_ ? free_ - least_ : 0; }
    std::uint64_t host() const { return most_ > before_ ? most_ - before_ : 0; }

private:
    const VulkanContext& context_;
    const std::uint64_t free_;
    std::atomic<std::uint64_t> least_;
    const std::uint64_t before_;
    std::atomic<std::uint64_t> most_;
    std::atomic<bool> done_{false};
    std::thread thread_;
};

SimulationMoment cloudOf(std::int32_t particles, ParticleLookKind look, float size, bool forces) {
    using namespace EmitterValues;
    SimulationRow row = emitter(look, size, 0.6F, {0.9F, 0.5F, 0.2F});
    row.values[Shape] = static_cast<float>(EmitterShape::Box);
    row.values[Rate] = static_cast<float>(particles) * 24.0F; // all of them in the first frame
    row.values[Most] = static_cast<float>(particles);
    for (int axis = 0; axis < 3; ++axis) {
        row.values[static_cast<std::size_t>(EmitterValues::Size + axis)] = 3.0F;
    }
    row.values[EmitterValues::Seed] = static_cast<float>(::Seed);
    SimulationMoment moment = particlesOf(std::move(row));
    if (forces) {
        SimulationRow gravity = rowOf(SimulationOp::Force, ForceValues::Group + 1);
        gravity.values[ForceValues::Strength] = 9.81F;
        gravity.values[ForceValues::Direction + 1] = -1.0F;
        SimulationRow swirl = rowOf(SimulationOp::Force, ForceValues::Group + 1);
        swirl.values[ForceValues::Kind] = static_cast<float>(ForceKind::Turbulence);
        swirl.values[ForceValues::Strength] = 2.0F;
        swirl.values[ForceValues::Response] = 1.0F;
        swirl.values[ForceValues::Frequency] = 1.0F;
        swirl.values[ForceValues::Octaves] = 2.0F;
        moment.rows.push_back(gravity);
        moment.rows.push_back(swirl);
        moment.systems[0].forces = {1, 2};
    }
    return moment;
}
// Born in the first frame, all of them, and never again.
class Once final : public SimulationTimeline {
public:
    explicit Once(SimulationMoment moment) : moment_(std::move(moment)) {}
    SimulationMoment at(std::int64_t step) const override {
        SimulationMoment now = moment_;
        now.rows[0].values[EmitterValues::Rate] *= step <= 1 ? 1.0F : 0.0F;
        return now;
    }

private:
    SimulationMoment moment_;
};
std::shared_ptr<MemoryTierManager> memoryOf(std::uint64_t bytes, const QString& directory) {
    MemoryTierManager::Settings settings;
    settings.hostBytes = bytes;
    settings.scratchDirectory = directory;
    return MemoryTierManager::create(settings);
}

// What is drawn does not depend on where the particles lie.
void testPictures(Stage& stage) {
    QTemporaryDir folder;
    constexpr std::int32_t Few = 1500000;
    for (const auto look : {ParticleLookKind::Solid, ParticleLookKind::Soft}) {
        Scene3D scene;
        scene.addMesh("wall", MeshPrimitives::plane(), unlit(0.1F, 0.1F, 0.4F), facing(-0.5F));
        SceneLight light;
        light.kind = LightKind::Directional;
        light.shadow.enabled = true;
        scene.addLight("sun", light, axisRotation(0, -45.0F));
        const auto recipe = recipeOf(cloudOf(Few, look, 0.02F, true), 3, 100 + static_cast<std::uint64_t>(look));
        scene.addSimulation("s", {recipe, true, false}, Mat4::identity());
        const auto picture = [&](bool moments) {
            const SceneFrameData data = stage.dataOf(scene);
            std::vector<SceneFrameData> times(3, data);
            for (std::size_t i = 0; i < times.size(); ++i) {
                times[i].simulations[0].later = static_cast<float>(i) * 0.004F;
            }
            SceneRenderJob job{data};
            job.precision = Render3DOptions::Precision::Float;
            job.simulations = &stage.source;
            job.moments = moments ? &times : nullptr;
            QImage image;
            QString error;
            require(stage.renderer->render(job, SceneLayer::Picture, &image, &error), error);
            check(stage.renderer->simulationError().isEmpty(), stage.renderer->simulationError());
            return image;
        };
        stage.renderer->setParticleBudget({});
        const QImage whole = picture(false);
        const QImage blurred = picture(true);
        const QImage depth = stage.shoot(scene, SceneLayer::Depth);
        const auto memory = memoryOf(50 * Megabyte, folder.path());
        stage.renderer->setParticleBudget({11 * Megabyte, memory});
        const QImage paged = picture(false);
        const QString name = look == ParticleLookKind::Solid ? QStringLiteral("spheres") : QStringLiteral("discs");
        check(stage.renderer->statistics().particlePages.chunks > 0, "chunk by chunk");
        check(sameBits(whole, paged), QStringLiteral("%1: the picture of paged particles is the same bit by bit").arg(name));
        check(sameBits(depth, stage.shoot(scene, SceneLayer::Depth)), QStringLiteral("%1: the distance as well").arg(name));
        // One list for all moments, taken a little wider: thinned like its nearest view.
        const QImage pagedBlur = picture(true);
        double off = 0.0;
        double sum = 0.0;
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                off += std::abs(pixelAt(blurred, x, y).r - pixelAt(pagedBlur, x, y).r);
                sum += pixelAt(blurred, x, y).r;
            }
        }
        check(sum > 0.0 && off < 0.01 * sum, QStringLiteral("%1: motion blur differs by %2 %").arg(name).arg(off / std::max(sum, 1e-9) * 100.0));

        // The same from a file.
        SimulationFrame frame;
        QString error;
        require(stage.renderer->simulate(*recipe, stage.source, {}, &frame, &error), error);
        check(frame.pages != nullptr, "a bake reads them from where they lie");
        const QString path = folder.filePath(QStringLiteral("few.yosusim"));
        QFile file(path);
        require(file.open(QIODevice::ReadWrite | QIODevice::Truncate) && SimulationFile::write(file, frame, &error), error);
        file.close();
        stage.source.laid = SimulationFile::read(path, false, &error);
        require(stage.source.laid != nullptr, error);
        check(sameBits(whole, picture(false)), QStringLiteral("%1: read from the bake the picture is the same").arg(name));
        stage.source.laid = nullptr;
        stage.renderer->setParticleBudget({});
    }
}

std::uint32_t scramble(std::uint32_t v) { // Shaders/Simulation/simulation.glsl
    const std::uint32_t state = v * 747796405U + 2891336453U;
    const std::uint32_t word = ((state >> ((state >> 28U) + 4U)) ^ state) * 277803737U;
    return (word >> 22U) ^ word;
}
std::uint64_t hashOf(const ParticleBlock& block) {
    std::atomic<std::uint64_t> sum{0};
    parallelFor(ParticleChunk::Streams, [&](int from, int to) {
        for (int s = from; s < to; ++s) {
            std::uint64_t hash = 0x9E3779B97F4A7C15ULL + static_cast<std::uint64_t>(s);
            for (std::int32_t i = 0; i < block.count; ++i) {
                hash = (hash ^ block.stream(s)[i]) * 0xD6E8FEB86659FD93ULL;
                hash ^= hash >> 32U;
            }
            sum += hash;
        }
    }, 1);
    return sum;
}

void hundredMillion(Stage& stage) {
    QTemporaryDir folder;
    if (QStorageInfo(folder.path()).bytesAvailable() < qint64(20) << 30) {
        std::printf("less than 20 GB free for temporary files: the 100,000,000 are skipped\n");
        return;
    }
    constexpr std::uint64_t Device = 64 * Megabyte;
    constexpr std::uint64_t Host = 1024 * Megabyte;
    constexpr int Frames = 4;
    const auto memory = memoryOf(Host, folder.path());
    stage.renderer->setParticleBudget({Device, memory});
    const Watch watch(*stage.context);
    const auto recipeAt = [moment = cloudOf(Hundred, ParticleLookKind::Soft, 0.004F, true)](std::int32_t step) {
        const auto recipe = recipeOf(moment, step, 200);
        recipe->timeline = std::make_shared<const Once>(moment);
        return recipe;
    };
    QString error;
    SimulationFrame frame;
    QElapsedTimer clock;
    double stepping = 0.0;
    MemoryTierManager::Statistics before = memory->statistics();
    double drive = 0.0;
    for (int step = 1; step <= Frames; ++step) {
        clock.start();
        require(stage.renderer->simulate(*recipeAt(step), stage.source, {}, &frame, &error), error);
        const double seconds = static_cast<double>(clock.nsecsElapsed()) * 1e-9;
        const MemoryTierManager::Statistics now = memory->statistics();
        std::printf("frame %d simulated in %.2f s; drive: %.0f MB written, %.0f MB read, %.0f MB/s both ways\n", step, seconds,
                    static_cast<double>(now.written - before.written) / 1e6, static_cast<double>(now.read - before.read) / 1e6,
                    static_cast<double>(now.written - before.written + now.read - before.read) / 1e6 / seconds);
        if (step > 1) {
            stepping += seconds;
            drive += static_cast<double>(now.written - before.written + now.read - before.read);
        }
        before = now;
    }
    check(frame.pages && frame.particles() == Hundred, QStringLiteral("there are %1 of them").arg(frame.particles()));
    std::printf("100,000,000 particles: %.2f s a frame, %.0f MB/s from and to the drive\n", stepping / (Frames - 1), drive / 1e6 / stepping);

    // Every one is there, itself, and where it can be.
    clock.start();
    const std::vector<std::int32_t> counts = frame.blockCounts();
    std::vector<std::uint64_t> hashes;
    std::atomic<std::int64_t> alive{0};
    std::atomic<std::int64_t> wrong{0};
    for (std::size_t c = 0; c < counts.size(); ++c) {
        if (c + 4 < counts.size()) {
            frame.pages->prefetch(c + 4);
        }
        const ParticleBlock block = frame.pages->read(c, &error);
        require(block.words != nullptr, error);
        parallelFor(block.count, [&](int from, int to) {
            std::int64_t living = 0;
            std::int64_t bad = 0;
            for (std::int32_t i = from; i < to; ++i) {
                const ParticleRecord p = block.at(i);
                living += p.alive() ? 1 : 0;
                const std::uint32_t number = static_cast<std::uint32_t>(c * static_cast<std::size_t>(ParticleChunk::Particles)) + static_cast<std::uint32_t>(i);
                const bool itself = p.sizeSeed == (0x3C00U | (scramble(scramble(static_cast<std::uint32_t>(::Seed)) ^ number) & 0xFFFF0000U));
                // Three frames after its birth it fell, but not out of reach.
                const bool there = std::abs(p.x) < 2.5F && std::abs(p.z) < 2.5F && p.y > -3.0F && p.y < 2.5F && p.life == 100.0F && p.age > 0.0F && p.age <= Frames / 24.0F + 1e-3F;
                bad += itself && there ? 0 : 1;
            }
            alive += living;
            wrong += bad;
        }, 4096);
        hashes.push_back(hashOf(block));
    }
    check(alive == Hundred && wrong == 0, QStringLiteral("%1 live, %2 are not where they belong").arg(alive.load()).arg(wrong.load()));
    std::printf("all of them looked at in %.2f s: %lld alive, %lld wrong\n", static_cast<double>(clock.nsecsElapsed()) * 1e-9, static_cast<long long>(alive), static_cast<long long>(wrong));

    // Drawn from there: all of them seen, and most of them not.
    const auto drawn = [&](const char* what, bool among) {
        Scene3D scene;
        scene.addSimulation("s", {recipeAt(Frames), true, false}, among ? translation({0.0F, 0.0F, 4.0F}) : Mat4::identity());
        const SceneFrameData data = stage.dataOf(scene, 1920, 1080);
        SceneRenderJob job{data};
        job.simulations = &stage.source;
        QImage image;
        clock.start();
        require(stage.renderer->render(job, SceneLayer::Picture, &image, &error), error);
        const double seconds = static_cast<double>(clock.nsecsElapsed()) * 1e-9;
        check(stage.renderer->simulationError().isEmpty(), stage.renderer->simulationError());
        std::printf("%s: 1920 x 1080 in %.2f s\n", what, seconds);
        double covered = 0.0;
        for (int y = 0; y < image.height(); y += 8) {
            for (int x = 0; x < image.width(); x += 8) {
                covered += image.pixelColor(x, y).alphaF() > 0.02F ? 1.0 : 0.0;
            }
        }
        check(covered > 2000.0, QStringLiteral("%1: %2 of 32400 looked at show something").arg(QString::fromLatin1(what)).arg(covered));
    };
    drawn("drawn from RAM and drive, seen from afar", false);
    drawn("the same from among them", true);

    // To a bake and back.
    const QString path = folder.filePath(QStringLiteral("hundred.yosusim"));
    {
        QFile file(path);
        clock.start();
        require(file.open(QIODevice::ReadWrite) && SimulationFile::write(file, frame, &error), error);
        file.close();
        const double seconds = static_cast<double>(clock.nsecsElapsed()) * 1e-9;
        std::printf("written to a bake of %.0f MB in %.2f s (%.0f MB/s of particles)\n", static_cast<double>(QFileInfo(path).size()) / 1e6, seconds, Hundred * 40.0 / 1e6 / seconds);
    }
    const auto file = SimulationFile::read(path, false, &error);
    require(file != nullptr, error);
    check(file->pages && file->particles() == Hundred, "the bake has all of them");
    clock.start();
    std::atomic<int> different{0};
    parallelFor(static_cast<int>(counts.size()), [&](int from, int to) {
        for (int c = from; c < to; ++c) {
            QString failed;
            const ParticleBlock block = file->pages->read(static_cast<std::size_t>(c), &failed);
            std::uint64_t sum = 0;
            for (int s = 0; block.words && s < ParticleChunk::Streams; ++s) { // hashOf() on one thread
                std::uint64_t hash = 0x9E3779B97F4A7C15ULL + static_cast<std::uint64_t>(s);
                for (std::int32_t i = 0; i < block.count; ++i) {
                    hash = (hash ^ block.stream(s)[i]) * 0xD6E8FEB86659FD93ULL;
                    hash ^= hash >> 32U;
                }
                sum += hash;
            }
            different += sum == hashes[static_cast<std::size_t>(c)] ? 0 : 1;
        }
    }, 1);
    check(different == 0, QStringLiteral("read back bit by bit (%1 chunks differ)").arg(different.load()));
    std::printf("read back and compared in %.2f s: 100,000,000 written == read\n", static_cast<double>(clock.nsecsElapsed()) * 1e-9);
    stage.source.laid = file;
    drawn("drawn from the bake", false);
    stage.source.laid = nullptr;

    const ParticlePager::Statistics pages = stage.renderer->statistics().particlePages;
    const MemoryTierManager::Statistics tiers = memory->statistics();
    std::printf("GPU: lanes %llu of %llu MB, everything together %llu MB at most; RAM: %llu of %llu MB for particles, the process %llu MB more at most\n",
                static_cast<unsigned long long>(pages.deviceBytes / Megabyte), static_cast<unsigned long long>(Device / Megabyte),
                static_cast<unsigned long long>(watch.device() / Megabyte), static_cast<unsigned long long>(tiers.peakBytes / Megabyte),
                static_cast<unsigned long long>(Host / Megabyte), static_cast<unsigned long long>(watch.host() / Megabyte));
    std::printf("drive: %.1f GB written, %.1f GB read, %.0f MB/s writing, %.0f MB/s reading; %.2f s waited for it\n", static_cast<double>(tiers.written) / 1e9,
                static_cast<double>(tiers.read) / 1e9, tiers.writeSpeed / 1e6, tiers.readSpeed / 1e6, pages.waited);
    check(pages.deviceBytes <= Device, "the budget of the GPU was kept");
    check(tiers.peakBytes <= Host, "the budget of the RAM was kept");
    check(watch.device() < 1536 * Megabyte, QStringLiteral("with the list of what is drawn it takes %1 MB of the GPU").arg(watch.device() / Megabyte));
    check(tiers.written > 4ULL * Hundred && tiers.read > 4ULL * Hundred, "the drive took part");
    stage.renderer->setParticleBudget({});
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    Stage stage;
    QString error;
    stage.context = VulkanContext::shared(&error);
    if (!stage.context) {
        std::printf("no Vulkan device, particles skipped: %s\n", qPrintable(error));
        return finish("particle_tier3_stress_tests");
    }
    stage.renderer = VulkanSceneRenderer::create(stage.context, &error);
    require(stage.renderer != nullptr, error);
    testPictures(stage);

    // The thread of the interface goes on meanwhile: a tick every millisecond.
    double longest = 0.0;
    int ticks = 0;
    QElapsedTimer sinceTick;
    QTimer timer;
    timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer, &QTimer::timeout, [&] {
        const double gap = static_cast<double>(sinceTick.nsecsElapsed()) * 1e-6;
        longest = ++ticks > 1 ? std::max(longest, gap) : 0.0;
        sinceTick.start();
    });
    sinceTick.start();
    timer.start(1);
    std::thread worker([&] {
        hundredMillion(stage);
        QMetaObject::invokeMethod(&application, [&] { application.quit(); }, Qt::QueuedConnection);
    });
    application.exec();
    worker.join();
    std::printf("the thread of the interface: %d ticks, at most %.1f ms between two\n", ticks, longest);
    check(ticks > 100 && longest < 40.0, QStringLiteral("the interface stood still for %1 ms").arg(longest));
    return finish("particle_tier3_stress_tests");
}
