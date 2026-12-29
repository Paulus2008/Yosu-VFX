#include "SceneEvaluator.h"

#include "backend/Scene3D/Model/ExtrudedText.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Scene3D/Model/Merge3D.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Simulation/SimulationRecipe.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace {

int choice(const std::vector<float>& values, int index, int count) {
    const float value = static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F;
    return std::clamp(static_cast<int>(std::lround(value)), 0, count - 1);
}

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : fallback;
}

using Textures = std::array<std::int32_t, TextureSlotCount>;

// The pictures of a mesh or card, by TextureSlot.
Textures texturesOf(const SceneRecipeNode& node) {
    Textures textures{};
    std::copy_n(node.pictures.begin(), TextureSlotCount, textures.begin());
    return textures;
}

// A picture takes the place of the value it stands for.
void wear(const Textures& textures, SurfaceMaterial* material) {
    material->textures = textures;
    if (material->texture(TextureSlot::BaseColor) >= 0) {
        material->baseColor = {1.0F, 1.0F, 1.0F};
    }
    if (material->texture(TextureSlot::Metallic) >= 0) {
        material->metallic = 1.0F;
    }
    if (material->texture(TextureSlot::Roughness) >= 0) {
        material->roughness = 1.0F;
    }
    if (material->texture(TextureSlot::Emission) >= 0) {
        material->emission = {1.0F, 1.0F, 1.0F};
    }
}

// The surface block at `offset` (SceneValues::Surface...).
void readSurface(const SceneRecipeNode& node, int offset, SurfaceMaterial* material) {
    using namespace SceneValues;
    const auto at = [&](int index, float fallback) { return valueAt(node.values, offset + index, fallback); };
    const auto on = [&](int index) { return choice(node.values, offset + index, 2) == 1; };
    material->metallic = std::clamp(at(SurfaceMetallic, 0.0F), 0.0F, 1.0F);
    material->roughness = std::clamp(at(SurfaceRoughness, 0.5F), 0.0F, 1.0F);
    material->normalStrength = std::max(0.0F, at(SurfaceNormalStrength, 1.0F));
    material->opacity = std::clamp(at(SurfaceOpacity, 1.0F), 0.0F, 1.0F);
    material->alpha = static_cast<SurfaceAlpha>(choice(node.values, offset + SurfaceAlphaMode, 3));
    material->alphaThreshold = std::clamp(at(SurfaceAlphaThreshold, 0.5F), 0.0F, 1.0F);
    material->culling = static_cast<CullingMode>(choice(node.values, offset + SurfaceCulling, 3));
    material->castsShadows = on(SurfaceCastShadows);
    material->projection.frontOnly = on(SurfaceFrontOnly);
    material->projection.occlusion = on(SurfaceOcclusion);
}

void readGlass(const SceneRecipeNode& node, int transmission, int ior, SurfaceMaterial* material) {
    material->transmission = std::clamp(valueAt(node.values, transmission, 0.0F), 0.0F, 1.0F);
    material->ior = std::clamp(valueAt(node.values, ior, 1.5F), 1.0F, 3.0F);
}

void readColors(const SceneRecipeNode& node, int color, int emission, SurfaceMaterial* material) {
    for (std::size_t i = 0; i < 3; ++i) {
        const int channel = static_cast<int>(i);
        material->baseColor[i] = std::max(0.0F, valueAt(node.values, color + channel, 0.8F));
        material->emission[i] = std::max(0.0F, valueAt(node.values, emission + channel, 0.0F));
    }
}

// Letters of a Text 3D that go their own way (SceneValues::TextLetters).
class LetterMotion final {
public:
    LetterMotion(const std::vector<float>& values, std::size_t letters) : values_(values), letters_(static_cast<float>(letters)) {}

    bool moves() const {
        using namespace SceneValues;
        for (int i = 0; i < 6; ++i) {
            if (at(LetterMove + i) != 0.0F) {
                return true;
            }
        }
        return at(LetterScale) != 1.0F;
    }

