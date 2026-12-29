#pragma once

// The solvers on the GPU without any graph or picture: rows as the compiler makes them,
// steps, and what is in a state afterwards.

#include "Support/TestCheck.h"

#include "backend/RenderCore/Liquid/LiquidMesher.h"
#include "backend/RenderCore/Simulation/SimulationStates.h"
#include "backend/Scene3D/Graph/SceneParameters.h"

#include <QElapsedTimer>
#include <qfloat16.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>

namespace simlab {

using namespace fxtest;

struct Particle {
    float x, y, z, age, vx, vy, vz, life;
    bool alive() const { return age < life; }
};

inline SimulationRow rowOf(SimulationOp op, int count) {
    SimulationRow row;
    row.op = op;
    row.values.assign(static_cast<std::size_t>(count), 0.0F);
    row.placement = Mat4::identity();
    return row;
}
inline void set(SimulationRow& row, int index, std::initializer_list<float> values) {
    std::copy(values.begin(), values.end(), row.values.begin() + index);
}

// A point that sends `rate` a second straight up at `speed`, all living 100 s.
inline SimulationRow emitter(float rate, float most, float speed) {
    SimulationRow row = rowOf(SimulationOp::Emitter, EmitterValues::Count);
    set(row, EmitterValues::Rate, {rate, most, 100.0F, 0.0F, speed, 0.0F, 0.0F, 1.0F, 0.0F});
    return row;
}
inline SimulationRow force(ForceKind kind, float strength, std::initializer_list<float> direction, float response = 0.0F) {
    SimulationRow row = rowOf(SimulationOp::Force, 13);
    set(row, ForceValues::Kind, {static_cast<float>(kind), strength});
    set(row, ForceValues::Direction, direction);
    row.values[ForceValues::Response] = response;
    row.values[ForceValues::Frequency] = 1.0F;
    row.values[ForceValues::Octaves] = 2.0F;
    return row;
}
inline SimulationRow solver(int resolution, float size) {
    SimulationRow row = rowOf(SimulationOp::VolumeSolver, SolverValues::Count);
    set(row, SolverValues::Centre, {0.0F, size * 0.5F, 0.0F, size, size, size, static_cast<float>(resolution), 1.0F});
    row.values[SolverValues::Buoyancy] = 4.0F;
    row.values[SolverValues::TurbulenceFrequency] = 1.0F;
    row.values[SolverValues::Iterations] = 60.0F;
    return row;
}
inline SimulationRow source(float y, float size, float density, float temperature) {
    SimulationRow row = rowOf(SimulationOp::VolumeSource, 22);
    set(row, SourceValues::Shape, {1.0F, 0.0F, y, 0.0F, 0.0F, 0.0F, 0.0F, size, size, size, density, temperature});
    return row;
}

inline std::shared_ptr<const SceneRecipe> meshRecipe(const std::function<void(std::vector<float>&)>& change, SceneOp op = SceneOp::Mesh) {
    auto recipe = std::make_shared<SceneRecipe>();
    SceneRecipeNode node;
    node.op = op;
    node.values = defaultValues(sceneParameters(op));
    change(node.values);
    if (op == SceneOp::Card) { // a card without a picture is none
        node.pictures[0] = 0;
        recipe->pictures.emplace_back();
    }
    recipe->add(std::move(node));
    recipe->finalize();
    return recipe;
}

class Lab final {
public:
    float spare = 1.0F; // SimulationSolver::Grids, of what begins from now on

