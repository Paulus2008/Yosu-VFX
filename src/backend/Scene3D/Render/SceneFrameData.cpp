#include "SceneFrameData.h"

#include "SceneClusters.h"

#include "backend/Simulation/SimulationRecipe.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr float Pi = 3.14159265358979323846F;
constexpr int ProjectorShadowTexels = 2048;
constexpr float BallMargin = 1.01F; // of the ball around the scene
constexpr float AreaShadowAngle = 80.0F; // degrees to each side its one shadow map covers

void put(const SceneFog& fog, CameraBlock& camera) {
    for (std::size_t c = 0; c < 3; ++c) {
        camera.fog[c] = fog.color[c];
    }
    camera.fog[3] = fog.density;
    camera.fogShape[0] = fog.ground;
    camera.fogShape[1] = fog.falloff;
    camera.fogShape[2] = fog.distance;
    camera.fogLook[0] = fog.anisotropy;
    camera.fogLook[1] = fog.start;
    camera.fogLook[2] = fog.opacity;
    camera.fogLook[3] = static_cast<float>(fog.chunks);
    camera.fogShape[3] = static_cast<float>((fog.vertical ? 1 : 0) | (fog.out.empty() ? 0 : 2) | (fog.vertical && !fog.up.empty() ? 4 : 0));
    std::size_t to = 0;
    for (const std::vector<float>& curve : {fog.up, fog.out}) {
        float below = 0.0F;
        for (std::size_t k = 0; k < static_cast<std::size_t>(SceneFog::Knots); ++k) {
            const float here = k < curve.size() ? curve[k] : 0.0F;
            below += k > 0 && k < curve.size() ? 0.5F * (curve[k - 1] + here) / static_cast<float>(SceneFog::Knots - 1) : 0.0F;
            camera.fogCurve[to++] = here;
            camera.fogCurve[to++] = below;
        }
    }
}

void put(const Mat4& matrix, float (&out)[16]) {
    std::memcpy(out, matrix.m.data(), sizeof out);
}

struct Bounds {
    Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    Vec3 high{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

    void add(const Vec3& p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    bool isEmpty() const { return low.x > high.x; }
    Vec3 centre() const { return (low + high) * 0.5F; }
    float radius() const { return std::max(0.5F * length(high - low), 1e-3F); }
};

// A view along `axis` for which `up` is no problem.
Mat4 viewAlong(const Vec3& eye, const Vec3& axis) {
    const Vec3 up = std::abs(axis.y) > 0.99F ? Vec3{0.0F, 0.0F, 1.0F} : Vec3{0.0F, 1.0F, 0.0F};
    return viewMatrix(lookAtWorld(eye, eye + axis, up));
}

// A square picture that reaches `slope` to each side at a distance of 1.
CameraOptics squareOptics(float slope, float farthest) {
    CameraOptics optics;
    optics.focalLengthMm = 50.0F;
    optics.filmbackWidthMm = optics.filmbackHeightMm = 100.0F * slope;
    optics.nearClip = std::max(0.005F, farthest * 1e-5F);
    optics.farClip = std::max(farthest, optics.nearClip * 2.0F);
    return optics;
}

class ShadowViews final {
public:
    ShadowViews(std::vector<ShadowRecord>* out, const Bounds& scene) : out_(out), scene_(scene) {}

    // The first layer, or -1: no light to see by, or no layer left.
    float add(const SceneLight& light, const Vec3& position, const Vec3& direction) {
        const int needed = light.kind == LightKind::Point ? 6 : 1;
        if (!light.shadow.enabled || light.kind == LightKind::Environment || scene_.isEmpty() ||
            out_->size() + static_cast<std::size_t>(needed) > static_cast<std::size_t>(MaximumShadowViews)) {
            return -1.0F;
        }
        const auto first = static_cast<float>(out_->size());
        const int texels = std::clamp(light.shadow.resolution, 256, 4096);
        if (light.kind == LightKind::Directional) {
            parallel(direction, texels);
        } else if (light.kind == LightKind::Spot || light.kind == LightKind::Area) {
            const float half = (light.kind == LightKind::Area ? AreaShadowAngle : std::min(0.5F * light.coneAngle + 1.0F, 89.0F)) * Pi / 180.0F;
            perspective(viewAlong(position, direction), std::tan(half), position, texels);
        } else {
            // In the order of the shader (faceOf() in shadow.glsl); a little
            // wider than a face, so the filter finds its neighbours.
            for (const Vec3& axis : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0, 0, 1},
                                     Vec3{0, 0, -1}}) {
                perspective(viewAlong(position, axis), 1.02F, position, texels);
            }
        }
        return first;
    }