    Mat4 of(std::size_t letter, const Vec3& pivot) const {
        using namespace SceneValues;
        const auto share = [&](int channel) { return shareOf(static_cast<float>(letter), channel); };
        const float scale = std::max(1e-4F, 1.0F + (at(LetterScale) - 1.0F) * share(6));
        return composeTrs({at(LetterMove) * share(0), at(LetterMove + 1) * share(1), at(LetterMove + 2) * share(2)},
                          {at(LetterTurn) * share(3), at(LetterTurn + 1) * share(4), at(LetterTurn + 2) * share(5)}, {scale, scale, scale},
                          RotationOrder::XYZ, pivot);
    }

private:
    float at(int index) const { return valueAt(values_, SceneValues::TextLetters + index, index == SceneValues::LetterScale ? 1.0F : 0.0F); }
    // How much of the letters' transform one of them has.
    float shareOf(float letter, int channel) const {
        using namespace SceneValues;
        const float phase = at(LetterPhase);
        const float width = std::max(0.1F, at(LetterSpreadWidth));
        switch (static_cast<LetterSpread>(choice(values_, TextLetters + LetterMode, 4))) {
        case LetterSpread::Stagger: {
            const float t = std::clamp((phase * (letters_ - 1.0F + width) - letter) / width, 0.0F, 1.0F);
            return 1.0F - t * t * (3.0F - 2.0F * t);
        }
        case LetterSpread::Wave: return std::sin(6.2831853F * (phase - letter / width));
        case LetterSpread::Random: {
            const float step = std::floor(phase);
            const float t = phase - step;
            const float s = t * t * (3.0F - 2.0F * t);
            return randomOf(letter, channel, step) * (1.0F - s) + randomOf(letter, channel, step + 1.0F) * s;
        }
        case LetterSpread::All: break;
        }
        return 1.0F;
    }
    float randomOf(float letter, int channel, float step) const {
        Hasher64 hasher;
        hasher.add(letter);
        hasher.add(channel);
        hasher.add(step);
        hasher.add(at(SceneValues::LetterSeed));
        return static_cast<float>(static_cast<double>(hasher.value() >> 40U) / 8388607.5 - 1.0);
    }

    const std::vector<float>& values_;
    float letters_;
};

// Meshes with tangents are kept by what they were made from: scenes are
// evaluated for every frame, their meshes seldom change.
MeshHandle tangentMesh(const MeshHandle& mesh) {
    constexpr std::size_t Most = 1024; // a text has three per letter
    static std::mutex mutex;
    static std::unordered_map<std::uint64_t, MeshHandle> known;
    if (!mesh) {
        return mesh;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex);
        if (const auto found = known.find(mesh->contentHash); found != known.end()) {
            return found->second;
        }
    }
    MeshHandle made = withTangents(mesh);
    const std::lock_guard<std::mutex> lock(mutex);
    if (known.size() >= Most) {
        known.clear();
    }
    return known.emplace(mesh->contentHash, std::move(made)).first->second;
}

// The materials a file brings, with what only the node can say: how it is shaded, culled
// and projected on. Pictures wired to the node take the place of the file's.
void dress(Scene3D* scene, const SceneRecipeNode& node, const SurfaceMaterial& own) {
    const Textures wired = texturesOf(node);
    for (std::size_t mesh = 0; mesh < scene->meshes.size(); ++mesh) {
        for (SurfaceMaterial& part : scene->parts[mesh]) {
            if (part == SurfaceMaterial()) { // the file says nothing about it
                part = own;
                continue;
            }
            Textures textures = part.textures;
            for (std::size_t slot = 0; slot < textures.size(); ++slot) {
                textures[slot] = wired[slot] >= 0 ? wired[slot] : textures[slot];
            }
            SurfaceMaterial made = own;
            wear(wired, &part);
            part.textures = textures;
            made.baseColor = part.baseColor;
            made.emission = part.emission;
            made.metallic = part.metallic;
            made.roughness = part.roughness;
            made.opacity = part.opacity;
            made.textures = part.textures;
            made.alphaThreshold = part.alpha == SurfaceAlpha::Cutout ? part.alphaThreshold : own.alphaThreshold;
            made.alpha = part.alpha != SurfaceAlpha::Opaque ? part.alpha : own.alpha;
            part = made;
        }
        scene->materials[mesh] = scene->parts[mesh].empty() ? own : scene->parts[mesh].front();
    }
}

class Evaluator final {
public:
    Evaluator(SceneAssetCache& assets, const SceneImportOptions& options, SceneLetters letters, SceneEvaluation* out)
        : assets_(assets), options_(options), letters_(letters), out_(out) {}

