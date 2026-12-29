#pragma once

#include "Camera3D.h"
#include "MeshData.h"
#include "SceneSurface.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Solid: a group whose meshes enclose one thing together, such as the front, the bevel
// and the sides of a letter.
enum class SceneNodeKind : std::uint8_t { Group = 0, Mesh = 1, Camera = 2, Light = 3, Card = 4, Simulation = 5, Solid = 6 };

struct SimulationRecipe;

// What a Simulation Subnet puts into a scene: its particles, its volume, its rigid
// bodies, its liquid. The numbers are made when the scene is drawn: of the bodies on the
// CPU (SceneMoments::bodies), of the others on the GPU (RenderCore/Simulation).
struct SceneSimulation {
    std::shared_ptr<const SimulationRecipe> recipe;
    bool particles = false;
    bool volume = false;
    bool rigid = false;
    bool liquid = false;
    bool deformable = false;
    // What the bodies wear, by object (SimulationMoment::Rigid) and part of it; the last
    // one where they broke.
    std::vector<std::vector<SurfaceMaterial>> looks;
    SurfaceMaterial water; // of its liquid
};

// A 2D picture placed in space (Convert to 3D): a plane in its node's XY
// plane, centred at the origin, facing +Z, 1 m high and `aspect` metres
// wide (width / height of the picture, so it is never distorted), UVs over
// the whole picture (top row at +Y). The picture is the base colour of its
// material. A depth map moves the points of the subdivided plane along +Z.
struct SceneCard {
    enum class DepthMap : std::uint8_t {
        Relative = 0, // bright = near (depth estimation): +strength where it is 1
        Distance = 1  // metres from the camera (depth.Z): -strength per metre
    };
    SurfaceMaterial material;
    float aspect = 16.0F / 9.0F;
    int columns = 1;
    int rows = 1;
    std::int32_t depthTexture = -1;
    DepthMap depthMap = DepthMap::Relative;
    float displacement = 0.0F;

    bool isDisplaced() const noexcept { return depthTexture >= 0 && displacement != 0.0F; }
    bool operator==(const SceneCard& o) const {
        return material == o.material && aspect == o.aspect && columns == o.columns && rows == o.rows &&
               depthTexture == o.depthTexture && depthMap == o.depthMap && displacement == o.displacement;
    }
};

// A camera that projects a picture (SurfaceProjection): in world space, on its
// own; what moves the surface does not move it.
struct SceneProjector {
    Mat4 world;
    CameraOptics optics;
    float aspect = 16.0F / 9.0F;
};

// A picture an imported material names.
struct SceneFile {
    std::string path;  // UTF-8; empty: white
    std::string alpha; // another one whose brightness is the opacity
    // The file itself where it is part of another one (.usdz, embedded in an FBX).
    std::shared_ptr<const std::vector<unsigned char>> bytes;
    int channel = -1;    // the one that counts, spread to all; -1 = as it is
    bool data = false;   // numbers, not colours
    bool normals = false; // directions in tangent space
    float relief = 0.0F;  // these are heights this strong if the picture is grey
    std::uint64_t version = 0; // of what the files hold (SceneAssetCache)

    bool operator==(const SceneFile& o) const {
        return version == o.version && path == o.path && alpha == o.alpha && bytes == o.bytes && channel == o.channel && data == o.data &&
               normals == o.normals && relief == o.relief;
    }
};

// The nodes a row of a SceneRecipe places with its transform block: what a
// generator made, the whole input of a Transform 3D, the second one of a Merge 3D.
// They lie together: scenes are only ever put one behind the other.
struct ScenePlacement {
    std::int32_t row = -1; // of the recipe
    std::int32_t first = 0;
    std::int32_t count = 0;
    Mat4 parent; // the space the transform is in, in the world

    bool holds(std::int32_t node) const noexcept { return node >= first && node < first + count; }
};

// The air of a scene. Vertical: thick on its ground, thinner above it by e every `falloff`
// metres, or as `up` says (Knots densities, evenly from the ground to `falloff` above it).
// Horizontal: by `out`, evenly over `distance` level metres from the camera, the same beyond.
struct SceneFog {
    static constexpr int Knots = 32;
    std::array<float, 3> color{1.0F, 1.0F, 1.0F};
    float density = 0.001F; // where nothing thins it, 1 / m
    float ground = 0.0F;
    float falloff = 100.0F;
    float anisotropy = 0.6F;
    float start = 0.0F; // metres from the camera
    float opacity = 1.0F;
    int chunks = 16; // of a way, each lit on its own (rasteriser; paths take one a sample)
    bool vertical = true;
    float distance = 1000.0F;
    std::vector<float> up;  // empty: exponential
    std::vector<float> out; // empty: not horizontal
};