    float add(const Mat4& view, const CameraOptics& optics, int width, int height, const Vec3& position) {
        if (scene_.isEmpty() || out_->size() >= static_cast<std::size_t>(MaximumShadowViews)) {
            return -1.0F;
        }
        CameraOptics seen = optics;
        seen.farClip = std::min(seen.farClip, farthestFrom(position));
        seen = seen.sanitized();
        const FrustumSlope slope = frustumSlope(seen, width, height);
        push(projectionMatrix(seen, width, height) * view, ProjectorShadowTexels,
             2.0F * std::max(slope.right, slope.top) / static_cast<float>(ProjectorShadowTexels), seen.nearClip,
             seen.farClip);
        return static_cast<float>(out_->size() - 1);
    }

private:
    float farthestFrom(const Vec3& position) const {
        return length(scene_.centre() - position) + scene_.radius() * 1.01F;
    }
    void perspective(const Mat4& view, float slope, const Vec3& position, int texels) {
        const CameraOptics optics = squareOptics(slope, farthestFrom(position));
        push(projectionMatrix(optics, texels, texels) * view, texels, 2.0F * slope / static_cast<float>(texels),
             optics.nearClip, optics.farClip);
    }
    void parallel(const Vec3& direction, int texels) {
        // The ball around the scene: it does not swim when the light turns.
        const float radius = scene_.radius() * BallMargin;
        const Mat4 view = viewAlong(scene_.centre() - direction * radius, direction);
        Mat4 projection;
        projection.at(0, 0) = 1.0F / radius;
        projection.at(1, 1) = -1.0F / radius;
        projection.at(2, 2) = 0.5F / radius; // reversed: 1 at the light, 0 behind the scene
        projection.at(2, 3) = 1.0F;
        push(projection * view, texels, 2.0F * radius / static_cast<float>(texels), 0.0F, 2.0F * radius);
    }
    void push(const Mat4& matrix, int texels, float texel, float nearest, float farthest) {
        ShadowRecord record{};
        put(matrix, record.viewProjection);
        record.shape[0] = static_cast<float>(texels);
        record.shape[1] = texel;
        record.shape[2] = nearest;
        record.shape[3] = farthest;
        out_->push_back(record);
    }

    std::vector<ShadowRecord>* out_;
    const Bounds& scene_;
};

Vec3 originOf(const Mat4& world) {
    return transformPoint(world, {});
}

// `scene` holds the same nodes as `other`: rows can be compared.
bool sameRows(const Scene3D& scene, const Scene3D* other) {
    return other && other->kind == scene.kind && other->payload == scene.payload;
}

class FrameBuilder final {
public:
    FrameBuilder(const Scene3D& scene, const std::vector<Mat4>& world, const Render3DOptions& options,
                 const SceneMoments& moments, SceneFrameData* out)
        : scene_(scene), world_(world), options_(options), bodies_(moments.bodies), meshes_(moments.meshes), later_(moments.later), out_(out) {
        if (sameRows(scene, moments.next)) {
            next_ = moments.next;
            evaluateWorld(*next_, &nextWorld_);
        }
        for (const SceneMoments::Lock& lock : moments.locks) {
            if (sameRows(scene, lock.scene)) {
                locks_.push_back({lock.frame, evaluateWorld(*lock.scene)});
            }
        }
    }

    const std::vector<Mat4>& nextWorld() const { return next_ ? nextWorld_ : world_; }
    const Scene3D& nextScene() const { return next_ ? *next_ : scene_; }
    const Bounds& bounds() const { return bounds_; }