    Scene3D mesh(const SceneRecipeNode& node) {
        using namespace SceneValues;
        const Mat4 local = transformFromValues(node.values);
        SurfaceMaterial material;
        readColors(node, MeshColor, MeshEmission, &material);
        material.shading = static_cast<SurfaceShading>(choice(node.values, MeshUnlit, 3));
        readSurface(node, MeshSurface, &material);
        readGlass(node, MeshTransmission, MeshIor, &material);
        material.rock.strength = std::max(0.0F, valueAt(node.values, MeshDetail, 0.0F));
        material.rock.size = std::max(1e-3F, valueAt(node.values, MeshDetailSize, 10.0F));
        wear(texturesOf(node), &material);
        Scene3D scene;
        project(node, MeshProjectionHold, &scene, &material);
        switch (static_cast<MeshSourceKind>(choice(node.values, MeshSource, 4))) {
        case MeshSourceKind::Cube: scene.addMesh("cube", MeshPrimitives::cube(), material, local); break;
        case MeshSourceKind::Plane: scene.addMesh("plane", MeshPrimitives::plane(), material, local); break;
        case MeshSourceKind::Sphere:
            scene.addMesh("sphere", MeshPrimitives::sphere(), material, local);
            break;
        case MeshSourceKind::File: {
            if (node.text.empty()) {
                out_->messages.push_back("Mesh 3D: no file chosen");
                break;
            }
            const std::filesystem::path path = std::filesystem::u8path(node.text);
            SceneImportOptions options = options_;
            options.take = static_cast<int>(std::lround(node.values[MeshTake]));
            SceneAsset asset = assets_.load(path, options, node.time);
            versions_.add(asset.version);
            for (const std::string& warning : asset.warnings) {
                out_->messages.push_back(node.text + ": " + warning);
            }
            if (!asset.scene) {
                out_->messages.push_back(asset.error);
                break;
            }
            // The imported hierarchy below a group with the node transform.
            Scene3D imported = *asset.scene;
            if (choice(node.values, MeshMaterials, 2) == 0) {
                dress(&imported, node, material);
            } else {
                imported.files.clear();
                std::fill(imported.materials.begin(), imported.materials.end(), material);
                std::fill(imported.parts.begin(), imported.parts.end(), std::vector<SurfaceMaterial>());
            }
            imported.projectors = std::move(scene.projectors);
            if (choice(node.values, MeshFileCamera, 2) == 0) {
                imported.activeCamera = -1; // file cameras are listed, the graph picks the camera
            }
            scene = mergeScenes({{&imported, local, path.stem().u8string()}});
            break;
        }
        }
        for (std::size_t mesh = 0; mesh < scene.meshes.size(); ++mesh) {
            const auto bumpy = [](const SurfaceMaterial& m) { return m.texture(TextureSlot::Normal) != -1; };
            if (bumpy(scene.materials[mesh]) || std::any_of(scene.parts[mesh].begin(), scene.parts[mesh].end(), bumpy)) {
                scene.meshes[mesh] = tangentMesh(scene.meshes[mesh]);
            }
        }
        return scene;
    }