    Lab() {
        QString error;
        context_ = VulkanContext::shared(&error);
        require(context_ != nullptr, error);
        gpu_ = std::make_unique<SceneGpu>(context_);
        descriptors_ = std::make_unique<SceneDescriptors>(*gpu_);
        solver_ = std::make_unique<SimulationSolver>(*gpu_, VulkanContext::Queue::Graphics);
        require(solver_->initialize(&error), error);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = context_->queueFamily();
        require(vkCreateCommandPool(context_->device(), &pool, nullptr, &pool_) == VK_SUCCESS, "command pool");
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool_;
        allocate.commandBufferCount = 1;
        vkAllocateCommandBuffers(context_->device(), &allocate, &command_);
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(context_->device(), &fence, nullptr, &fence_);
        GpuImageShape shape;
        shape.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        shape.width = shape.height = 1;
        require(gpu_->createImage(shape, &blank_, &error), error);
        submit([this](const SimulationSolver::Recording& to) {
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageMemoryBarrier move{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            move.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            move.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            move.srcQueueFamilyIndex = move.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            move.image = blank_.image;
            move.subresourceRange = all;
            vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &move);
            const VkClearColorValue nothing{};
            vkCmdClearColorImage(to.command, blank_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &nothing, 1, &all);
            move.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            move.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            move.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            move.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &move);
            return true;
        });
    }
    ~Lab() {
        context_->waitIdle();
        mesher_.reset();
        solver_.reset();
        descriptors_.reset();
        gpu_->destroy(blank_);
        gpu_.reset();
        vkDestroyFence(context_->device(), fence_, nullptr);
        vkDestroyCommandPool(context_->device(), pool_, nullptr);
    }

    // Up to frame `frames` of what `at` says, 24 a second, from frame `from` on, where
    // `state` is then; milliseconds of the last submission.
    using Timeline = std::function<SimulationMoment(int)>;
    double run(const Timeline& at, int frames, SimulationState* state, int substeps = 1, int from = 0) {
        SimulationRecipe recipe;
        recipe.substeps = substeps;
        SimulationStepper stepper(assets_, import_);
        double milliseconds = 0.0;
        for (int i = from; i < frames; ++i) {
            const SimulationMoment before = at(i);
            const SimulationMoment now = at(i + 1);
            const SimulationStep step = stepper.step(recipe, now, &before, 1.0F, nullptr);
            const bool first = i == 0;
            milliseconds = submit([&](const SimulationSolver::Recording& to) {
                QString error;
                const bool ok = (!first || solver_->begin(to, recipe, step, {volumeGridsOf(now, 1), liquidGridOf(now, 1), spare}, state, &error)) &&
                                solver_->advance(to, recipe, step, {}, state, &error);
                require(ok, error);
                return true;
            });
        }
        return milliseconds;
    }