    void mesh(std::size_t node, std::size_t payload) {
        const MeshHandle& mesh = scene_.meshes[payload];
        if (!mesh || mesh->indices.empty()) {
            return;
        }
        SceneDraw draw;
        draw.mesh = mesh;
        if (next_) {
            const MeshHandle& later = next_->meshes[payload];
            if (later && later != mesh && later->vertexCount() == mesh->vertexCount()) {
                draw.nextMesh = later;
            }
        }
        const std::vector<SurfaceMaterial>& parts = scene_.parts[payload];
        for (std::size_t first = 0; first < parts.size();) { // neighbours that look the same in one
            const SubMesh& begin = mesh->subMeshes[first];
            SceneDraw part = draw;
            part.firstIndex = begin.firstIndex;
            std::size_t next = first;
            for (; next < parts.size() && parts[next] == parts[first] && mesh->subMeshes[next].firstIndex == part.firstIndex + part.indices; ++next) {
                part.indices += mesh->subMeshes[next].indexCount;
            }
            add(node, Mat4::identity(), parts[first], std::move(part), nullptr);
            first = next;
        }
        if (parts.empty()) {
            add(node, Mat4::identity(), scene_.materials[payload], std::move(draw), nullptr);
        }
    }

    void card(std::size_t node, std::size_t payload) {
        const SceneCard& card = scene_.cards[payload];
        const bool displaced = card.isDisplaced();
        SceneDraw draw;
        draw.mesh = MeshPrimitives::grid(displaced ? card.columns : 1, displaced ? card.rows : 1);
        draw.clampsPictures = true;
        draw.pictures[DepthMapPicture] = displaced ? card.depthTexture : -1;
        add(node, scaling({card.aspect, 1.0F, 1.0F}), card.material, std::move(draw), displaced ? &card : nullptr);
    }