    Scene3D text(const SceneRecipeNode& node) {
        using namespace SceneValues;
        Scene3D scene;
        if (!node.shape || node.shape->glyphs.empty()) {
            return scene;
        }
        TextExtrusion extrusion;
        extrusion.size = std::max(1e-3F, valueAt(node.values, TextSize, 1.0F));
        extrusion.depth = std::max(0.0F, valueAt(node.values, TextDepth, 0.2F));
        extrusion.bevel = std::max(0.0F, valueAt(node.values, TextBevelWidth, 0.02F));
        extrusion.profile = static_cast<BevelProfile>(choice(node.values, TextBevelProfile, BevelProfileCount));
        extrusion.subdivisions =
            std::clamp(static_cast<int>(std::lround(valueAt(node.values, TextBevelSubdivisions, 4.0F))), 1, TextExtrusion::MostSubdivisions);

        std::array<SurfaceMaterial, TextZoneCount> materials;
        SurfaceMaterial& front = materials[0];
        readColors(node, TextColor, TextEmission, &front);
        front.shading = static_cast<SurfaceShading>(choice(node.values, TextShading, 3));
        readSurface(node, TextSurface, &front);
        readGlass(node, TextTransmission, TextIor, &front);
        project(node, TextProjectionHold, &scene, &front);
        for (std::size_t zone = 1; zone < TextZoneCount; ++zone) {
            const int block = TextZones + static_cast<int>(zone - 1) * ZoneFloats;
            materials[zone] = front;
            if (choice(node.values, block + ZoneOwn, 2) == 1) {
                readColors(node, block + ZoneColor, block + ZoneEmission, &materials[zone]);
                materials[zone].metallic = std::clamp(valueAt(node.values, block + ZoneMetallic, 0.0F), 0.0F, 1.0F);
                materials[zone].roughness = std::clamp(valueAt(node.values, block + ZoneRoughness, 0.5F), 0.0F, 1.0F);
            }
        }
        const bool bumpy = node.pictures[TextNormalPicture] >= 0;
        for (std::size_t zone = 0; zone < TextZoneCount; ++zone) {
            const std::array<std::size_t, TextZoneCount> colors{TextFrontPicture, TextBevelPicture, TextSidesPicture};
            const bool own = zone > 0 && choice(node.values, TextZones + static_cast<int>(zone - 1) * ZoneFloats + ZoneOwn, 2) == 1;
            Textures textures{-1, -1, -1, -1, -1};
            const std::int32_t color = node.pictures[colors[zone]];
            textures[static_cast<std::size_t>(TextureSlot::BaseColor)] = color >= 0 || own ? color : node.pictures[TextFrontPicture];
            textures[static_cast<std::size_t>(TextureSlot::Normal)] = node.pictures[TextNormalPicture];
            textures[static_cast<std::size_t>(TextureSlot::Emission)] = own ? -1 : node.pictures[TextEmissionPicture];
            wear(textures, &materials[zone]);
        }

        const LetterMotion motion(node.values, node.shape->glyphs.size());
        const bool apart = motion.moves() || letters_ == SceneLetters::Apart;
        const ExtrudedText::Solids solids = ExtrudedText::of(*node.shape, extrusion, !apart);
        const std::int32_t root = scene.addGroup("text", transformFromValues(node.values));
        constexpr std::array<const char*, TextZoneCount> Names{"front", "bevel", "sides"};
        for (std::size_t letter = 0; letter < solids->size(); ++letter) {
            const TextSolid& solid = (*solids)[letter];
            const std::string number = apart ? " " + std::to_string(letter + 1) : std::string();
            const Mat4 place = motion.moves() ? motion.of(letter, solid.centre) : Mat4::identity();
            const std::int32_t holds = apart ? scene.addSolid("letter" + number, place, root) : root;
            for (std::size_t zone = 0; zone < TextZoneCount; ++zone) {
                if (solid.zones[zone]) {
                    scene.addMesh(Names[zone] + number, bumpy ? tangentMesh(solid.zones[zone]) : solid.zones[zone], materials[zone], Mat4::identity(), holds);
                }
            }
        }
        return scene;
    }

    Scene3D camera(const SceneRecipeNode& node) {
        using namespace SceneValues;
        CameraOptics optics;
        optics.focalLengthMm = valueAt(node.values, FocalLength, 35.0F);
        optics.filmbackWidthMm = valueAt(node.values, FilmbackWidth, 36.0F);
        optics.filmbackHeightMm = valueAt(node.values, FilmbackHeight, 24.0F);
        optics.pixelAspect = valueAt(node.values, PixelAspect, 1.0F);
        optics.nearClip = valueAt(node.values, NearClip, 0.1F);
        optics.farClip = valueAt(node.values, FarClip, 10000.0F);
        optics.fit = static_cast<FilmFit>(choice(node.values, FilmFitChoice, FilmFitCount));
        optics.distortion = LensDistortion::fromCoefficients(node.lens);
        Scene3D scene;
        scene.addCamera("camera", optics, transformFromValues(node.values));
        return scene;
    }

    Scene3D light(const SceneRecipeNode& node) {
        using namespace SceneValues;
        SceneLight light;
        for (std::size_t i = 0; i < 3; ++i) {
            light.color[i] = std::max(0.0F, valueAt(node.values, LightColor + static_cast<int>(i), 1.0F));
        }
        light.intensity = std::max(0.0F, valueAt(node.values, LightIntensity, 1.0F));
        light.kind = static_cast<LightKind>(choice(node.values, LightKindChoice, LightKindCount));
        light.coneAngle = std::clamp(valueAt(node.values, LightCone, 45.0F), 1.0F, 175.0F);
        light.penumbra = std::clamp(valueAt(node.values, LightPenumbra, 5.0F), 0.0F, 0.5F * light.coneAngle);
        light.shadow.enabled = choice(node.values, light.kind == LightKind::Environment ? LightEnvironmentShadows : LightShadows, 2) == 1;
        light.shadow.filter = static_cast<ShadowFilter>(choice(node.values, LightShadowFilter, 3));
        light.shadow.resolution = 1024 << choice(node.values, LightShadowResolution, 3);
        light.shadow.bias = std::max(0.0F, valueAt(node.values, LightShadowBias, 1.5F));
        light.shadow.softness = std::max(0.0F, valueAt(node.values, LightShadowSoftness, 0.05F));
        light.width = std::max(1e-3F, valueAt(node.values, LightWidth, 1.0F));
        light.height = std::max(1e-3F, valueAt(node.values, LightHeight, 1.0F));
        light.texture = light.kind == LightKind::Environment ? node.pictures[0] : -1;
        Scene3D scene;
        scene.addLight("light", light, transformFromValues(node.values));
        return scene;
    }

