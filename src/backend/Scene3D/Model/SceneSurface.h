#pragma once

#include <array>
#include <cstdint>

// What a surface of the scene looks like and how light reaches it: plain
// data shared by the scene tables, the evaluator and the GPU blocks.

enum class SurfaceShading : std::uint8_t {
    Pbr = 0,          // Cook-Torrance (GGX, height-correlated Smith, Schlick)
    Unlit = 1,        // base colour plus emission as they are
    ShadowCatcher = 2 // black where lights are blocked, else transparent
};
enum class SurfaceAlpha : std::uint8_t {
    Opaque = 0, // alpha is ignored
    Cutout = 1, // there or not: alpha against SurfaceMaterial::alphaThreshold
    Blend = 2   // see-through, sorted per pixel
};
enum class CullingMode : std::uint8_t { Backface = 0, Frontface = 1, DoubleSided = 2 };

// The pictures a surface reads. Metallic reads the blue, roughness the green
// channel (the glTF packing: one picture can feed both; a grey picture has the
// same value in all of them).
enum class TextureSlot : std::uint8_t { BaseColor = 0, Metallic = 1, Roughness = 2, Normal = 3, Emission = 4 };
inline constexpr std::size_t TextureSlotCount = 5;

// Until a scene is complete the pictures of imported materials are named by their row in
// Scene3D::files; evaluateRecipe() lines them up behind those of the graph.
constexpr std::int32_t fileTexture(std::int32_t row) { return -2 - row; }
constexpr std::int32_t rowOfFile(std::int32_t texture) { return -2 - texture; } // < 0: none

// A picture projected onto a surface by a camera (camera projection): the
// base colour is read where the projector sees the point.
struct SurfaceProjection {
    std::int32_t projector = -1; // row of Scene3D::projectors, -1 = the uvs
    bool frontOnly = false;      // not on faces turned away from the projector
    bool occlusion = false;      // not on what the projector cannot see
    // The picture sticks to the surface where it was at `lockFrame` (what a
    // bake into the uvs gives), however the object moves afterwards.
    bool locked = false;
    std::int64_t lockFrame = 0;

    bool operator==(const SurfaceProjection& o) const {
        return projector == o.projector && frontOnly == o.frontOnly && occlusion == o.occlusion &&
               locked == o.locked && lockFrame == o.lockFrame;
    }
};

// Water, its surface and what is below as one: a closed body that light goes through.
struct SurfaceWater {
    float depth = 0.0F;   // after so many metres in it white light has the base colour; 0: no water
    float scatter = 0.0F; // 1 / m: light that turns in it, the blue and green of a deep sea (paths alone)
    float foam = 0.0F;    // how much the uv.x of the mesh turns it white, and fills what is below with bubbles
    float ripples = 0.0F; // waves too small for the mesh, whose uv.y says how coarse it is; and foam as lace
    float seconds = 0.0F; // how far the ripples are

    bool operator==(const SurfaceWater& o) const { return depth == o.depth && scatter == o.scatter && foam == o.foam && ripples == o.ripples && seconds == o.seconds; }
};
// Rock too small for the mesh and its pictures.
struct SurfaceRock {
    float strength = 0.0F;
    float size = 10.0F; // metres of its largest forms

    bool operator==(const SurfaceRock& o) const { return strength == o.strength && size == o.size; }
};

// Surface of a mesh or card: linear (scene-referred) values in the working
// space, emission unclamped (emitters > 1 stay > 1 in the render).
struct SurfaceMaterial {
    std::array<float, 3> baseColor{0.8F, 0.8F, 0.8F};
    std::array<float, 3> emission{0.0F, 0.0F, 0.0F};
    float metallic = 0.0F;
    float roughness = 0.5F;
    float normalStrength = 1.0F;
    float opacity = 1.0F;
    float alphaThreshold = 0.5F;
    // How much of the light that enters goes on through the body (glass), and how it
    // bends there. Only paths do (Render3DOptions::Engine::Paths), but for water.
    float transmission = 0.0F;
    float ior = 1.5F;
    SurfaceWater water;
    SurfaceRock rock;
    SurfaceShading shading = SurfaceShading::Pbr;
    SurfaceAlpha alpha = SurfaceAlpha::Opaque;
    CullingMode culling = CullingMode::DoubleSided;
    bool castsShadows = true;
    // Pictures of the scene (SceneEvaluation: rows of the request's list),
    // by TextureSlot; -1 = none, below: a file (fileTexture()). They multiply the
    // values above.
    std::array<std::int32_t, TextureSlotCount> textures{-1, -1, -1, -1, -1};
    SurfaceProjection projection;

    std::int32_t texture(TextureSlot slot) const noexcept { return textures[static_cast<std::size_t>(slot)]; }
    std::int32_t& texture(TextureSlot slot) noexcept { return textures[static_cast<std::size_t>(slot)]; }

    bool operator==(const SurfaceMaterial& o) const {
        return baseColor == o.baseColor && emission == o.emission && metallic == o.metallic &&
               roughness == o.roughness && normalStrength == o.normalStrength && opacity == o.opacity &&
               alphaThreshold == o.alphaThreshold && transmission == o.transmission && ior == o.ior && water == o.water && rock == o.rock && shading == o.shading && alpha == o.alpha &&
               culling == o.culling && castsShadows == o.castsShadows && textures == o.textures &&
               projection == o.projection;
    }
};

enum class LightKind : std::uint8_t {
    Directional = 0, // parallel, along the node's -Z
    Point = 1,       // from the node's origin
    Spot = 2,        // a cone along the node's -Z
    Environment = 3, // a lat-long picture around the scene (image based light)
    Area = 4         // a rectangle that shines along the node's -Z
};
inline constexpr int LightKindCount = 5;
enum class ShadowFilter : std::uint8_t {
    Hard = 0,
    Pcf = 1,  // even softness
    Pcss = 2  // softer with the distance from what casts the shadow
};

struct LightShadow {
    bool enabled = false;
    ShadowFilter filter = ShadowFilter::Pcss;
    int resolution = 2048;  // texels per edge, 1024 .. 4096
    float bias = 1.5F;      // shadow map texels along the surface normal
    float softness = 0.05F; // radius of the light: metres; Directional: tangent of its half angle

    bool operator==(const LightShadow& o) const {
        return enabled == o.enabled && filter == o.filter && resolution == o.resolution && bias == o.bias &&
               softness == o.softness;
    }
};

// Intensity 1 lights a white diffuse surface that faces it with 1: a
// directional light anywhere, point and spot at a distance of 1 m (inverse
// square), an area as a point far before its middle, an environment as its picture says.
struct SceneLight {
    LightKind kind = LightKind::Directional;
    std::array<float, 3> color{1.0F, 1.0F, 1.0F};
    float intensity = 1.0F;
    float coneAngle = 45.0F; // Spot: full angle, degrees
    float penumbra = 5.0F;   // Spot: degrees inside the edge over which it fades
    float width = 1.0F;      // Area: metres along the node's X and Y
    float height = 1.0F;
    LightShadow shadow;
    std::int32_t texture = -1; // Environment: its picture

    bool operator==(const SceneLight& o) const {
        return kind == o.kind && color == o.color && intensity == o.intensity && coneAngle == o.coneAngle &&
               penumbra == o.penumbra && width == o.width && height == o.height && shadow == o.shadow && texture == o.texture;
    }
};