    // The same through SimulationStates, as a bake makes it, with so much room for the
    // particles. Paged ones are read into memory.
    SimulationFrame bake(const Timeline& at, int frames, int substeps, const ParticlePager::Budget& budget, ParticlePager::Statistics* statistics = nullptr) {
        class Source final : public SimulationSource {
        public:
            Source(SimulationStepper& stepper, const Timeline& at) : stepper_(stepper), at_(at) {}
            SimulationStep step(const SimulationRecipe& recipe, std::int32_t step) override {
                const SimulationMoment before = at_(std::max(step - 1, 0));
                return stepper_.step(recipe, at_(step), &before, 1.0F, nullptr);
            }
            bool bodies(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, RigidFrameHandle*) override { return true; }
    BodyExchange* exchange(const SimulationRecipe&) override { return nullptr; }
            bool meshes(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, SimulationMeshesHandle*) override { return true; }
            SimulationSolver::Grids grids(const SimulationRecipe&) override { return {volumeGridsOf(at_(0), 1), liquidGridOf(at_(0), 1)}; }
            std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe&) override { return nullptr; }

        private:
            SimulationStepper& stepper_;
            const Timeline& at_;
        };
        struct Still final : SimulationTimeline {
            SimulationMoment at(std::int64_t) const override { return {}; }
        };
        context_->waitIdle();
        solver_->pager().setBudget(budget);
        SimulationStepper stepper(assets_, import_);
        Source source(stepper, at);
        SimulationFrame out;
        {
            SimulationStates states(*gpu_, *solver_, std::uint64_t{1} << 20); // so that they are many pieces
            SimulationRecipe recipe;
            recipe.timeline = std::make_shared<const Still>();
            recipe.identity = 1;
            recipe.last = recipe.step = frames;
            recipe.substeps = substeps;
            QString error;
            states.begin();
            const SimulationState* state = nullptr;
            for (int tries = 0; !state || states.isShort(*state); ++tries) {
                require(tries < 8, "it finds enough room");
                state = states.prepare(recipe, source, [](const auto&, auto*, auto*) { return true; }, false,
                    [&](const auto& record, bool, QString* why) {
                        bool ok = false;
                        submit([&](const SimulationSolver::Recording& to) { return ok = record(to, why); });
                        if (!ok) {
                            states.clear(frame_);
                        }
                        return ok;
                    }, &error);
                require(state != nullptr, error);
                states.settle(frame_);
            }
            SimulationReader reader(*gpu_);
            bool read = false;
            submit([&](const SimulationSolver::Recording& to) { return read = reader.record(to, *state, &error); });
            require(read, error);
            reader.read(&out);
            for (std::size_t i = 0; out.pages && i < out.blockCounts().size(); ++i) {
                const ParticleBlock block = out.pages->read(i, &error);
                require(block.words != nullptr, error);
                std::shared_ptr<std::uint32_t> copy(new std::uint32_t[static_cast<std::size_t>(block.count) * ParticleChunk::Streams], std::default_delete<std::uint32_t[]>());
                for (int s = 0; s < ParticleChunk::Streams; ++s) {
                    std::copy_n(block.stream(s), block.count, copy.get() + static_cast<std::ptrdiff_t>(s) * block.count);
                }
                out.blocks.push_back({block.count, block.count, std::move(copy)});
            }
            out.pages = nullptr;
            context_->waitIdle();
        }
        if (statistics) {
            *statistics = solver_->pager().statistics();
        }
        solver_->pager().setBudget({});
        gpu_->collect(frame_);
        return out;
    }

    // By place, the systems one after another.
    static std::size_t firstOf(const SimulationState& state, std::size_t system) {
        std::size_t first = 0;
        for (std::size_t i = 0; i < system; ++i) {
            first += static_cast<std::size_t>(state.systems[i].capacity);
        }
        return first;
    }
    std::vector<Particle> particles(const SimulationState& state) {
        std::vector<Particle> out;
        const std::vector<unsigned char> bytes = read(state.particles, state.particles.size);
        for (std::size_t s = 0; s < state.systems.size(); ++s) {
            const ParticleSystem& system = state.systems[s];
            out.resize(firstOf(state, s) + static_cast<std::size_t>(system.used()));
            const auto span = static_cast<std::size_t>(ParticleChunk::spanOf(system.capacity));
            for (std::size_t i = 0; i < static_cast<std::size_t>(system.used()); ++i) {
                const std::size_t chunk = system.base + (i >> ParticleChunk::Shift) * ParticleChunk::Words;
                const std::size_t place = i & (static_cast<std::size_t>(ParticleChunk::Particles) - 1);
                Particle& p = out[firstOf(state, s) + i];
                float* const values[] = {&p.x, &p.y, &p.z, &p.vx, &p.vy, &p.vz, &p.age, &p.life};
                for (std::size_t stream = 0; stream < std::size(values); ++stream) {
                    std::memcpy(values[stream], bytes.data() + (chunk + stream * span + place) * 4, 4);
                }
            }
        }
        return out;
    }
    // A volume cell by cell over its whole domain, x first, four numbers each.
    std::vector<float> scalars(const SimulationState& state, std::size_t volume = 0) { return dense(state.volumes[volume], state.volumes[volume].scalars); }
    std::vector<float> velocity(const SimulationState& state, std::size_t volume = 0) { return dense(state.volumes[volume], state.volumes[volume].velocity); }
    // As a bake has it.
    SimulationFrame frame(const SimulationState& state) {
        SimulationReader reader(*gpu_);
        SimulationFrame out;
        QString error;
        bool ok = false;
        submit([&](const SimulationSolver::Recording& to) { return ok = reader.record(to, state, &error); });
        require(ok, error);
        reader.read(&out);
        return out;
    }
    // Which bricks there are.
    VolumeBricks::Head bricks(const VolumeState& volume, std::vector<VolumeBricks::Row>* rows = nullptr) {
        const std::vector<unsigned char> bytes = read(volume.bricks, volume.bricks.size);
        VolumeBricks::Head head;
        std::memcpy(&head, bytes.data(), sizeof head);
        if (rows) {
            rows->resize(head.used);
            std::memcpy(rows->data(), bytes.data() + sizeof head, rows->size() * sizeof(VolumeBricks::Row));
        }
        return head;
    }
    // By cell: no cell beside it is open air, so what flows in flows out.
    std::vector<bool> enclosed(const SimulationState& state, std::size_t volume = 0) {
        const SimulationGrid& g = state.volumes[volume].grid;
        std::vector<VolumeBricks::Row> rows;
        bricks(state.volumes[volume], &rows);
        const auto cellAt = [&g](int x, int y, int z) { return static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z)); };
        std::vector<bool> there(g.voxels(), false);
        const auto each = [&](const auto& visit) {
            for (const VolumeBricks::Row& row : rows) {
                for (int c = 0; c < 512; ++c) {
                    visit(static_cast<int>(row.brick & 1023U) * 8 + c % 8, static_cast<int>(row.brick >> 10U & 1023U) * 8 + c / 8 % 8, static_cast<int>(row.brick >> 20U) * 8 + c / 64);
                }
            }
        };
        each([&](int x, int y, int z) { there[cellAt(x, y, z)] = true; });
        std::vector<bool> out(g.voxels(), false);
        each([&](int x, int y, int z) {
            out[cellAt(x, y, z)] = x > 0 && y > 0 && z > 0 && x + 1 < g.size[0] && y + 1 < g.size[1] && z + 1 < g.size[2] && there[cellAt(x - 1, y, z)] && there[cellAt(x + 1, y, z)] &&
                                   there[cellAt(x, y - 1, z)] && there[cellAt(x, y + 1, z)] && there[cellAt(x, y, z - 1)] && there[cellAt(x, y, z + 1)];
        });
        return out;
    }
    // What a liquid is: places and velocities of its particles in the world, its fields.
    struct Liquid {
        SimulationGrid grid;
        LiquidState::Report report;
        std::vector<Vec3> places;
        std::vector<Vec3> velocities;
        std::vector<float> flow;
        std::vector<float> level;
        std::size_t cell(int x, int y, int z) const {
            return static_cast<std::size_t>(x) + static_cast<std::size_t>(grid.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(grid.size[1]) * static_cast<std::size_t>(z));
        }
    };
    Liquid liquid(const SimulationState& state) {
        Liquid out;
        out.grid = state.liquid.grid;
        out.report = state.liquid.report(frame_);
        const auto room = static_cast<std::size_t>(state.liquid.room);
        const std::vector<unsigned char> bytes = read(state.liquid.particles, state.liquid.particles.size);
        const auto* words = reinterpret_cast<const float*>(bytes.data());
        for (std::size_t i = 0; i < out.report.particles; ++i) {
            const Vec3 place{words[i], words[i + room], words[i + 2 * room]};
            out.places.push_back(place * out.grid.voxel + out.grid.origin);
            out.velocities.push_back({words[i + 3 * room], words[i + 4 * room], words[i + 5 * room]});
        }
        const auto floats = [&](const GpuBuffer& buffer) {
            const std::vector<unsigned char> all = read(buffer, buffer.size);
            std::vector<float> numbers(all.size() / 4);
            std::memcpy(numbers.data(), all.data(), all.size());
            return numbers;
        };
        out.flow = floats(state.liquid.flow);
        out.level = floats(state.liquid.level);
        return out;
    }
    // A state after a first step that holds these particles.
    void put(const LiquidFrame& frame, SimulationState* state) {
        QString error;
        state->step = 1;
        require(solver_->liquid().allocate(frame.grid, frame.particles, &state->liquid, &error), error);
        submit([&](const SimulationSolver::Recording& to) { return solver_->liquid().load(to, frame, &state->liquid, &error); });
        require(error.isEmpty(), error);
    }
    // Its surface; milliseconds it took.
    std::shared_ptr<const MovingMesh> surface(const SimulationState& state, const SimulationRow& solver, const SimulationRow& surface, double* milliseconds = nullptr) {
        if (!mesher_) {
            mesher_ = std::make_unique<LiquidMesher>(*gpu_, solver_->liquid().sea());
        }
        const LiquidMesher::Request request{&state.liquid, &solver.values, surface.values};
        QString error;
        bool ok = true;
        QElapsedTimer clock;
        clock.start();
        do {
            submit([&](const SimulationSolver::Recording& to) { return ok = mesher_->record(to, request, &error); });
            require(ok, error);
        } while (!mesher_->hadRoom());
        auto made = std::make_shared<const MovingMesh>(mesher_->read(1, 1.0 / 24.0));
        if (milliseconds) {
            *milliseconds = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
        }
        return made;
    }
    // The states of a simulation shown again and again, and room for something else.
    void room(const SimulationMoment& moment) {
        class Same final : public SimulationSource {
        public:
            Same(SimulationStepper& stepper, const SimulationMoment& moment) : stepper_(stepper), moment_(moment) {}
            SimulationStep step(const SimulationRecipe& recipe, std::int32_t) override { return stepper_.step(recipe, moment_, &moment_, 1.0F, nullptr); }
            bool bodies(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, RigidFrameHandle*) override { return true; }
    BodyExchange* exchange(const SimulationRecipe&) override { return nullptr; }
            bool meshes(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, SimulationMeshesHandle*) override { return true; }
            SimulationSolver::Grids grids(const SimulationRecipe&) override { return {}; }
            std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe&) override { return nullptr; }

        private:
            SimulationStepper& stepper_;
            const SimulationMoment& moment_;
        };
        struct Still final : SimulationTimeline { // the source above answers instead
            SimulationMoment at(std::int64_t) const override { return {}; }
        };
        SimulationStepper stepper(assets_, import_);
        Same source(stepper, moment);
        SimulationStates states(*gpu_, *solver_, std::uint64_t{1} << 20); // so that they are many pieces
        SimulationRecipe recipe;
        recipe.timeline = std::make_shared<const Still>();
        recipe.identity = 1;
        recipe.last = 200;
        const auto show = [&](int step) {
            recipe.step = step;
            QString error;
            states.settle(frame_); // every submission has been waited for
            states.begin();
            const SimulationState* state = states.prepare(recipe, source, [](const auto&, auto*, auto*) { return true; }, false,
                [&](const auto& record, bool, QString* why) {
                    bool ok = false;
                    submit([&](const SimulationSolver::Recording& to) { return ok = record(to, why); });
                    if (!ok) {
                        states.clear(frame_);
                    }
                    return ok;
                }, &error);
            require(state != nullptr, error);
            return state;
        };
        const std::vector<Particle> before = particles(*show(120));
        const std::uint64_t whole = states.bytes();
        check(states.savedBytes() >= 9 * before.size() * sizeof(Particle), QStringLiteral("steps to start again from lie outside of the GPU: %1 bytes").arg(states.savedBytes()));
        states.trim(frame_, 0);
        check(states.bytes() == whole, "with no room left what is shown stays");
        std::uint64_t steps = states.steps();
        show(120);
        check(states.steps() == steps, "what is shown was not simulated again");
        steps = states.steps();
        show(30);
        check(states.steps() - steps <= 12, QStringLiteral("going back takes %1 steps").arg(states.steps() - steps));
        const std::vector<Particle> after = particles(*show(120));
        check(before.size() == after.size() && std::memcmp(before.data(), after.data(), before.size() * sizeof(Particle)) == 0,
              "and gives the same bits");
        check(!states.release(frame_) && states.bytes() == whole, "a render keeps what it asked for");
        states.begin();
        check(states.release(frame_) && states.bytes() == 0, "the next one can have all of the GPU");
        steps = states.steps();
        const std::vector<Particle> again = particles(*show(120));
        check(states.steps() - steps <= 12, QStringLiteral("and who returns goes on from a mark, after %1 steps").arg(states.steps() - steps));
        check(before.size() == again.size() && std::memcmp(before.data(), again.data(), before.size() * sizeof(Particle)) == 0, "with the same bits");
        // More simulations than are kept unused, one after the other in every picture.
        steps = states.steps();
        for (int step = 1; step <= 20; ++step) {
            for (std::uint64_t one = 2; one < 10; ++one) {
                recipe.identity = one;
                show(step);
                states.trim(frame_, UINT64_MAX);
            }
        }
        check(states.steps() - steps == 8 * 20, QStringLiteral("eight simulations in turn go on from where they are: %1 steps, not 160").arg(states.steps() - steps));
        // The same with too little room for all of them.
        for (int step = 21; step <= 42; ++step) {
            steps = step == 31 ? states.steps() : steps;
            for (std::uint64_t one = 2; one < 10; ++one) {
                recipe.identity = one;
                show(step);
                states.trim(frame_, 0);
            }
        }
        check(states.steps() - steps == 8 * 12, QStringLiteral("put off the GPU they go on from there, too: %1 steps, not 96").arg(states.steps() - steps));
        recipe.identity = 2;
        const std::vector<Particle> moved = particles(*show(42));
        recipe.identity = 1;
        const std::vector<Particle> stayed = particles(*show(42));
        check(moved.size() == stayed.size() && std::memcmp(moved.data(), stayed.data(), moved.size() * sizeof(Particle)) == 0, "with the bits of one that stayed");
        context_->waitIdle();
    }
    // What SimulationStates makes of these steps, one after the other, as a bake reads it.
    // `spare`: of the room a liquid seems to need. `simulated`: steps it took.
    std::vector<SimulationFrame> shown(const SimulationMoment& moment, const std::vector<int>& steps, float spare, std::vector<std::uint64_t>* simulated = nullptr,
                                       std::shared_ptr<const SimulationFrame> baked = nullptr) {
        class Source final : public SimulationSource {
        public:
            Source(SimulationStepper& stepper, const SimulationMoment& moment, float spare, std::shared_ptr<const SimulationFrame> baked)
                : stepper_(stepper), moment_(moment), spare_(spare), baked_(std::move(baked)) {}
            SimulationStep step(const SimulationRecipe& recipe, std::int32_t) override { return stepper_.step(recipe, moment_, &moment_, 1.0F, nullptr); }
            bool bodies(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, RigidFrameHandle*) override { return true; }
    BodyExchange* exchange(const SimulationRecipe&) override { return nullptr; }
            bool meshes(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, SimulationMeshesHandle*) override { return true; }
            SimulationSolver::Grids grids(const SimulationRecipe& recipe) override {
                return {volumeGridsOf(moment_, recipe.voxelShare), liquidGridOf(moment_, recipe.voxelShare), spare_};
            }
            std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe&) override { return baked_; }

        private:
            SimulationStepper& stepper_;
            const SimulationMoment& moment_;
            const float spare_;
            const std::shared_ptr<const SimulationFrame> baked_;
        };
        struct Still final : SimulationTimeline {
            SimulationMoment at(std::int64_t) const override { return {}; }
        };
        SimulationStepper stepper(assets_, import_);
        const bool bakes = baked != nullptr;
        Source source(stepper, moment, spare, std::move(baked));
        SimulationStates states(*gpu_, *solver_, std::uint64_t{1} << 20); // so that they are many pieces
        SimulationReader reader(*gpu_);
        SimulationRecipe recipe;
        recipe.timeline = std::make_shared<const Still>();
        recipe.identity = 1;
        recipe.last = 1000;
        std::vector<SimulationFrame> out;
        for (const int step : steps) {
            recipe.step = step;
            for (int tries = 0;; ++tries) {
                QString error;
                states.settle(frame_);
                states.begin();
                const SimulationState* state = states.prepare(recipe, source, [](const auto&, auto*, auto*) { return true; }, bakes,
                    [&](const auto& record, bool, QString* why) {
                        bool ok = false;
                        submit([&](const SimulationSolver::Recording& to) { return ok = record(to, why); });
                        if (!ok) {
                            states.clear(frame_);
                        }
                        return ok;
                    }, &error);
                require(state != nullptr, error);
                bool read = false;
                submit([&](const SimulationSolver::Recording& to) { return read = reader.record(to, *state, &error); });
                require(read, error);
                states.settle(frame_);
                if (!states.isShort(*state)) {
                    break;
                }
                require(tries < 8, "it finds enough room");
            }
            reader.read(&out.emplace_back());
            if (simulated) {
                simulated->push_back(states.steps());
            }
        }
        context_->waitIdle();
        return out;
    }
    // Fields that may leave the GPU do, whatever it has free; bytes that did so far.
    std::uint64_t share(bool always) {
        context_->waitIdle();
        solver_->dropScratch(UINT64_MAX);
        gpu_->collect(frame_);
        gpu_->setFieldsShared(always);
        return gpu_->sharedBytes();
    }
    // Takes the memory of the GPU until only so much is left: then they really have to.
    void fill(std::uint64_t left) {
        constexpr std::uint64_t Piece = std::uint64_t(64) << 20;
        QString full;
        gpu_->setFieldsShared(false); // this stays on the GPU
        while (context_->availableDeviceMemory() > left + Piece &&
               gpu_->createBuffer(Piece, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ballast_.emplace_back(), &full)) {
        }
        gpu_->setFieldsShared(true);
    }
    void empty() {
        for (GpuBuffer& buffer : ballast_) {
            gpu_->destroy(buffer);
        }
        ballast_.clear();
    }
    // Particles line up as the GPU gets to them: whatever their order.
    static bool sameMatter(const SimulationFrame& a, const SimulationFrame& b) {
        using Row = std::array<std::uint32_t, LiquidParticles::Words>;
        const auto rows = [](const SimulationFrame& of) {
            std::vector<Row> out;
            const auto count = static_cast<std::size_t>(of.liquid.particles);
            for (std::size_t i = 0; i < count; ++i) {
                Row& row = out.emplace_back();
                for (std::size_t s = 0; s < row.size(); ++s) {
                    row[s] = of.liquid.words[s * count + i];
                }
            }
            for (const ParticleRecord& p : of.records()) {
                Row& row = out.emplace_back();
                std::memcpy(row.data(), &p, std::min(sizeof row, sizeof p));
            }
            std::sort(out.begin(), out.end());
            return out;
        };
        const std::vector<float>& cells = a.liquid.cells;
        return a.volumes == b.volumes && rows(a) == rows(b) && a.liquid.bricks == b.liquid.bricks && cells.size() == b.liquid.cells.size() &&
               (cells.empty() || std::memcmp(cells.data(), b.liquid.cells.data(), cells.size() * sizeof(float)) == 0);
    }
    // What `moment` is after so many frames, on the GPU alone and on one that has only `left`
    // bytes for it.
    void checkShared(const char* what, const SimulationMoment& moment, int frames, std::uint64_t left) {
        SimulationFrame made[2];
        double took[2] = {};
        const std::uint64_t before = share(false);
        std::uint64_t moved = 0;
        for (int i = 0; i < 2; ++i) {
            share(i == 1);
            if (i == 1) {
                fill(left);
            }
            SimulationState state;
            took[i] = run([&](int) { return moment; }, frames, &state);
            made[i] = frame(state);
            drop(state);
            empty();
            moved = share(false) - before;
            check(i == 1 ? moved > 0 : moved == 0, "fields leave the GPU only if they have to");
        }
        std::printf("  %s: %llu MB may leave a GPU with %llu MB, a step %.1f ms, on the GPU %.1f ms\n", what, static_cast<unsigned long long>(moved >> 20), static_cast<unsigned long long>(left >> 20), took[1], took[0]);
        check(sameMatter(made[0], made[1]), "wherever its fields lie: the same, bit by bit");
    }
    // One step made by hand, into the grids if it is the first.
    void advance(const SimulationStep& step, const SimulationSolver::Grids* first, SimulationState* state) {
        submit([&](const SimulationSolver::Recording& to) {
            const SimulationRecipe recipe;
            QString error;
            require((!first || solver_->begin(to, recipe, step, *first, state, &error)) && solver_->advance(to, recipe, step, {}, state, &error), error);
            return true;
        });
    }
    void drop(SimulationState& state) {
        context_->waitIdle();
        solver_->retire(state, 0);
        gpu_->collect(frame_);
    }