    static Scene3D fog(const SceneRecipeNode& node) {
        using namespace SceneValues;
        SceneFog fog;
        for (std::size_t c = 0; c < 3; ++c) {
            fog.color[c] = std::max(0.0F, valueAt(node.values, FogColor + static_cast<int>(c), 1.0F));
        }
        fog.density = std::max(0.0F, valueAt(node.values, FogDensity, 1.0F)) * 1e-3F;
        fog.ground = valueAt(node.values, FogGround, 0.0F);
        fog.falloff = std::max(0.01F, valueAt(node.values, FogFalloff, 100.0F));
        fog.anisotropy = std::clamp(valueAt(node.values, FogAnisotropy, 0.6F), -0.95F, 0.95F);
        fog.start = std::max(0.0F, valueAt(node.values, FogStart, 0.0F));
        fog.opacity = std::clamp(valueAt(node.values, FogOpacity, 1.0F), 0.0F, 1.0F);
        fog.chunks = std::clamp(static_cast<int>(std::lround(valueAt(node.values, FogChunks, 16.0F))), 1, 64);
        const int along = choice(node.values, FogAlong, 3);
        const auto curve = [&](int which) {
            const int there = FogFloats + which * (1 + SceneFog::Knots);
            std::vector<float> knots;
            for (int k = 1; valueAt(node.values, there, 0.0F) > 0.0F && k <= SceneFog::Knots; ++k) {
                knots.push_back(valueAt(node.values, there + k, 0.0F));
            }
            return knots;
        };
        fog.vertical = along != 1;
        fog.distance = std::max(0.1F, valueAt(node.values, FogDistance, 1000.0F));
        if (fog.vertical) {
            fog.up = curve(0);
        }
        if (along != 0) {
            fog.out = curve(1);
            for (int k = static_cast<int>(fog.out.size()); k < SceneFog::Knots; ++k) { // exponentially thicker, as a new Math node has it
                fog.out.push_back(std::expm1(3.0F * static_cast<float>(k) / static_cast<float>(SceneFog::Knots - 1)) / std::expm1(3.0F));
            }
        }
        Scene3D scene;
        scene.fog = std::move(fog);
        return scene;
    }

    Scene3D card(const SceneRecipeNode& node, float aspect) {
        using namespace SceneValues;
        SceneCard card;
        card.material.shading = static_cast<SurfaceShading>(choice(node.values, CardShading, 3));
        readSurface(node, CardSurface, &card.material);
        wear(texturesOf(node), &card.material);
        card.aspect = aspect > 0.0F ? aspect : 16.0F / 9.0F;
        card.depthTexture = node.pictures[DepthMapPicture];
        card.depthMap = static_cast<SceneCard::DepthMap>(choice(node.values, CardDepthMap, 2));
        card.displacement = valueAt(node.values, CardDisplacement, 0.0F);
        const auto cells = [&node](int index) {
            return std::clamp(static_cast<int>(std::lround(valueAt(node.values, index, 1.0F))), 1, CardMaximumSubdivision);
        };
        card.columns = cells(CardColumns);
        card.rows = cells(CardRows);
        Scene3D scene;
        project(node, CardProjectionHold, &scene, &card.material);
        scene.addCard("card", card, transformFromValues(node.values));
        return scene;
    }

    Scene3D merge(const SceneRecipeNode& node, const Scene3D* main, const Scene3D* second) {
        using namespace SceneValues;
        CameraSelection cameras;
        switch (choice(node.values, MergeCamera, 3)) {
        case 0: cameras.mode = CameraSelection::Mode::Input; cameras.input = 0; break;
        case 1: cameras.mode = CameraSelection::Mode::Input; cameras.input = 1; break;
        default:
            cameras.mode = CameraSelection::Mode::ByName;
            cameras.name = node.text;
            break;
        }
        return mergeScenes({{main, Mat4::identity(), {}},
                            {second, transformFromValues(node.values, MergeOffset), {}}},
                           cameras);
    }