    void simulation(std::size_t node, std::size_t payload) {
        const SceneSimulation& simulation = scene_.simulations[payload];
        const SimulationRecipe& recipe = *simulation.recipe;
        const bool falls = recipe.step >= 0 && recipe.now && recipe.now->rigid.solver >= 0;
        const RigidFrame* bodies = falls && payload < bodies_.size() ? bodies_[payload].get() : nullptr;
        if (simulation.rigid && bodies) {
            pieces(node, simulation, *bodies);
        }
        const std::int32_t step = std::min(recipe.step, recipe.last);
        const bool meshed = recipe.step >= 0 && recipe.now && recipe.now->hasMeshes();
        const SimulationMeshes* meshes = meshed && payload < meshes_.size() ? meshes_[payload].get() : nullptr;
        if (simulation.liquid && meshes && meshes->liquid.mesh) {
            SceneDraw draw;
            draw.mesh = meshes->liquid.mesh;
            draw.nextMesh = meshes->liquid.next;
            add(node, Mat4::identity(), simulation.water, std::move(draw), nullptr);
        }
        if (simulation.deformable && meshes) {
            deformables(node, simulation, recipe.now->rigid.objects.size(), meshes->deformables);
        }
        // Particles wait for the bodies and the meshes of the same step.
        const bool particles = simulation.particles && (!options_.tracesPaths() || options_.paths.particles);
        if ((particles || simulation.volume) && (!falls || (bodies && bodies->step == step)) && (!meshed || (meshes && meshes->step == step))) {
            out_->simulations.push_back({simulation.recipe, world_[node], nextWorld()[node], particles, simulation.volume, later_ * secondsOf(recipe)});
        }
        Vec3 low;
        Vec3 high;
        if (simulationBounds(simulation, &low, &high)) { // shadow maps have to cover it
            for (int corner = 0; corner < 8; ++corner) {
                bounds_.add(transformPoint(world_[node], {(corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z}));
            }
        }
    }

private:
    static float secondsOf(const SimulationRecipe& recipe) { return static_cast<float>(1.0 / std::max(recipe.framesPerSecond, 1.0)); } // a frame

    struct LockedWorld {
        std::int64_t frame = 0;
        std::vector<Mat4> world;
    };

    struct Falling { // a body of a simulation, or a part of it
        Mat4 next;
        Vec3 low; // at rest
        Vec3 high;
    };

    // `firstLook`: of SceneSimulation::looks.
    void deformables(std::size_t node, const SceneSimulation& simulation, std::size_t firstLook, const std::vector<DeformedMesh>& meshes) {
        for (std::size_t i = 0; i < meshes.size() && firstLook + i < simulation.looks.size(); ++i) {
            const std::vector<SurfaceMaterial>& looks = simulation.looks[firstLook + i];
            const DeformedMesh& deformed = meshes[i];
            for (std::size_t part = 0; deformed.mesh && part < deformed.mesh->subMeshes.size(); ++part) {
                const std::int32_t worn = part < deformed.materials.size() ? deformed.materials[part] : -1;
                SceneDraw draw;
                draw.mesh = deformed.mesh;
                draw.nextMesh = deformed.next;
                draw.firstIndex = deformed.mesh->subMeshes[part].firstIndex;
                draw.indices = deformed.mesh->subMeshes[part].indexCount;
                add(node, Mat4::identity(), worn >= 0 && static_cast<std::size_t>(worn) + 1 < looks.size() ? looks[static_cast<std::size_t>(worn)] : looks.back(), std::move(draw), nullptr);
            }
        }
    }

    // The bodies as they are now, what lies side by side and looks the same in one draw.
    void pieces(std::size_t node, const SceneSimulation& simulation, const RigidFrame& frame) {
        const float seconds = secondsOf(*simulation.recipe);
        const RigidLayout& layout = *frame.layout;
        for (std::size_t b = 0; b < layout.bodies.size(); ++b) {
            const RigidLayout::Body& body = layout.bodies[b];
            if (body.object < 0 || static_cast<std::size_t>(body.object) >= simulation.looks.size()) {
                continue;
            }
            const std::vector<SurfaceMaterial>& looks = simulation.looks[static_cast<std::size_t>(body.object)];
            const RigidSolid& solid = *layout.solids[static_cast<std::size_t>(body.solid)];
            const Mat4 place = later_ == 0.0F ? frame.motions[b].place() : frame.motions[b].placeAfter(later_ * seconds);
            Falling falling{frame.motions[b].placeAfter((later_ + 1.0F) * seconds), {}, {}};
            const SurfaceMaterial* material = nullptr;
            std::uint32_t first = 0;
            std::uint32_t count = 0;
            const auto finish = [&] {
                if (count > 0) {
                    SceneDraw draw;
                    draw.mesh = solid.mesh;
                    draw.firstIndex = first;
                    draw.indices = count;
                    add(node, place, *material, std::move(draw), nullptr, &falling);
                }
                count = 0;
            };
            for (std::int32_t i = body.first; i < body.first + body.count; ++i) {
                const RigidSolid::Piece& piece = solid.pieces[static_cast<std::size_t>(layout.pieces[static_cast<std::size_t>(i)])];
                for (std::int32_t r = piece.firstRange; r < piece.firstRange + piece.ranges; ++r) {
                    const RigidSolid::Range& range = solid.ranges[static_cast<std::size_t>(r)];
                    const auto part = static_cast<std::size_t>(range.part);
                    const SurfaceMaterial& own = range.part >= 0 && part + 1 < looks.size() ? looks[part] : looks.back();
                    if (count > 0 && static_cast<std::uint32_t>(range.first) == first + count && own == *material) {
                        count += static_cast<std::uint32_t>(range.count);
                        falling.low = {std::min(falling.low.x, piece.low.x), std::min(falling.low.y, piece.low.y), std::min(falling.low.z, piece.low.z)};
                        falling.high = {std::max(falling.high.x, piece.high.x), std::max(falling.high.y, piece.high.y), std::max(falling.high.z, piece.high.z)};
                        continue;
                    }
                    finish();
                    material = &own;
                    first = static_cast<std::uint32_t>(range.first);
                    count = static_cast<std::uint32_t>(range.count);
                    falling.low = piece.low;
                    falling.high = piece.high;
                }
            }
            finish();
        }
    }

    void add(std::size_t node, const Mat4& shape, const SurfaceMaterial& material, SceneDraw draw,
             const SceneCard* relief, const Falling* falling = nullptr) {
        const Mat4 model = world_[node] * shape;
        const bool mirrored = determinant3(model) < 0.0F;
        const bool textured = options_.display == Render3DOptions::Display::Textured;
        const bool transparent = material.alpha == SurfaceAlpha::Blend && material.shading != SurfaceShading::ShadowCatcher;
        std::copy(material.textures.begin(), material.textures.end(), draw.pictures.begin());
        if (!textured) { // the viewport's plain shading: shape and alpha mode, no pictures
            const std::int32_t depth = draw.pictures[DepthMapPicture];
            draw.pictures.fill(-1);
            draw.pictures[DepthMapPicture] = depth;
        }
        draw.alpha = textured ? material.alpha : SurfaceAlpha::Opaque;
        draw.catcher = material.shading == SurfaceShading::ShadowCatcher;
        draw.castsShadows = material.castsShadows && !draw.catcher;
        draw.water = textured && material.water.depth > 0.0F;
        draw.culling = material.culling;
        if (mirrored && material.culling != CullingMode::DoubleSided) {
            draw.culling = material.culling == CullingMode::Backface ? CullingMode::Frontface : CullingMode::Backface;
        }

        DrawRecord record{};
        put(model, record.model);
        put(normalMatrix(model), record.normal);
        put(nextWorld()[node] * (falling ? falling->next : next_ && relief ? cardShape(node) : shape), record.nextModel);
        const SurfaceProjection& projection = material.projection;
        const LockedWorld* lock = nullptr;
        for (const LockedWorld& candidate : locks_) {
            lock = projection.locked && candidate.frame == projection.lockFrame ? &candidate : lock;
        }
        // Projections stay on a body where they were at rest.
        put(falling ? world_[node] : lock ? lock->world[node] * shape : model, record.projectorModel);
        for (std::size_t c = 0; c < 3; ++c) {
            record.baseColor[c] = material.baseColor[c];
            record.emission[c] = material.emission[c];
        }
        if (!textured) {
            record.emission[0] = record.emission[1] = record.emission[2] = 0.0F;
            if (material.texture(TextureSlot::BaseColor) >= 0) {
                record.baseColor[0] = record.baseColor[1] = record.baseColor[2] = 0.6F;
            }
        }
        record.baseColor[3] = material.opacity;
        record.emission[3] = material.alphaThreshold;
        record.glass[0] = material.transmission;
        record.glass[1] = material.ior;
        if (draw.water) {
            record.water[0] = material.water.depth;
            record.water[1] = material.water.foam;
            record.water[2] = material.water.ripples;
            record.water[3] = material.water.seconds;
            record.scatter = material.water.scatter;
        } else if (textured) {
            record.rock[0] = material.rock.strength;
            record.rock[1] = material.rock.size;
        }
        record.surface[0] = material.texture(TextureSlot::Metallic) >= 0 && !textured ? 0.0F : material.metallic;
        record.surface[1] = material.texture(TextureSlot::Roughness) >= 0 && !textured ? 0.5F : material.roughness;
        record.surface[2] = material.normalStrength;
        if (relief) {
            record.relief[0] = relief->displacement;
            record.relief[1] = 1.0F / static_cast<float>(relief->columns);
            record.relief[2] = 1.0F / static_cast<float>(relief->rows);
            record.bits |= relief->depthMap == SceneCard::DepthMap::Distance ? DrawRecord::DepthDistance : 0;
        }
        record.relief[3] = draw.nextMesh ? later_ : 0.0F;
        const SurfaceShading shading =
            textured ? material.shading : draw.catcher ? SurfaceShading::ShadowCatcher : SurfaceShading::Pbr;
        record.flags[0] = static_cast<std::int32_t>(shading);
        record.flags[1] = static_cast<std::int32_t>(draw.alpha);
        for (std::size_t slot = 0; slot < draw.pictures.size(); ++slot) {
            record.flags[2] |= draw.pictures[slot] >= 0 ? 1 << slot : 0;
        }
        const bool projected = textured && projection.projector >= 0 && material.texture(TextureSlot::BaseColor) >= 0;
        record.flags[3] = projected ? projection.projector : -1;
        draw.clampsPictures = draw.clampsPictures || projected;
        record.bits |= (projection.frontOnly ? DrawRecord::FrontOnly : 0) |
                          (projection.occlusion ? DrawRecord::Occluded : 0) | (mirrored ? DrawRecord::Mirrored : 0) |
                          (draw.mesh->hasNormals() ? 0 : DrawRecord::FacesCamera);

        const Vec3 low = falling ? falling->low : draw.mesh->boundsMin;
        const Vec3 high = falling ? falling->high : draw.mesh->boundsMax;
        const Vec3 extent = high - low;
        if (transparent && textured) {
            // Coplanar pictures (cards side by side in a plane) would share one
            // depth: each comes a millionth nearer than the one before.
            record.surface[3] = static_cast<float>(++blended_) * 1e-6F;
            const bool flat = !relief && std::min({extent.x, extent.y, extent.z}) <= 1e-7F * length(extent);
            ++(flat ? out_->flatBlends : out_->thickBlends);
        }
        const float depth = relief ? std::abs(relief->displacement) *
                                         (relief->depthMap == SceneCard::DepthMap::Distance ? 100.0F : 1.0F)
                                   : 0.0F;
        for (int corner = 0; corner < 8; ++corner) {
            bounds_.add(transformPoint(model, {(corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y,
                                               (corner & 4) ? high.z + depth : low.z - depth}));
        }
        out_->draws.push_back(record);
        out_->surfaces.push_back(std::move(draw));
    }

    Mat4 cardShape(std::size_t node) const {
        const auto payload = static_cast<std::size_t>(next_->payload[node]);
        return scaling({next_->cards[payload].aspect, 1.0F, 1.0F});
    }

    const Scene3D& scene_;
    const std::vector<Mat4>& world_;
    const Render3DOptions& options_;
    const std::vector<RigidFrameHandle>& bodies_;
    const std::vector<SimulationMeshesHandle>& meshes_;
    const float later_; // frames
    SceneFrameData* out_;
    const Scene3D* next_ = nullptr;
    std::vector<Mat4> nextWorld_;
    std::vector<LockedWorld> locks_;
    Bounds bounds_;
    int blended_ = 0;
};

} // namespace

// All layers are as large as the largest: the finest ones are halved until they fit.
static void fitShadows(std::vector<ShadowRecord>* shadows) {
    for (;;) {
        float most = 0.0F;
        for (const ShadowRecord& shadow : *shadows) {
            most = std::max(most, shadow.shape[0]);
        }
        const auto texels = static_cast<std::int64_t>(most);
        if (most <= 64.0F || texels * texels * static_cast<std::int64_t>(shadows->size()) <= MaximumShadowTexels) {
            return;
        }
        for (ShadowRecord& shadow : *shadows) {
            if (shadow.shape[0] == most) {
                shadow.shape[0] *= 0.5F;
                shadow.shape[1] *= 2.0F;
            }
        }
    }
}

RenderView renderViewOf(const Scene3D& scene, const std::vector<Mat4>& world, const CameraOptics& defaults) {
    RenderView view;
    const std::int32_t camera = scene.activeCamera;
    if (camera >= 0 && static_cast<std::size_t>(camera) < scene.nodeCount() &&
        scene.kind[static_cast<std::size_t>(camera)] == SceneNodeKind::Camera &&
        static_cast<std::size_t>(camera) < world.size()) {
        view.cameraWorld = world[static_cast<std::size_t>(camera)];
        view.optics = scene.cameras[static_cast<std::size_t>(scene.payload[static_cast<std::size_t>(camera)])];
        view.fromScene = true;
    } else {
        view.cameraWorld = lookAtWorld({0.0F, 0.0F, DefaultCameraDistance}, {0.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F});
        view.optics = defaults.sanitized();
    }
    return view;
}

namespace {

// Whether a point is within a closed mesh: how often a ray along x goes through it.
bool isWithin(const MeshData& mesh, const Vec3& p) {
    if (p.x < mesh.boundsMin.x || p.y < mesh.boundsMin.y || p.z < mesh.boundsMin.z || p.x > mesh.boundsMax.x || p.y > mesh.boundsMax.y || p.z > mesh.boundsMax.z) {
        return false;
    }
    bool in = false;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const float* a = &mesh.positions[mesh.indices[i] * 3U];
        const float* b = &mesh.positions[mesh.indices[i + 1] * 3U];
        const float* c = &mesh.positions[mesh.indices[i + 2] * 3U];
        // The sides of the triangle as functions of (y, z); a corner belongs to one side.
        const auto crosses = [&p](const float* s, const float* t) {
            return (s[2] > p.z) != (t[2] > p.z) && p.y < static_cast<double>(t[1] - s[1]) * (p.z - s[2]) / (t[2] - s[2]) + s[1];
        };
        if (crosses(a, b) != (crosses(b, c) != crosses(c, a))) {
            const Vec3 u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const Vec3 v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            const Vec3 n = cross(u, v);
            in = in != (n.x != 0.0F && a[0] - ((p.y - a[1]) * n.y + (p.z - a[2]) * n.z) / n.x > p.x);
        }
    }
    return in;
}

} // namespace