// A 3D scene as data-oriented tables (structure of arrays).
//
// Nodes are rows of parallel arrays, stored in topological order: a parent
// always comes before its children (parent[i] < i), so world matrices are
// one linear pass over the arrays (evaluateWorld), without recursion,
// pointers or per-node allocations. `payload` indexes the table of the
// node's kind (meshes / cameras / lights / cards / simulations); Group nodes have -1.
//
// Heavy data (vertices) lives in shared immutable MeshData; copying or
// merging a scene copies only these small tables and pointers.
struct Scene3D {
    // --- node table (one row per node) -----------------------------------
    std::vector<std::int32_t> parent;   // -1 = root
    std::vector<SceneNodeKind> kind;
    std::vector<std::int32_t> payload;  // row in meshes / cameras / lights, or -1
    std::vector<Mat4> local;            // local matrix (internal convention)
    std::vector<std::string> name;      // cold data, unique after makeNamesUnique()

    // Who places what, for the gizmos. Of those that hold a node the inner comes first.
    std::vector<ScenePlacement> placements;

    // --- payload tables --------------------------------------------------
    std::vector<MeshHandle> meshes;               // per mesh node
    std::vector<SurfaceMaterial> materials;       // parallel to meshes
    // Parallel to meshes: a material for each of MeshData::subMeshes; empty: that above
    // for all of them.
    std::vector<std::vector<SurfaceMaterial>> parts;
    std::vector<CameraOptics> cameras;            // per camera node
    std::vector<SceneLight> lights;               // per light node
    std::vector<SceneCard> cards;                 // per card node
    std::vector<SceneSimulation> simulations;     // per simulation node
    std::vector<SceneProjector> projectors;       // SurfaceProjection::projector
    std::vector<SceneFile> files;                 // pictures of imported materials

    std::optional<SceneFog> fog; // merged: that of the first scene that has one

    // Node row of the camera that renders the scene; -1 = none.
    std::int32_t activeCamera = -1;

    std::size_t nodeCount() const noexcept { return parent.size(); }
    bool isEmpty() const noexcept { return parent.empty(); }

    // Appends a node below `parentNode` (-1 = root); returns its row.
    // `parentNode` must be an existing row (topological order holds by
    // construction).
    std::int32_t addGroup(std::string nodeName, const Mat4& localMatrix, std::int32_t parentNode = -1);
    std::int32_t addSolid(std::string nodeName, const Mat4& localMatrix, std::int32_t parentNode = -1);
    std::int32_t addMesh(std::string nodeName, MeshHandle mesh, const SurfaceMaterial& material,
                         const Mat4& localMatrix, std::int32_t parentNode = -1);
    std::int32_t addCamera(std::string nodeName, const CameraOptics& optics,
                           const Mat4& localMatrix, std::int32_t parentNode = -1);
    std::int32_t addCard(std::string nodeName, const SceneCard& card, const Mat4& localMatrix,
                         std::int32_t parentNode = -1);
    std::int32_t addSimulation(std::string nodeName, SceneSimulation simulation, const Mat4& localMatrix,
                               std::int32_t parentNode = -1);
    std::int32_t addLight(std::string nodeName, const SceneLight& light,
                          const Mat4& localMatrix, std::int32_t parentNode = -1);

    // The texture index of `file`; the same one twice is one.
    std::int32_t addFile(SceneFile file);
    // `scene`'s files are among these from `first` on: its materials name them so.
    void moveFiles(std::int32_t first);
    // Calls `change` with every material.
    template <typename Change>
    void changeMaterials(Change change) {
        for (SurfaceMaterial& material : materials) change(material);
        for (std::vector<SurfaceMaterial>& part : parts) {
            for (SurfaceMaterial& material : part) change(material);
        }
        for (SceneCard& card : cards) change(card.material);
        for (SceneSimulation& simulation : simulations) {
            for (std::vector<SurfaceMaterial>& look : simulation.looks) {
                for (SurfaceMaterial& material : look) change(material);
            }
        }
    }

    // Row of the node called `nodeName`, or -1.
    std::int32_t find(const std::string& nodeName) const;
    // `base`, or `base_1`, `base_2` ... : a name not used in the scene yet.
    std::string uniqueName(const std::string& base) const;
    // Renames later duplicates to `name_1`, `name_2` ... in one O(n) pass.
    // The add functions do not check names (imports add thousands of
    // nodes); builders call this once when they are done.
    void makeNamesUnique();
    // Multiplies `matrix` onto the local matrix of every root node: the
    // whole scene moves (Transform3D, Merge3D offsets, import conversion).
    void transformRoots(const Mat4& matrix);

    // Tables consistent (equal lengths, topological order, payload rows in
    // range, active camera a camera node). False with a reason.
    bool validate(std::string* error) const;

    // Triangles over all mesh nodes (statistics, tests).
    std::size_t triangleCount() const;
};

// Everything of a scene that has triangles, in the order of its nodes.
struct ScenePart {
    MeshHandle mesh;
    Mat4 world;
    const SurfaceMaterial* materials = nullptr; // of the scene: one, or one for each of `mesh`'s subMeshes
    std::size_t materialCount = 1;
    const SceneCard* card = nullptr; // null: a mesh
    std::int32_t body = 0;           // the node of the thing it belongs to: its own, or that of a Solid
};
std::vector<ScenePart> scenePartsOf(const Scene3D& scene);

// World matrices of all nodes in one pass (parents first): world[i] =
// world[parent[i]] * local[i].
std::vector<Mat4> evaluateWorld(const Scene3D& scene);
void evaluateWorld(const Scene3D& scene, std::vector<Mat4>* world);