    static SurfaceMaterial waterOf(const std::vector<float>& values) {
        const auto at = [&values](int index) { return values[static_cast<std::size_t>(index)]; };
        SurfaceMaterial look;
        for (int c = 0; c < 3; ++c) {
            look.baseColor[static_cast<std::size_t>(c)] = std::clamp(at(LiquidSurfaceValues::Color + c), 0.0F, 1.0F);
        }
        look.water.depth = std::max(at(LiquidSurfaceValues::Depth), 1e-4F);
        look.transmission = 1.0F;
        look.ior = at(LiquidSurfaceValues::Refraction);
        look.roughness = at(LiquidSurfaceValues::Roughness);
        look.water.foam = at(LiquidSurfaceValues::Foam);
        look.water.ripples = std::max(at(LiquidSurfaceValues::Ripples), 0.0F);
        look.water.scatter = std::max(at(LiquidSurfaceValues::Scatter), 0.0F);
        look.alpha = SurfaceAlpha::Blend;
        return look;
    }

    Scene3D simulation(const SceneRecipeNode& node) {
        const SimulationRecipe& recipe = *node.simulation;
        Scene3D scene;
        SceneSimulation simulation{node.simulation, node.particles, node.volume, node.rigid, node.liquid, node.deformable, {}, {}};
        if (node.liquid && recipe.now && recipe.now->liquid.surface >= 0) {
            simulation.water = waterOf(recipe.now->rows[static_cast<std::size_t>(recipe.now->liquid.surface)].values);
            simulation.water.water.seconds = static_cast<float>(static_cast<double>(recipe.start + recipe.step) / std::max(recipe.framesPerSecond, 1e-3));
        }
        for (std::size_t object = 0; (node.rigid || node.deformable) && object < recipe.looks.size(); ++object) {
            const SimulationRecipe::Look& look = recipe.looks[object];
            std::vector<SurfaceMaterial>& materials = simulation.looks.emplace_back();
            if (look.scene) {
                // As RigidScene::partsOf(): bodies and deformables name their materials by these rows.
                const SceneEvaluation evaluated = evaluateRecipe(*look.scene, assets_, options_, SceneLetters::Apart);
                include(evaluated);
                const auto firstProjector = static_cast<std::int32_t>(scene.projectors.size());
                scene.projectors.insert(scene.projectors.end(), evaluated.scene->projectors.begin(), evaluated.scene->projectors.end());
                const auto graphPictures = static_cast<std::int32_t>(look.scene->pictures.size());
                const auto worn = [&](SurfaceMaterial material) {
                    for (std::int32_t& picture : material.textures) {
                        if (picture >= graphPictures) {
                            picture = scene.addFile(evaluated.scene->files[static_cast<std::size_t>(picture - graphPictures)]);
                        } else {
                            picture = picture >= 0 && static_cast<std::size_t>(picture) < look.pictures.size() ? look.pictures[static_cast<std::size_t>(picture)] : -1;
                        }
                    }
                    material.textures[static_cast<std::size_t>(TextureSlot::Normal)] = -1; // pieces have no tangents
                    material.projection.projector += material.projection.projector >= 0 ? firstProjector : 0;
                    return material;
                };
                for (const ScenePart& part : scenePartsOf(*evaluated.scene)) {
                    std::transform(part.materials, part.materials + part.materialCount, std::back_inserter(materials), worn);
                }
            }
            const SurfaceMaterial first = materials.empty() ? SurfaceMaterial() : materials.front();
            const std::size_t rigid = recipe.now->rigid.objects.size();
            materials.push_back(object < rigid ? insideOf(recipe, object, first) : ropeOf(recipe, object - rigid, first));
        }
        scene.addSimulation("Simulation", std::move(simulation), Mat4::identity());
        return scene;
    }