void buildFrameData(const Scene3D& scene, const std::vector<Mat4>& world, const Render3DOptions& options,
                    const CameraOptics& defaultCamera, int width, int height, SceneFrameData* out,
                    const SceneMoments& moments) {
    out->width = width;
    out->height = height;
    out->draws.clear();
    out->surfaces.clear();
    out->lights.clear();
    out->shadows.clear();
    out->projectors.clear();
    out->simulations.clear();
    out->environmentPicture = -1;
    out->domeRadius = 0.0F;
    out->flatBlends = out->thickBlends = 0;
    out->lists.clear();
    out->view = renderViewOf(scene, world, defaultCamera);
    const Mat4 view = viewMatrix(out->view.cameraWorld);

    CameraBlock& camera = out->camera;
    camera = CameraBlock{};
    put(projectionMatrix(out->view.optics, width, height) * view, camera.viewProjection);
    put(view, camera.view);
    put(Mat4::identity(), camera.environmentFromWorld);
    const Vec3 eye = originOf(out->view.cameraWorld);
    camera.cameraPosition[0] = eye.x;
    camera.cameraPosition[1] = eye.y;
    camera.cameraPosition[2] = eye.z;
    camera.ambient[0] = camera.ambient[1] = camera.ambient[2] = options.ambient;
    camera.ambient[3] = options.headlight ? 1.0F : 0.0F;
    camera.size[0] = static_cast<float>(width);
    camera.size[1] = static_cast<float>(height);
    camera.size[2] = 1.0F / static_cast<float>(std::max(1, width));
    camera.size[3] = 1.0F / static_cast<float>(std::max(1, height));

    FrameBuilder builder(scene, world, options, moments, out);
    const RenderView nextView = renderViewOf(builder.nextScene(), builder.nextWorld(), defaultCamera);
    put(projectionMatrix(nextView.optics, width, height) * viewMatrix(nextView.cameraWorld), camera.nextViewProjection);
    for (std::size_t i = 0; i < scene.nodeCount(); ++i) {
        const auto payload = static_cast<std::size_t>(std::max(scene.payload[i], 0));
        if (scene.kind[i] == SceneNodeKind::Mesh) {
            builder.mesh(i, payload);
        } else if (scene.kind[i] == SceneNodeKind::Card) {
            builder.card(i, payload);
        } else if (scene.kind[i] == SceneNodeKind::Simulation) {
            builder.simulation(i, payload);
        }
    }

    const bool shades = options.shading == Render3DOptions::Shading::Final;
    ShadowViews shadows(&out->shadows, builder.bounds());
    if (shades && scene.fog && options.display != Render3DOptions::Display::Wireframe) {
        put(*scene.fog, camera);
    }
    // Lights after the surfaces: their shadow maps cover all of them.
    for (std::size_t i = 0; shades && i < scene.nodeCount(); ++i) {
        if (scene.kind[i] != SceneNodeKind::Light) {
            continue;
        }
        const SceneLight& light = scene.lights[static_cast<std::size_t>(scene.payload[i])];
        if (light.kind == LightKind::Environment) {
            if (camera.counts[2] == 0) { // the first one lights the scene
                camera.counts[2] = 1;
                out->environmentPicture = light.texture;
                for (std::size_t c = 0; c < 3; ++c) {
                    camera.environment[c] = light.color[c] * light.intensity;
                }
                Mat4 turn = transposed(normalMatrix(world[i])); // the rotation alone, inverted
                for (int row = 0; row < 3; ++row) {
                    const Vec3 axis = normalized({turn.at(row, 0), turn.at(row, 1), turn.at(row, 2)});
                    turn.at(row, 0) = axis.x;
                    turn.at(row, 1) = axis.y;
                    turn.at(row, 2) = axis.z;
                }
                put(turn, camera.environmentFromWorld);
                if (light.shadow.enabled && !builder.bounds().isEmpty()) {
                    out->domeCentre = builder.bounds().centre();
                    out->domeRadius = std::max(builder.bounds().radius(), 1e-4F) * BallMargin;
                }
            }
            continue;
        }
        const Vec3 position = originOf(world[i]);
        const Vec3 direction = normalized(transformVector(world[i], {0.0F, 0.0F, -1.0F}));
        LightRecord record{};
        record.position[0] = position.x;
        record.position[1] = position.y;
        record.position[2] = position.z;
        record.position[3] = static_cast<float>(light.kind);
        record.direction[0] = direction.x;
        record.direction[1] = direction.y;
        record.direction[2] = direction.z;
        record.direction[3] = std::cos(0.5F * light.coneAngle * Pi / 180.0F);
        for (std::size_t c = 0; c < 3; ++c) {
            record.color[c] = light.color[c] * light.intensity;
        }
        record.color[3] = std::cos(std::max(0.5F * light.coneAngle - light.penumbra, 0.0F) * Pi / 180.0F);
        record.shadow[0] = shadows.add(light, position, direction);
        record.shadow[1] = static_cast<float>(light.shadow.filter);
        record.shadow[2] = light.shadow.bias;
        record.shadow[3] = light.shadow.softness;
        record.reach[1] = light.shadow.enabled ? 1.0F : 0.0F;
        if (light.kind == LightKind::Area) {
            const Vec3 across = transformVector(world[i], {0.5F * light.width, 0.0F, 0.0F});
            const Vec3 up = transformVector(world[i], {0.0F, 0.5F * light.height, 0.0F});
            const float area = 4.0F * length(cross(across, up));
            for (int c = 0; c < 3; ++c) {
                record.across[c] = c == 0 ? across.x : c == 1 ? across.y : across.z;
                record.up[c] = c == 0 ? up.x : c == 1 ? up.y : up.z;
            }
            record.reach[2] = area;
            record.shadow[3] = std::sqrt(area / Pi); // as wide as a disc of its size
        }
        out->lights.push_back(record);
    }

    for (std::size_t p = 0; p < scene.projectors.size(); ++p) {
        const SceneProjector& projector = scene.projectors[p];
        constexpr int Height = 1080;
        const int across = std::max(1, static_cast<int>(std::lround(projector.aspect * Height)));
        const Mat4 projectorView = viewMatrix(projector.world);
        const Vec3 position = originOf(projector.world);
        ProjectorRecord record{};
        put(projectionMatrix(projector.optics, across, Height) * projectorView, record.viewProjection);
        record.position[0] = position.x;
        record.position[1] = position.y;
        record.position[2] = position.z;
        const bool tested = std::any_of(out->draws.begin(), out->draws.end(), [p](const DrawRecord& draw) {
            return draw.flags[3] == static_cast<std::int32_t>(p) && (draw.bits & DrawRecord::Occluded) != 0;
        });
        record.position[3] = tested ? shadows.add(projectorView, projector.optics, across, Height, position) : -1.0F;
        out->projectors.push_back(record);
    }

    fitShadows(&out->shadows);
    SceneClusters::addLights(out);
    camera.counts[0] = static_cast<std::int32_t>(out->lights.size());
    const bool holdout = options.holdout && !options.tracesPaths() && options.shading == Render3DOptions::Shading::Final;
    camera.counts[1] = holdout ? SceneFrameData::HoldoutShading : static_cast<std::int32_t>(options.shading);
    camera.counts[3] = static_cast<std::int32_t>(options.depthOutput);
    camera.display[0] = static_cast<std::int32_t>(options.display);
    camera.display[2] = out->domeRadius > 0.0F ? static_cast<std::int32_t>(out->shadows.size()) : -1;
    camera.display[3] = shades && !holdout && options.reflections == Render3DOptions::Reflections::ScreenSpace &&
                        options.display != Render3DOptions::Display::Wireframe;
    for (std::size_t i = 0; i < out->surfaces.size(); ++i) {
        Mat4 model;
        std::copy(std::begin(out->draws[i].model), std::end(out->draws[i].model), model.m.begin());
        if (out->surfaces[i].water && isWithin(*out->surfaces[i].mesh, transformPoint(inverted(model), eye))) {
            camera.cameraPosition[3] = static_cast<float>(i + 1);
        }
    }
}