private:
    double submit(const std::function<bool(const SimulationSolver::Recording&)>& record) {
        descriptors_->reset();
        vkResetCommandBuffer(command_, 0);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command_, &begin);
        ++frame_;
        record({command_, descriptors_.get(), frame_, blank_.view, frame_ - 1});
        VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        all.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        all.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT;
        vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &all, 0, nullptr, 0, nullptr);
        vkEndCommandBuffer(command_);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command_;
        vkResetFences(context_->device(), 1, &fence_);
        QElapsedTimer clock;
        clock.start();
        require(context_->submit(VulkanContext::Queue::Graphics, info, fence_) == VK_SUCCESS, "submit");
        require(vkWaitForFences(context_->device(), 1, &fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS, "the GPU was lost");
        const double milliseconds = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
        gpu_->collect(frame_);
        return milliseconds;
    }
    std::vector<float> dense(const VolumeState& volume, const GpuImage& image) {
        std::vector<VolumeBricks::Row> rows;
        bricks(volume, &rows);
        constexpr std::size_t Cells = VolumeFrame::BrickBytes / 8;
        GpuBuffer host;
        QString error;
        require(gpu_->createBuffer(std::max<std::size_t>(rows.size(), 1) * VolumeFrame::BrickBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &host, &error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT), error);
        submit([&](const SimulationSolver::Recording& to) {
            std::vector<VkBufferImageCopy> copies;
            for (const VolumeBricks::Row& row : rows) {
                copies.push_back(VolumeBricks::regionOf(static_cast<std::int32_t>(row.slot), copies.size() * VolumeFrame::BrickBytes));
            }
            if (!copies.empty()) vkCmdCopyImageToBuffer(to.command, image.image, VK_IMAGE_LAYOUT_GENERAL, host.buffer, static_cast<std::uint32_t>(copies.size()), copies.data());
            return true;
        });
        const SimulationGrid& g = volume.grid;
        std::vector<float> out(g.voxels() * 4, 0.0F);
        const auto* halves = static_cast<const qfloat16*>(host.mapped);
        for (std::size_t b = 0; b < rows.size(); ++b) {
            const std::uint32_t at = rows[b].brick;
            for (std::size_t c = 0; c < Cells; c += 8) {
                const std::size_t x = (at & 1023U) * 8;
                const std::size_t y = (at >> 10U & 1023U) * 8 + c / 8 % 8;
                const std::size_t z = (at >> 20U) * 8 + c / 64;
                const std::size_t cell = x + static_cast<std::size_t>(g.size[0]) * (y + static_cast<std::size_t>(g.size[1]) * z);
                qFloatFromFloat16(out.data() + cell * 4, halves + (b * Cells + c) * 4, 32);
            }
        }
        gpu_->destroy(host);
        return out;
    }
    std::vector<unsigned char> read(const GpuBuffer& buffer, std::size_t bytes) {
        GpuBuffer host;
        QString error;
        require(gpu_->createBuffer(std::max<std::size_t>(bytes, 16), VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &host, &error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT), error);
        submit([&](const SimulationSolver::Recording& to) {
            const VkBufferCopy copy{0, 0, bytes};
            if (bytes > 0) vkCmdCopyBuffer(to.command, buffer.buffer, host.buffer, 1, &copy);
            return true;
        });
        std::vector<unsigned char> out(bytes);
        std::memcpy(out.data(), host.mapped, bytes);
        gpu_->destroy(host);
        return out;
    }

    std::shared_ptr<VulkanContext> context_;
    std::unique_ptr<SceneGpu> gpu_;
    std::unique_ptr<SceneDescriptors> descriptors_;
    std::unique_ptr<SimulationSolver> solver_;
    std::unique_ptr<LiquidMesher> mesher_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    GpuImage blank_;
    std::vector<GpuBuffer> ballast_;
    std::uint64_t frame_ = 0;
    SceneAssetCache assets_;
    SceneImportOptions import_;
};

// Emitter, then forces and colliders of one system.
inline SimulationMoment systemOf(std::vector<SimulationRow> rows) {
    SimulationMoment moment;
    SimulationMoment::System system;
    system.emitter = 0;
    for (std::int32_t i = 1; i < static_cast<std::int32_t>(rows.size()); ++i) {
        (rows[static_cast<std::size_t>(i)].op == SimulationOp::Force ? system.forces : system.colliders).push_back(i);
    }
    moment.rows = std::move(rows);
    moment.systems.push_back(system);
    return moment;
}
inline SimulationMoment volumeOf(std::vector<SimulationRow> rows) { // the solver first
    SimulationMoment moment;
    SimulationMoment::Volume& volume = moment.volumes.emplace_back();
    volume.solver = 0;
    volume.shown = true;
    for (std::int32_t i = 1; i < static_cast<std::int32_t>(rows.size()); ++i) {
        volume.sources.push_back(i);
    }
    moment.rows = std::move(rows);
    return moment;
}

} // namespace simlab