    std::uint64_t assetVersion() const { return versions_.value(); }
    void include(const SceneEvaluation& other) {
        versions_.add(other.assetVersion);
        out_->messages.insert(out_->messages.end(), other.messages.begin(), other.messages.end());
    }
    static bool usesFiles(const SceneRecipeNode& node) {
        return node.enabled && ((node.op == SceneOp::Mesh &&
                                 choice(node.values, SceneValues::MeshSource, 4) ==
                                     static_cast<int>(SceneValues::MeshSourceKind::File)) ||
                                (node.projector && std::any_of(node.projector->nodes.begin(), node.projector->nodes.end(),
                                                               &Evaluator::usesFiles)));
    }

private:
    // Where a body broke: as outside, or what the last Voronoi Fracture says.
    static SurfaceMaterial insideOf(const SimulationRecipe& recipe, std::size_t object, SurfaceMaterial material) {
        material.projection = {};
        for (const std::int32_t step : recipe.now->rigid.objects[object].steps) {
            const SimulationRow& row = recipe.now->rows[static_cast<std::size_t>(step)];
            using namespace FractureValues;
            if (row.op == SimulationOp::RigidFracture && valueAt(row.values, Own, 0.0F) > 0.5F) {
                material = {};
                for (int c = 0; c < 3; ++c) {
                    material.baseColor[static_cast<std::size_t>(c)] = valueAt(row.values, Color + c, 1.0F);
                }
                material.roughness = valueAt(row.values, Roughness, 0.8F);
                material.metallic = valueAt(row.values, Metallic, 0.0F);
            }
        }
        return material;
    }
    // What a rope wears; else `material`.
    static SurfaceMaterial ropeOf(const SimulationRecipe& recipe, std::size_t object, SurfaceMaterial material) {
        using namespace DeformableValues;
        const std::vector<float>& values = recipe.now->rows[static_cast<std::size_t>(recipe.now->deformer.objects[object].row)].values;
        if (choice(values, Kind, 3) == static_cast<int>(DeformableKind::Rope)) {
            material = {};
            for (int c = 0; c < 3; ++c) {
                material.baseColor[static_cast<std::size_t>(c)] = valueAt(values, Color + c, 1.0F);
            }
            material.roughness = valueAt(values, Roughness, 0.7F);
        }
        return material;
    }
    // The camera on the row's Projector port; its hold values start at `hold`.
    void project(const SceneRecipeNode& node, int hold, Scene3D* scene, SurfaceMaterial* material) {
        if (!node.projector) {
            return;
        }
        const SceneEvaluation evaluated = evaluateRecipe(*node.projector, assets_, options_);
        include(evaluated);
        const RenderView view = renderViewOf(*evaluated.scene, evaluateWorld(*evaluated.scene), CameraOptics());
        material->projection.projector = static_cast<std::int32_t>(scene->projectors.size());
        material->projection.locked =
            choice(node.values, hold, 3) == static_cast<int>(SceneValues::ProjectionHold::Lock);
        material->projection.lockFrame = std::llround(valueAt(node.values, hold + 1, 0.0F));
        scene->projectors.push_back({view.cameraWorld, view.optics, node.projector->cardAspect});
    }

    SceneAssetCache& assets_;
    const SceneImportOptions& options_;
    SceneLetters letters_;
    SceneEvaluation* out_;
    Hasher64 versions_;
};

} // namespace

SceneEvaluation evaluateRecipe(const SceneRecipe& recipe, SceneAssetCache& assets,
                               const SceneImportOptions& importOptions, SceneLetters letters) {
    SceneEvaluation evaluation;
    std::string error;
    if (!recipe.validate(&error)) {
        evaluation.messages.push_back(error);
        evaluation.scene = std::make_shared<const Scene3D>();
        return evaluation;
    }
    Evaluator evaluator(assets, importOptions, letters, &evaluation);
    // One scene per row; rows only read earlier rows, so one pass suffices.
    std::vector<Scene3D> results(recipe.nodes.size());
    bool usesFiles = false;
    for (std::size_t row = 0; row < recipe.nodes.size(); ++row) {
        const SceneRecipeNode& node = recipe.nodes[row];
        const auto input = [&](int port) -> const Scene3D* {
            const std::int32_t source = node.inputs[static_cast<std::size_t>(port)];
            return source >= 0 ? &results[static_cast<std::size_t>(source)] : nullptr;
        };
        Scene3D& out = results[row];
        std::int32_t firstPlaced = 0;
        bool places = node.op != SceneOp::Simulation; // that one has no transform block
        usesFiles = usesFiles || Evaluator::usesFiles(node);
        switch (node.op) {
        case SceneOp::Mesh:
            if (node.enabled) {
                out = evaluator.mesh(node);
            }
            break;
        case SceneOp::Text:
            if (node.enabled) {
                out = evaluator.text(node);
            }
            break;
        case SceneOp::Camera:
            if (node.enabled) {
                out = evaluator.camera(node);
            }
            break;
        case SceneOp::Light:
            if (node.enabled) {
                out = evaluator.light(node);
            }
            break;
        case SceneOp::Fog:
            if (node.enabled) {
                out = evaluator.fog(node);
            }
            break;
        case SceneOp::Card:
            if (node.enabled && node.pictures[0] >= 0) {
                out = evaluator.card(node, recipe.cardAspect);
            }
            break;
        case SceneOp::Simulation:
            if (node.enabled && node.simulation) {
                out = evaluator.simulation(node);
                usesFiles = usesFiles || !node.simulation->looks.empty();
            }
            break;
        case SceneOp::Transform:
            if (const Scene3D* main = input(0)) {
                out = *main;
                if (node.enabled) {
                    out.transformRoots(transformFromValues(node.values));
                }
            }
            places = node.enabled;
            break;
        case SceneOp::Merge: {
            const Scene3D* main = input(0);
            const Scene3D* second = input(1);
            places = node.enabled && second;
            if (places) {
                out = evaluator.merge(node, main, second);
                firstPlaced = main ? static_cast<std::int32_t>(main->nodeCount()) : 0;
            } else if (main) {
                out = *main;
            }
            break;
        }
        case SceneOp::MeshManager:
        case SceneOp::LightManager:
        case SceneOp::CameraManager:
            // Resolved by the graph compiler into generator rows
            // (SceneManagers.h); a manager row itself is empty.
            break;
        }
        const std::int32_t placed = static_cast<std::int32_t>(out.nodeCount()) - firstPlaced;
        if (places && placed > 0 && node.graphNode >= 0) { // -1: a row the graph compiler added
            out.placements.push_back({static_cast<std::int32_t>(row), firstPlaced, placed, Mat4::identity()});
        }
    }
    for (const SceneRecipe::Moment& lock : recipe.locks) {
        SceneEvaluation there;
        if (lock.recipe) {
            there = evaluateRecipe(*lock.recipe, assets, importOptions);
            usesFiles = usesFiles || there.assetVersion != 0;
            evaluator.include(there);
        }
        evaluation.locks.push_back({lock.frame, std::move(there.scene)});
    }
    evaluation.assetVersion = usesFiles ? evaluator.assetVersion() : 0;
    Scene3D scene = results.empty() ? Scene3D() : std::move(results.back());
    // Render 3D overscan (lens distortion): the active camera sees that much
    // more; its gate grows by the factor, the focal length stays, so the
    // centre of the picture is unchanged (SceneRecipe::overscan).
    if (recipe.overscan > 1.0F && scene.activeCamera >= 0) {
        const std::int32_t payload = scene.payload[static_cast<std::size_t>(scene.activeCamera)];
        if (payload >= 0 && static_cast<std::size_t>(payload) < scene.cameras.size()) {
            CameraOptics& optics = scene.cameras[static_cast<std::size_t>(payload)];
            optics.filmbackWidthMm *= recipe.overscan;
            optics.filmbackHeightMm *= recipe.overscan;
        }
    }
    // Pictures of files behind those of the graph.
    const auto graphPictures = static_cast<std::int32_t>(recipe.pictures.size());
    if (!scene.files.empty()) {
        scene.changeMaterials([graphPictures](SurfaceMaterial& material) {
            for (std::int32_t& texture : material.textures) {
                texture = rowOfFile(texture) >= 0 ? graphPictures + rowOfFile(texture) : texture;
            }
        });
    }
    evaluation.scene = std::make_shared<const Scene3D>(std::move(scene));
    return evaluation;
}

namespace {

std::shared_ptr<const Scene3D> withCardsOf(const Scene3D& like, const std::shared_ptr<const Scene3D>& scene) {
    if (!scene || scene->cards.empty() || scene->cards.size() != like.cards.size()) {
        return scene;
    }
    auto fitted = std::make_shared<Scene3D>(*scene);
    for (std::size_t card = 0; card < like.cards.size(); ++card) {
        fitted->cards[card].aspect = like.cards[card].aspect;
    }
    return fitted;
}

} // namespace

void fitCards(const std::vector<float>& aspects, SceneEvaluation* evaluation) {
    if (evaluation->scene->cards.empty() || aspects.empty()) {
        return;
    }
    auto fitted = std::make_shared<Scene3D>(*evaluation->scene);
    for (SceneCard& card : fitted->cards) {
        const std::int32_t picture = card.material.texture(TextureSlot::BaseColor);
        if (picture >= 0 && static_cast<std::size_t>(picture) < aspects.size() &&
            aspects[static_cast<std::size_t>(picture)] > 0.0F) {
            card.aspect = aspects[static_cast<std::size_t>(picture)];
        }
    }
    evaluation->scene = std::move(fitted);
    for (SceneEvaluation::Lock& lock : evaluation->locks) {
        lock.scene = withCardsOf(*evaluation->scene, lock.scene);
    }
}

void fitCards(const Scene3D& like, SceneEvaluation* evaluation) {
    evaluation->scene = withCardsOf(like, evaluation->scene);
}
