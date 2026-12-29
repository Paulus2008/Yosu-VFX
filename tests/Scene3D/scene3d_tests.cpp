// The 3D path without a GPU: math, camera projection, scene tables, Merge3D,
// import normalisation, OBJ, the asset cache, the graph -> recipe compile,
// the recipe evaluator, the GPU blocks and the render cache.

#include "Support/TestCheck.h"

#include "backend/Effects/Warp/WarpProgram.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Graph/SceneManagers.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Import/CoordinateConvention.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Import/SceneImporter.h"
#include "backend/Scene3D/Math/Inertia.h"
#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/Camera3D.h"
#include "backend/Scene3D/Model/Merge3D.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/Gizmo.h"
#include "backend/Scene3D/Render/OrbitCamera.h"
#include "backend/Scene3D/Render/Render3DCache.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Scene3D/Render/ViewportOverlay.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

using fxtest::check;
using fxtest::require;

namespace {

bool near(float a, float b, float tolerance = 1e-4F) { return std::fabs(a - b) <= tolerance; }
bool near(const Vec3& a, const Vec3& b, float tolerance = 1e-4F) {
    return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
}
QString text(const Vec3& v) { return QStringLiteral("(%1, %2, %3)").arg(v.x).arg(v.y).arg(v.z); }

std::filesystem::path asset(const char* name) {
    return std::filesystem::path(FX_TEST_ASSET_DIR) / "Scene3D" / name;
}

void testMatrices() {
    const Mat4 t = translation({1, 2, 3});
    check(near(transformPoint(t, {0, 0, 0}), {1, 2, 3}), "translation moves points");
    check(near(transformVector(t, {1, 0, 0}), {1, 0, 0}), "translation leaves vectors");

    // Right-handed rotations: +90 deg about Y takes +X to -Z, about Z +X to +Y.
    check(near(transformPoint(axisRotation(1, 90), {1, 0, 0}), {0, 0, -1}), "Y rotation is right-handed");
    check(near(transformPoint(axisRotation(2, 90), {1, 0, 0}), {0, 1, 0}), "Z rotation is right-handed");
    // XYZ = X first: R = Rz * Ry * Rx.
    const Mat4 xyz = eulerRotation({90, 90, 0}, RotationOrder::XYZ);
    check(nearlyEqual(xyz, axisRotation(1, 90) * axisRotation(0, 90), 1e-5F), "XYZ order applies X first");
    const Mat4 zyx = eulerRotation({90, 90, 0}, RotationOrder::ZYX);
    check(nearlyEqual(zyx, axisRotation(0, 90) * axisRotation(1, 90), 1e-5F), "ZYX order applies Z first");

    // TRS with pivot: rotating about (1, 0, 0) keeps the pivot in place.
    const Mat4 trs = composeTrs({0, 0, 0}, {0, 0, 90}, {1, 1, 1}, RotationOrder::XYZ, {1, 0, 0});
    check(near(transformPoint(trs, {1, 0, 0}), {1, 0, 0}), "pivot stays fixed");
    check(near(transformPoint(trs, {2, 0, 0}), {1, 1, 0}), "rotation about the pivot");

    const Mat4 m = composeTrs({3, -2, 5}, {10, 20, 30}, {2, 3, 4}, RotationOrder::YZX);
    Mat4 inverse;
    require(invert(m, &inverse), "TRS matrices are invertible");
    check(nearlyEqual(m * inverse, Mat4::identity(), 1e-5F), "inverse * matrix = identity");
    check(!invert(scaling({1, 0, 1}), &inverse), "singular matrices are reported");
    check(near(determinant3(scaling({-1, 1, 1})), -1.0F), "mirroring has a negative determinant");

    // Normal matrix: normals stay perpendicular under non-uniform scale.
    const Mat4 squash = scaling({4, 1, 1});
    const Vec3 tangent = transformVector(squash, normalized({1, 1, 0}));
    const Vec3 normal = transformVector(normalMatrix(squash), normalized({1, -1, 0}));
    check(near(dot(tangent, normal), 0.0F), "normal matrix keeps normals perpendicular");

    const Mat4 look = lookAtWorld({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
    check(near(transformVector(look, {0, 0, -1}), {0, 0, -1}), "look-at: -Z looks at the target");
    check(near(transformPoint(look, {0, 0, 0}), {0, 0, 5}), "look-at: origin at the eye");
}

void testCamera() {
    CameraOptics optics; // 35 mm on 36 x 24 mm, horizontal fit
    const float expectedFov = 2.0F * std::atan(18.0F / 35.0F) * 180.0F / 3.14159265F;
    check(near(horizontalFieldOfView(optics, 1920, 1080), expectedFov, 1e-3F), "horizontal FOV from focal length");

    // Horizontal fit: the gate width fills the image width; height follows the image.
    FrustumSlope slope = frustumSlope(optics, 1920, 1080);
    check(near(slope.right, 18.0F / 35.0F) && near(slope.top, slope.right * 1080.0F / 1920.0F), "horizontal fit");
    optics.fit = FilmFit::Vertical;
    slope = frustumSlope(optics, 1920, 1080);
    check(near(slope.top, 12.0F / 35.0F), "vertical fit: gate height fills the image height");
    optics.fit = FilmFit::Fill; // 16:9 image is wider than 3:2: width fills, height is cropped
    slope = frustumSlope(optics, 1920, 1080);
    check(near(slope.right, 18.0F / 35.0F), "fill covers the image");
    optics.fit = FilmFit::Overscan; // the whole gate visible: height fits, bars left/right
    slope = frustumSlope(optics, 1920, 1080);
    check(near(slope.top, 12.0F / 35.0F), "overscan shows the whole gate");
    optics.fit = FilmFit::Horizontal;
    optics.pixelAspect = 2.0F; // anamorphic: twice the horizontal coverage per pixel
    const FrustumSlope squeezed = frustumSlope(optics, 1920, 1080);
    check(near(squeezed.top, squeezed.right * 1080.0F / (1920.0F * 2.0F)), "pixel aspect widens pixels");
    optics.pixelAspect = 1.0F;

    // Reversed Z: near plane at depth 1, far plane at 0, Vulkan y down.
    optics.nearClip = 0.5F;
    optics.farClip = 100.0F;
    const Mat4 projection = projectionMatrix(optics, 1000, 1000);
    float w = 0.0F;
    const Vec3 atNear = projectPoint(projection, {0, 0, -0.5F}, &w);
    check(near(atNear.z, 1.0F) && w > 0.0F, "near plane maps to depth 1");
    const Vec3 atFar = projectPoint(projection, {0, 0, -100.0F});
    check(near(atFar.z, 0.0F), "far plane maps to depth 0");
    const Vec3 above = projectPoint(projection, {0, 1, -10});
    check(above.y < 0.0F, "up in the world is up on screen (Vulkan y down)");
    const Vec3 mid = projectPoint(projection, {0, 0, -10});
    check(near(linearDepth(optics, mid.z), 10.0F, 1e-3F), "linear depth inverts the projection");

    const CameraOptics broken = CameraOptics{-1, 0, 0, 0, 5, 1, FilmFit::Horizontal}.sanitized();
    check(broken.focalLengthMm > 0 && broken.filmbackWidthMm > 0 && broken.pixelAspect > 0 &&
              broken.farClip > broken.nearClip && broken.nearClip > 0,
          "sanitized() repairs invalid optics");

    const Mat4 cameraWorld = translation({0, 0, 5});
    check(near(transformPoint(viewMatrix(cameraWorld), {0, 0, 0}), {0, 0, -5}), "view matrix = inverse world");
}

void testMeshes() {
    const MeshHandle cube = MeshPrimitives::cube();
    std::string error;
    check(cube->validate(&error), QString::fromStdString("cube is valid: " + error));
    check(cube->triangleCount() == 12 && cube->hasNormals() && cube->hasUvs(), "cube: 12 triangles with normals/uv");
    check(near(cube->boundsMin, {-0.5F, -0.5F, -0.5F}) && near(cube->boundsMax, {0.5F, 0.5F, 0.5F}), "cube is 1 m");
    check(cube->contentHash != 0 && cube->contentHash != MeshPrimitives::plane()->contentHash, "content hashes differ");
    check(MeshPrimitives::cube()->contentHash == cube->contentHash, "equal meshes hash equal");
    // Outward winding: the face normal from the winding points away from the centre.
    for (std::size_t t = 0; t < cube->triangleCount(); ++t) {
        const auto p = [&](std::size_t corner) {
            const std::uint32_t i = cube->indices[t * 3 + corner];
            return Vec3{cube->positions[i * 3], cube->positions[i * 3 + 1], cube->positions[i * 3 + 2]};
        };
        const Vec3 faceNormal = cross(p(1) - p(0), p(2) - p(0));
        const Vec3 centre = (p(0) + p(1) + p(2)) * (1.0F / 3.0F);
        if (dot(faceNormal, centre) <= 0.0F) {
            check(false, QStringLiteral("cube triangle %1 is not counter-clockwise from outside").arg(t));
            break;
        }
    }
    const MeshHandle sphere = MeshPrimitives::sphere(16, 8);
    check(sphere->validate(&error) && near(sphere->boundsMax.y, 0.5F), "sphere radius 0.5");

    // Mirroring flips the winding so faces stay front-facing.
    MeshData mirrored = *cube;
    mirrored.transform(scaling({-1, 1, 1}));
    check(mirrored.indices[1] == cube->indices[2] && mirrored.indices[2] == cube->indices[1],
          "mirror transform flips the winding");

    MeshData bad;
    bad.positions = {0, 0, 0};
    bad.indices = {0, 1, 2};
    check(!bad.validate(&error), "out-of-range indices are rejected");
}

void testSceneTables() {
    Scene3D scene;
    const auto root = scene.addGroup("rig", translation({10, 0, 0}));
    const auto arm = scene.addGroup("arm", axisRotation(1, 90), root);
    const auto box = scene.addMesh("box", MeshPrimitives::cube(), {}, translation({1, 0, 0}), arm);
    const auto camera = scene.addCamera("cam", {}, translation({0, 0, 5}));
    std::string error;
    require(scene.validate(&error), QString::fromStdString("scene is valid: " + error));
    check(scene.activeCamera == camera, "the first camera becomes active");
    const std::vector<Mat4> world = evaluateWorld(scene);
    // box at (1,0,0) in arm, arm rotated +90 about Y -> (0,0,-1), then +10 in X.
    check(near(transformPoint(world[static_cast<std::size_t>(box)], {0, 0, 0}), {10, 0, -1}),
          "world matrices chain parent before child: " +
              text(transformPoint(world[static_cast<std::size_t>(box)], {0, 0, 0})));
    check(scene.triangleCount() == 12, "triangle count");

    scene.addGroup("arm", Mat4::identity());
    scene.addGroup("arm", Mat4::identity());
    scene.makeNamesUnique();
    check(scene.find("arm") == arm && scene.find("arm_1") >= 0 && scene.find("arm_2") >= 0,
          "duplicate names get _1, _2 suffixes");

    Scene3D cyclic = scene;
    cyclic.parent[static_cast<std::size_t>(root)] = box; // a child before its parent
    check(!cyclic.validate(&error), "parents must come before children");
}

void testMerge() {
    Scene3D a;
    a.addMesh("shape", MeshPrimitives::cube(), {}, Mat4::identity());
    a.addCamera("cam", {}, translation({0, 0, 5}));
    Scene3D b;
    b.addMesh("shape", MeshPrimitives::sphere(), {}, Mat4::identity());
    CameraOptics tele;
    tele.focalLengthMm = 85.0F;
    b.addCamera("cam", tele, translation({0, 0, 9}));

    std::vector<std::string> renamed;
    Scene3D merged = mergeScenes({{&a, Mat4::identity(), {}}, {&b, translation({5, 0, 0}), {}}}, {}, &renamed);
    std::string error;
    require(merged.validate(&error), QString::fromStdString("merge result is valid: " + error));
    check(merged.nodeCount() == 4 && merged.meshes.size() == 2 && merged.cameras.size() == 2, "merge concatenates");
    check(merged.find("shape") >= 0 && merged.find("shape_1") >= 0 && merged.find("cam_1") >= 0,
          "name conflicts are resolved");
    check(renamed.size() == 4 && renamed[2] == "shape_1", "the final name of every node is reported");
    check(merged.meshes[1].get() == b.meshes[0].get(), "meshes are shared, not copied");
    const std::vector<Mat4> world = evaluateWorld(merged);
    check(near(transformPoint(world[static_cast<std::size_t>(merged.find("shape_1"))], {0, 0, 0}), {5, 0, 0}),
          "input offsets move the input's roots");
    check(merged.activeCamera == merged.find("cam"), "default: camera of the first input");

    Scene3D second = mergeScenes({{&a, Mat4::identity(), {}}, {&b, Mat4::identity(), {}}},
                                 {CameraSelection::Mode::Input, 1, {}});
    check(second.cameras[static_cast<std::size_t>(second.payload[static_cast<std::size_t>(second.activeCamera)])]
                  .focalLengthMm == 85.0F,
          "camera of the second input");
    Scene3D named = mergeScenes({{&a, Mat4::identity(), {}}, {&b, Mat4::identity(), {}}},
                                {CameraSelection::Mode::ByName, 0, "cam_1"});
    check(named.activeCamera == named.find("cam_1"), "camera by its (renamed) name");

    Scene3D grouped = mergeScenes({{&a, Mat4::identity(), "A"}, {&b, translation({0, 2, 0}), "B"}});
    const auto groupB = grouped.find("B");
    check(groupB >= 0 && grouped.parent[static_cast<std::size_t>(grouped.find("shape_1"))] == groupB,
          "group names put each input under its own node");

    Scene3D empty = mergeScenes({});
    check(empty.isEmpty() && empty.activeCamera == -1, "merging nothing yields an empty scene");
}

void testConventions() {
    // Z up -> Y up: up (+Z) becomes +Y, the front (-Y in Z-up tools) becomes +Z.
    CoordinateConvention zUp;
    zUp.up = UpAxis::Z;
    const Mat4 c = conversionToInternal(zUp);
    check(near(transformPoint(c, {0, 0, 1}), {0, 1, 0}), "Z up: +Z becomes +Y");
    check(near(transformPoint(c, {0, -1, 0}), {0, 0, 1}), "Z up: -Y becomes +Z");
    check(near(determinant3(c), 1.0F), "Z up conversion is a rotation (keeps handedness)");

    CoordinateConvention cm;
    cm.metersPerUnit = 0.01;
    check(near(transformPoint(conversionToInternal(cm), {100, 0, 0}), {1, 0, 0}), "centimetres scale to metres");
    CoordinateConvention left;
    left.handedness = Handedness::Left;
    check(determinant3(conversionToInternal(left)) < 0.0F, "left-handed input is mirrored");

    // normalizeScene: the world positions follow the conversion, the hierarchy stays.
    Scene3D scene;
    const auto group = scene.addGroup("g", translation({0, 0, 100}));
    const auto mesh = scene.addMesh("m", MeshPrimitives::cube(), {}, Mat4::identity(), group);
    CoordinateConvention zUpCm = zUp;
    zUpCm.metersPerUnit = 0.01;
    normalizeScene(scene, zUpCm);
    const std::vector<Mat4> world = evaluateWorld(scene);
    check(near(transformPoint(world[static_cast<std::size_t>(mesh)], {0, 0, 0}), {0, 1, 0}),
          "normalised hierarchy: 100 cm up becomes 1 m along +Y");
    check(near(scene.meshes[0]->boundsMax.y, 0.005F) || near(scene.meshes[0]->boundsMax.x, 0.005F),
          "mesh vertices are baked into metres");

    check(CoordinateConvention::upFromName(CoordinateConvention::upName(UpAxis::Z)) == UpAxis::Z &&
              CoordinateConvention::handednessFromName("left") == Handedness::Left,
          "convention names round-trip");
}

void testObj() {
    const SceneImporterRegistry& registry = SceneImporterRegistry::instance();
    check(registry.forPath("a.OBJ") != nullptr, "OBJ is registered (case-insensitive)");
    check(registry.forPath("a.usd") != nullptr && registry.forPath("a.fbx") != nullptr,
          "USD and FBX are registered (available or not)");
    check(registry.forPath("a.txt") == nullptr, "unknown extensions have no importer");

    SceneImportOptions options;
    options.assumed.up = UpAxis::Z;
    options.assumed.metersPerUnit = 0.01;
    SceneImportResult quad = registry.import(asset("quad_zup_cm.obj"), options);
    require(quad.ok(), QString::fromStdString("quad imports: " + quad.error));
    require(quad.scene.meshes.size() == 1, "quad: one mesh");
    const MeshData& mesh = *quad.scene.meshes[0];
    check(mesh.triangleCount() == 2 && mesh.vertexCount() == 4, "quad face: fan triangulation, shared corners");
    check(near(mesh.boundsMax.x, 1.0F) && near(mesh.boundsMin.z, -1.0F) && near(mesh.boundsMax.y, 0.0F),
          "Z-up centimetre quad lies in the XZ plane, 1 m wide");
    check(near(Vec3{mesh.normals[0], mesh.normals[1], mesh.normals[2]}, {0, 1, 0}), "the file's +Z normal is +Y");
    check(quad.scene.find("Floor") >= 0, "o names the node");

    SceneImportResult two = registry.import(asset("two_objects.obj"), {});
    require(two.ok(), QString::fromStdString("two_objects imports: " + two.error));
    check(two.scene.meshes.size() == 2 && two.scene.find("Box") >= 0 && two.scene.find("Box_1") >= 0,
          "two objects with one name become Box / Box_1");
    check(two.scene.meshes[0]->subMeshes.size() == 2 && two.scene.meshes[0]->subMeshes[1].material == "blue",
          "usemtl starts sub-meshes");
    check(two.scene.meshes[0]->hasNormals(), "missing normals are computed");
    check(!two.warnings.empty(), "unsupported records (l) are reported");

    SceneImportResult broken = registry.import(asset("broken.obj"), {});
    check(!broken.ok() && broken.error.find('3') != std::string::npos && broken.scene.isEmpty(),
          QString::fromStdString("bad indices fail with the line number: " + broken.error));
    SceneImportResult missing = registry.import(asset("does_not_exist.obj"), {});
    check(!missing.ok(), "missing files fail");
}


// OpenUSD: the file as the Explorer dialog hands it over (Unicode folder and
// name, UTF-8 like EffectInstance::text -> SceneEvaluator), hierarchy,
// mesh, "st" and camera, converted from Z-up centimetres.
void testUsd() {
    const SceneImporterRegistry& registry = SceneImporterRegistry::instance();
    const SceneImporter* usd = registry.forPath("a.usda");
    require(usd != nullptr, "USD importer registered");

    // The Mesh 3D file dialog offers every registered format.
    const EffectDefinition* meshNode = EffectCatalog::instance().find(QStringLiteral("scene3d.mesh"));
    require(meshNode != nullptr, "Mesh 3D node");
    QString filter;
    for (const EffectParameter& parameter : meshNode->parameters()) {
        if (parameter.id == QStringLiteral("file")) {
            filter = parameter.fileFilter;
        }
    }
    require(!filter.isEmpty(), "Mesh 3D's file parameter opens a file dialog");
    for (const auto& importer : registry.importers()) {
        for (const std::string& extension : importer->extensions()) {
            check(filter.contains(QStringLiteral("*.") + QString::fromStdString(extension)),
                  QStringLiteral("Mesh 3D file dialog lists *.%1").arg(QString::fromStdString(extension)));
        }
    }

    if (!usd->available()) {
        std::printf("scene3d_tests: OpenUSD not built in, USD import skipped\n");
        return;
    }
    QTemporaryDir dir;
    require(dir.isValid(), "temporary directory");
    const QString folder = QDir(dir.path()).filePath(QStringLiteral("Szene äöü 東京"));
    require(QDir().mkpath(folder), "Unicode folder");
    const QString copy = QDir(folder).filePath(QStringLiteral("Würfel ß.usda"));
    require(QFile::copy(QString::fromStdString(asset("hierarchy_zup_cm.usda").u8string()), copy), "copy asset");
    const std::filesystem::path path = std::filesystem::u8path(copy.toStdString());

    const SceneImportResult result = registry.import(path, {});
    require(result.ok(), QString::fromStdString("USD imports from a Unicode path: " + result.error));
    check(result.source.up == UpAxis::Z && near(static_cast<float>(result.source.metersPerUnit), 0.01F),
          "stage metadata: Z-up, centimetres");
    const std::int32_t quad = result.scene.find("Quad");
    const std::int32_t camera = result.scene.find("Cam");
    require(result.scene.find("Root") >= 0 && quad >= 0 && camera >= 0, "prims become named nodes");
    const std::vector<Mat4> world = evaluateWorld(result.scene);
    check(near(transformPoint(world[static_cast<std::size_t>(quad)], {0, 0, 0}), {0, 1, 0}),
          "the group's 100 cm along +Z become 1 m along +Y");
    const Vec3 eye = transformPoint(world[static_cast<std::size_t>(camera)], {0, 0, 0});
    check(near(eye.x, 0.0F) && near(eye.y, 1.0F) && near(std::fabs(eye.z), 5.0F),
          "camera 500 cm behind, 100 cm up: 5 m along the depth axis, 1 m up " + text(eye));
    require(result.scene.meshes.size() == 1, "one mesh");
    const MeshData& mesh = *result.scene.meshes[0];
    check(mesh.triangleCount() == 2 && mesh.vertexCount() == 4, "quad: two triangles, four corners");
    check(near(mesh.boundsMin.x, -1.0F) && near(mesh.boundsMax.x, 1.0F) && near(mesh.boundsMax.y, 0.0F) &&
              near(mesh.boundsMax.z - mesh.boundsMin.z, 2.0F),
          "200 cm quad baked into metres in the XZ plane");
    check(mesh.uvs.size() == 8, "the st primvar becomes UVs");
    check(mesh.hasNormals(), "normals are computed");

    // A path that does not exist (moved project): an error, no crash.
    check(!registry.import(std::filesystem::u8path(QDir(folder).filePath(QStringLiteral("fehlt.usda")).toStdString()),
                           {})
               .ok(),
          "a missing USD file fails cleanly");
}
void testAssetCache() {
    QTemporaryDir dir;
    require(dir.isValid(), "temporary directory");
    const QString path = dir.filePath(QStringLiteral("tri.obj"));
    const auto write = [&](const char* content) {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write temp OBJ");
        file.write(content);
    };
    write("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    SceneAssetCache cache;
    const SceneAsset first = cache.load(path.toStdString(), {});
    const SceneAsset again = cache.load(path.toStdString(), {});
    check(first.scene && first.scene == again.scene && cache.importCount() == 1, "second load is a cache hit");
    SceneImportOptions cm;
    cm.assumed.metersPerUnit = 0.01;
    const SceneAsset scaled = cache.load(path.toStdString(), cm);
    check(scaled.version != first.version && cache.importCount() == 2, "import options are part of the key");
    write("v 0 0 0\nv 2 0 0\nv 0 2 0\nv 2 2 0\nf 1 2 3\nf 2 4 3\n");
    const SceneAsset changed = cache.load(path.toStdString(), {});
    check(changed.version != first.version && changed.scene->triangleCount() == 2, "changed files re-import");
    check(cache.bytes() > 0 && cache.size() >= 2, "the cache accounts bytes");
    cache.clear();
    check(cache.size() == 0 && cache.bytes() == 0, "clear empties the cache");
}

SceneRecipeNode node(SceneOp op) {
    SceneRecipeNode result;
    result.op = op;
    result.values = defaultValues(sceneParameters(op));
    return result;
}

void testRecipeAndEvaluator() {
    SceneRecipe recipe;
    SceneRecipeNode cube = node(SceneOp::Mesh);
    cube.values[SceneValues::TranslateX] = 2.0F;
    const auto cubeRow = recipe.add(cube);
    SceneRecipeNode camera = node(SceneOp::Camera);
    camera.values[SceneValues::TranslateZ] = 6.0F;
    camera.values[SceneValues::FocalLength] = 50.0F;
    const auto cameraRow = recipe.add(camera);
    SceneRecipeNode merge = node(SceneOp::Merge);
    merge.inputs = {cubeRow, cameraRow};
    merge.values[SceneValues::MergeCamera] = 1.0F; // Second input
    const auto mergeRow = recipe.add(merge);
    SceneRecipeNode lift = node(SceneOp::Transform);
    lift.values[SceneValues::TranslateY] = 1.0F;
    lift.inputs = {mergeRow, -1};
    recipe.add(lift);
    recipe.finalize();
    std::string error;
    require(recipe.validate(&error), QString::fromStdString("recipe is valid: " + error));

    SceneRecipe same = recipe;
    same.finalize();
    check(same.hash == recipe.hash && recipe.hash != 0, "equal recipes hash equal");
    SceneRecipe moved = recipe;
    moved.nodes[0].values[SceneValues::TranslateX] = 2.5F;
    moved.finalize();
    check(moved.hash != recipe.hash, "a changed value changes the hash (time is in the values)");
    SceneRecipe rendered = recipe;
    rendered.render.precision = Render3DOptions::Precision::Float;
    rendered.render.useDefaultPrecision = false;
    rendered.finalize();
    check(rendered.hash != recipe.hash, "render options are part of the hash");

    SceneRecipe forward = recipe;
    forward.nodes[0].inputs = {3, -1};
    check(!forward.validate(&error), "inputs must refer to earlier rows");

    SceneAssetCache assets;
    const SceneEvaluation evaluation = evaluateRecipe(recipe, assets, {});
    require(evaluation.scene != nullptr, "evaluation always returns a scene");
    const Scene3D& scene = *evaluation.scene;
    require(scene.validate(&error), QString::fromStdString("evaluated scene is valid: " + error));
    check(scene.meshes.size() == 1 && scene.cameras.size() == 1, "mesh + camera");
    check(scene.activeCamera >= 0 && scene.cameras[0].focalLengthMm == 50.0F, "camera optics from the node");
    const std::vector<Mat4> world = evaluateWorld(scene);
    const auto meshNode = [&] {
        for (std::size_t i = 0; i < scene.nodeCount(); ++i) {
            if (scene.kind[i] == SceneNodeKind::Mesh) return i;
        }
        return std::size_t(0);
    }();
    check(near(transformPoint(world[meshNode], {0, 0, 0}), {2, 1, 0}),
          "transform moves the merged scene: " + text(transformPoint(world[meshNode], {0, 0, 0})));

    // Bypass: Transform passes its input on, generators yield nothing.
    SceneRecipe bypassed = recipe;
    bypassed.nodes[3].enabled = false;
    bypassed.nodes[0].enabled = false;
    bypassed.finalize();
    const SceneEvaluation bypassedScene = evaluateRecipe(bypassed, assets, {});
    check(bypassedScene.scene->meshes.empty() && bypassedScene.scene->cameras.size() == 1,
          "bypassed mesh yields nothing, bypassed transform passes through");

    // A mesh node with a file that does not exist: message, empty scene.
    SceneRecipe fileRecipe;
    SceneRecipeNode file = node(SceneOp::Mesh);
    file.values[SceneValues::MeshSource] = static_cast<float>(SceneValues::MeshSourceKind::File);
    file.text = asset("quad_zup_cm.obj").string();
    fileRecipe.add(file);
    fileRecipe.finalize();
    const SceneEvaluation fromFile = evaluateRecipe(fileRecipe, assets, {});
    check(fromFile.scene->meshes.size() == 1 && fromFile.assetVersion != 0, "file meshes load through the cache");
    fileRecipe.nodes[0].text = "missing.obj";
    fileRecipe.finalize();
    const SceneEvaluation failed = evaluateRecipe(fileRecipe, assets, {});
    check(failed.scene->isEmpty() && !failed.messages.empty(), "missing files are reported");
}

void testFrameData() {
    Scene3D scene;
    SurfaceMaterial hot;
    hot.emission[0] = 8.0F; // HDR: stays unclamped
    scene.addMesh("a", MeshPrimitives::cube(), hot, translation({0, 0, -3}));
    scene.addMesh("b", MeshPrimitives::cube(), {}, scaling({2, 1, 1}));
    SceneLight sun;
    sun.intensity = 3.0F;
    scene.addLight("sun", sun, axisRotation(0, -90)); // shines straight down
    const std::vector<Mat4> world = evaluateWorld(scene);
    Render3DOptions options;
    SceneFrameData data;
    buildFrameData(scene, world, options, CameraOptics{}, 640, 360, &data);
    check(data.draws.size() == 2 && data.surfaces.size() == 2, "one draw per mesh node");
    check(data.draws[0].emission[0] == 8.0F, "emission is passed unclamped");
    require(data.lights.size() == 1, "one light");
    check(near(data.lights[0].direction[1], -1.0F) && near(data.lights[0].color[0], 3.0F),
          "light direction (-Z of the node) and colour * intensity");
    check(!data.view.fromScene, "no camera: the default view");
    // Default view at z = 5 looking at the origin: the origin projects to the centre.
    Mat4 viewProjection;
    std::copy(std::begin(data.camera.viewProjection), std::end(data.camera.viewProjection), viewProjection.m.begin());
    const Vec3 centre = projectPoint(viewProjection, {0, 0, 0});
    check(near(centre.x, 0.0F) && near(centre.y, 0.0F) && centre.z > 0.0F && centre.z < 1.0F,
          "default camera looks at the origin");
    Mat4 normal;
    std::copy(std::begin(data.draws[1].normal), std::end(data.draws[1].normal), normal.m.begin());
    check(nearlyEqual(normal, normalMatrix(world[1]), 1e-6F), "normal matrix per draw");

    const std::vector<float> lines = viewportOverlayLines({});
    check(!lines.empty() && lines.size() % 12 == 0, "overlay lines: pairs of 6-float vertices");
    ViewportOverlaySettings none;
    none.grid = false;
    none.axes = false;
    check(viewportOverlayLines(none).empty(), "overlays off: no lines");
}

void testRenderCache() {
    Render3DCache<int> cache(100);
    Render3DKey a;
    a.recipeHash = 1;
    a.width = 10;
    a.height = 10;
    Render3DKey b = a;
    b.precision = Render3DOptions::Precision::Float;
    Render3DKey c = a;
    c.assetVersion = 7;
    check(a.hash() != b.hash() && a.hash() != c.hash(), "precision and asset version are in the key");
    cache.insert(a, std::make_shared<int>(1), 60);
    cache.insert(b, std::make_shared<int>(2), 30);
    check(cache.find(a) && *cache.find(a) == 1, "hit");
    cache.insert(c, std::make_shared<int>(3), 30); // 120 > 100: evicts the least recent (b)
    check(!cache.find(b) && cache.find(a) && cache.find(c), "LRU eviction by bytes");
    check(cache.bytes() == 90 && cache.size() == 2, "bytes accounted");
    check(cache.hits() >= 3 && cache.misses() >= 1, "hit / miss counters");
    cache.setCapacity(50); // others need the memory: only the last used one is left
    check(cache.size() == 1 && cache.bytes() == 30 && cache.find(c), "less room drops the oldest at once");
    cache.setCapacity(10);
    check(cache.size() == 1, "the picture shown stays");
}

void testGraphCompile() {
    // Effect graph: Mesh -> Transform -> Render 3D -> Media Out, plus a camera
    // merged in. The Scene port takes only scene streams.
    EffectStack stack;
    const auto add = [&](const char* id) {
        EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
        require(!instance.effectId.isEmpty(), QStringLiteral("%1 exists").arg(QLatin1String(id)));
        const int index = stack.addUnconnected(std::move(instance));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int mesh = add("scene3d.mesh");
    const int camera = add("scene3d.camera");
    const int merge = add("scene3d.merge");
    const int transform = add("scene3d.transform");
    const int render = add("scene3d.render");
    check(stack.streamOf(mesh) == EffectStream::Scene && stack.streamOf(render) == EffectStream::Image,
          "3D nodes put out scenes, Render 3D a picture");
    check(!stack.canConnect(EffectStack::MediaIn, transform), "pictures do not connect to scene ports");
    check(!stack.canConnect(mesh, EffectStack::MediaOut), "scenes do not connect to picture ports");
    require(stack.connect(mesh, merge, EffectPorts::Main) && stack.connect(camera, merge, EffectPorts::Second) &&
                stack.connect(merge, transform) && stack.connect(transform, render) &&
                stack.connect(render, EffectStack::MediaOut),
            "3D graph connects");

    EffectContext context;
    context.frame = 0;
    context.totalFrames = 10;
    bool complete = false;
    const EffectChain chain = stack.chain(context, &complete);
    require(complete && chain.media().size() == 1 && chain.media()[0].isScene(),
            "Render 3D compiles to one scene media slot");
    const SceneRecipe& recipe = *chain.media()[0].scene;
    std::string error;
    check(recipe.validate(&error) && recipe.nodes.size() == 4 && recipe.nodes.back().op == SceneOp::Transform,
          "the recipe holds the 3D subgraph, root last");
    check(recipe.nodes[2].op == SceneOp::Merge && recipe.nodes[2].inputs[0] >= 0 && recipe.nodes[2].inputs[1] >= 0,
          "merge inputs are wired");

    // JSON round trip keeps the 3D graph and its recipe.
    const EffectStack restored = EffectStack::fromJson(stack.toJson());
    const EffectChain again = restored.chain(context);
    check(again.media().size() == 1 && again.media()[0].scene->hash == recipe.hash, "project JSON round trip");

    // An open Scene port: Render 3D renders nothing (transparent), no slot.
    EffectStack open;
    const int lonely = open.addUnconnected(EffectStack::instanceOf(QStringLiteral("scene3d.render")));
    open.connect(open.instances()[static_cast<std::size_t>(lonely)].nodeId, EffectStack::MediaOut);
    check(open.chain(context).media().empty(), "open Scene port: no scene slot");
}


// What is heavy swings past an angle and settles: the formula of a damped spring, and the node.
void testInertia() {
    const double rate = 24.0;
    const Inertia ship{2.0, 0.3};
    const auto step = [](std::int64_t frame) { return frame > 0 ? 10.0 : 0.0; };
    const double pull = 2.0 * 3.14159265358979 / ship.swing;
    const double damped = pull * std::sqrt(1.0 - ship.settle * ship.settle);
    double worst = 0.0;
    double highest = 0.0;
    for (int frame = 1; frame <= 96; ++frame) {
        const double t = (frame - 0.5) / rate; // the step is drawn over a frame
        const double wanted = 10.0 * (1.0 - std::exp(-ship.settle * pull * t) * (std::cos(damped * t) + ship.settle * pull / damped * std::sin(damped * t)));
        const double seen = ship.at(frame, rate, step);
        worst = std::max(worst, std::abs(seen - wanted));
        highest = std::max(highest, seen);
    }
    check(worst < 0.35, QStringLiteral("inertia is a damped spring: at most %1 of 10 degrees off").arg(worst));
    check(highest > 13.0 && highest < 14.2, QStringLiteral("it swings past: %1").arg(highest));
    check(std::abs(ship.at(1000, rate, step) - 10.0) < 0.02, "and settles where it should");
    check(Inertia{}.at(1, rate, step) == 10.0, "without a weight it turns as the keys say");

    EffectStack stack;
    const auto add = [&](const char* id) { return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id))))].nodeId; };
    const int mesh = add("scene3d.mesh");
    const int transform = add("scene3d.transform");
    const int render = add("scene3d.render");
    require(stack.connect(mesh, transform) && stack.connect(transform, render) && stack.connect(render, EffectStack::MediaOut), "a mesh that turns");
    EffectInstance turning = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(transform))];
    turning.completeValues();
    turning.animation.setKey(SceneValues::RotateY, 0, 0.0F);
    turning.animation.setKey(SceneValues::RotateY, 12, 90.0F);
    const auto angleAt = [&](qint64 frame, float swing) {
        turning.values[SceneValues::TransformSwing] = swing;
        EffectStack now = stack;
        now.setNodeData(now.indexOfNode(transform), turning.values, turning.animation, nullptr);
        EffectContext context;
        context.frame = context.sourceFrame = frame;
        context.totalFrames = 200;
        return now.chain(context).media()[0].scene->nodes.back().values[SceneValues::RotateY];
    };
    check(near(angleAt(6, 0.0F), 45.0F, 0.01F) && near(angleAt(100, 0.0F), 90.0F, 0.01F), "Transform 3D without Swing: the keys");
    check(angleAt(6, 1.5F) < 40.0F && angleAt(24, 1.5F) > 92.0F && near(angleAt(190, 1.5F), 90.0F, 0.1F), "with Swing it starts late, swings past and settles");
}

std::vector<EffectKernel> kernelsOf(const EffectChain& chain) {
    std::vector<EffectKernel> kernels;
    for (const EffectPass& pass : chain.passes()) {
        kernels.push_back(pass.kernel);
    }
    return kernels;
}

int firstIndexOf(const std::vector<EffectKernel>& kernels, EffectKernel kernel) {
    const auto found = std::find(kernels.begin(), kernels.end(), kernel);
    return found == kernels.end() ? -1 : static_cast<int>(found - kernels.begin());
}

// The free camera of the Simplified View: framing shows the bounds, the
// pitch stays off the poles, pan moves target and eye together.
void testOrbitCamera() {
    OrbitCamera camera;
    camera.frame({-1.0F, 0.0F, -1.0F}, {3.0F, 2.0F, 1.0F}, 0.4F);
    check(near(camera.target, {1.0F, 1.0F, 0.0F}) && camera.distance > 2.45F / 0.4F,
          "framing centres the bounds and backs off far enough");
    check(near(length(camera.eye() - camera.target), camera.distance, 1e-3F), "eye at the orbit distance");
    const Vec3 forward = normalized(transformVector(camera.world(), {0.0F, 0.0F, -1.0F}));
    check(near(forward, normalized(camera.target - camera.eye()), 1e-4F), "the camera looks at the target");
    camera.orbit(0.0F, 500.0F);
    check(camera.pitchDegrees <= 89.0F, "pitch is clamped below the pole");
    const Vec3 before = camera.eye() - camera.target;
    camera.pan(0.25F, 0.0F, 0.4F);
    check(near(camera.eye() - camera.target, before, 1e-3F), "pan keeps the view direction");
    const float distance = camera.distance;
    camera.dolly(1.0F);
    check(camera.distance < distance, "dolly moves closer");

    Scene3D scene;
    scene.addMesh("cube", MeshPrimitives::cube(), SurfaceMaterial(), translation({5.0F, 0.0F, 0.0F}));
    SceneCard card;
    scene.addCard("card", card, translation({0.0F, 0.0F, -3.0F}));
    Vec3 minimum;
    Vec3 maximum;
    check(sceneBounds(scene, evaluateWorld(scene), &minimum, &maximum) && maximum.x > 5.0F &&
              minimum.z <= -3.0F && minimum.x <= -0.5F * card.aspect + 1e-4F,
          "the bounds hold meshes and cards");
    std::printf("orbit camera: frame, orbit, pan, dolly, bounds ok\n");
}
// Convert to 3D: a picture of the graph becomes a row of the scene that wears it;
// its branch is a chain of its own, its projector a scene of its own.
void testCards() {
    static SceneAssetCache assets;
    auto host = std::make_shared<SceneHost>();
    host->evaluate = [](const SceneRecipe& recipe) {
        return evaluateRecipe(recipe, assets, SceneImportOptions());
    };
    SceneHost::setShared(host);
    EffectContext context;
    context.totalFrames = 10;
    context.pictureAspect = 16.0F / 9.0F;
    context.clip = QStringLiteral("C:/shots/plate.mov");
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int card = add("scene3d.card");
    const int render = add("scene3d.render");
    check(!stack.canConnect(card, EffectStack::MediaOut), "a card is a scene, not a picture");
    require(stack.connect(EffectStack::MediaIn, card) && stack.connect(card, render) &&
                stack.connect(render, EffectStack::MediaOut) && stack.isConnected(),
            "card graph connects");
    {
        const EffectChain chain = stack.chain(context);
        require(chain.media().size() == 1 && chain.media()[0].scene && chain.passes().size() == 1,
                "a scene of cards is one render, no pass per card");
        const SceneRecipe& recipe = *chain.media()[0].scene;
        require(recipe.pictures.size() == 1 && recipe.nodes.size() == 1 && recipe.nodes[0].pictures[0] == 0,
                "the card wears row 0");
        const std::vector<EffectMediaRequest>& branch = recipe.pictures[0].chain->media();
        check(branch.size() == 1 && branch[0].ofClip && branch[0].media == context.clip && !recipe.pictures[0].data,
              "its branch reads Media In as footage of the clip");
        SceneEvaluation evaluation = evaluateRecipe(recipe, assets, {});
        require(evaluation.scene->cards.size() == 1, "one card in the scene");
        fitCards({1.0F}, &evaluation);
        check(near(evaluation.scene->cards[0].aspect, 1.0F), "a card has the aspect of its picture, not of the timeline");
        fitCards({0.0F}, &evaluation);
        check(near(evaluation.scene->cards[0].aspect, 1.0F), "a picture that is not there changes nothing");
        EffectContext later = context;
        later.frame = later.sourceFrame = 1;
        check(stack.chain(later).media()[0].scene->hash != recipe.hash, "the next frame of the footage is another scene");
    }

    // One picture for two surfaces is one row; numbers and colours are two.
    {
        const int mesh = add("scene3d.mesh");
        const int merge = add("scene3d.merge");
        require(stack.connect(EffectStack::MediaIn, mesh, EffectPorts::Second) &&
                    stack.connect(EffectStack::MediaIn, mesh, EffectPorts::NormalMap) &&
                    stack.connect(mesh, merge, EffectPorts::Main) && stack.connect(card, merge, EffectPorts::Second) &&
                    stack.connect(merge, render),
                "cube + card merge");
        const std::shared_ptr<const SceneRecipe> held = stack.chain(context).media()[0].scene;
        const SceneRecipe& recipe = *held;
        int data = 0;
        for (const ScenePictureSource& picture : recipe.pictures) {
            data += picture.data ? 1 : 0;
            check(picture.chain->media()[0].data == picture.data, "a normal map is delivered without colour conversion");
        }
        check(recipe.pictures.size() == 2 && data == 1, "equal pictures share a row");
        const SceneEvaluation evaluation = evaluateRecipe(recipe, assets, {});
        require(evaluation.scene->meshes.size() == 1, "one mesh");
        check(evaluation.scene->meshes[0]->hasTangents(), "a normal map brings tangents");
    }

    // The projector is a scene of its own, held at its frame.
    {
        EffectStack graph;
        const auto put = [&graph](EffectInstance instance) {
            const int index = graph.addUnconnected(std::move(instance));
            return graph.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        EffectInstance camera = EffectStack::instanceOf(QStringLiteral("scene3d.camera"));
        camera.animation.setKey(SceneValues::TranslateX, 0, 0.0F);
        camera.animation.setKey(SceneValues::TranslateX, 10, 5.0F);
        const int cameraId = put(std::move(camera));
        const int cardId = put(EffectStack::instanceOf(QStringLiteral("scene3d.card")));
        const int renderId = put(EffectStack::instanceOf(QStringLiteral("scene3d.render")));
        require(graph.connect(EffectStack::MediaIn, cardId) && graph.connect(cameraId, cardId, EffectPorts::Second) &&
                    graph.connect(cardId, renderId) && graph.connect(renderId, EffectStack::MediaOut),
                "projection graph connects");
        EffectContext at10 = context;
        at10.frame = at10.sourceFrame = 10;
        const auto recipeWith = [&](SceneValues::ProjectionHold hold) {
            EffectStack copy = graph;
            const int index = copy.indexOfNode(cardId);
            std::vector<float> values = copy.instances()[static_cast<std::size_t>(index)].values;
            values[SceneValues::CardProjectionHold] = static_cast<float>(hold);
            copy.setValues(index, std::move(values));
            return copy.chain(at10).media()[0].scene;
        };
        const auto projectorX = [&](const SceneRecipe& recipe) {
            const SceneEvaluation evaluation = evaluateRecipe(recipe, assets, {});
            require(evaluation.scene->projectors.size() == 1, "one projector");
            return evaluation.scene->projectors[0].world.m[12];
        };
        const auto follow = recipeWith(SceneValues::ProjectionHold::Follow);
        const auto hold = recipeWith(SceneValues::ProjectionHold::Hold);
        const auto lock = recipeWith(SceneValues::ProjectionHold::Lock);
        check(near(projectorX(*follow), 5.0F) && near(projectorX(*hold), 0.0F), "a held projector stays at its frame");
        check(follow->locks.empty() && hold->locks.empty() && lock->locks.size() == 1 && lock->locks[0].frame == 0,
              "a locked projection knows the scene at its frame");
        check(follow->hash != hold->hash && hold->hash != lock->hash, "every way to hold it is another scene");
    }

    // Render 3D Background: Media In under the render, Merge Over.
    EffectStack background;
    const auto addTo = [&background](const char* id) {
        const int index = background.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return background.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int mesh = addTo("scene3d.mesh");
    const int over = addTo("scene3d.render");
    require(background.connect(mesh, over) && background.connect(EffectStack::MediaIn, over, EffectPorts::Second) &&
                background.connect(over, EffectStack::MediaOut) && background.isConnected(),
            "Render 3D takes Media In as background");
    const std::vector<EffectKernel> kernels = kernelsOf(background.chain(context));
    check(kernels == std::vector<EffectKernel>({EffectKernel::Push, EffectKernel::MediaSource, EffectKernel::Merge}),
          "background: the clip, the render Over it");


    // Two Render 3D in a row (the first as Background of the second): the
    // 3D view shows the one nearest Media Out, whatever order they were added.
    {
        EffectStack chained;
        const auto put = [&chained](const char* id) {
            const int index = chained.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
            return chained.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        const int farMesh = put("scene3d.mesh");
        const int farRender = put("scene3d.render");
        const int nearMesh = put("scene3d.mesh");
        const int nearRender = put("scene3d.render");
        require(chained.connect(farMesh, farRender) && chained.connect(nearMesh, nearRender) &&
                    chained.connect(farRender, nearRender, EffectPorts::Second) &&
                    chained.connect(nearRender, EffectStack::MediaOut) && chained.isConnected(),
                "chained renders connect");
        int shown = EffectStack::Unconnected;
        check(chained.sceneAtOutput(context, &shown) && shown == nearRender,
              "the Render 3D nearest Media Out is the scene of the 3D view");
    }
    SceneHost::setShared(nullptr);
    std::printf("cards: pictures, projectors, background ok\n");
}

// Gizmos: the scene knows who places what (Scene3D::placements ->
// SceneRecipeNode::graphNode), handles turn mouse travel into exact
// transform values in the node's own parent space.
void testGizmos() {
    using namespace SceneValues;
    check(MeshPrimitives::sphere() == MeshPrimitives::sphere(), "the default sphere is shared (no rebuild per evaluation)");

    SceneRecipe recipe;
    SceneRecipeNode cube = node(SceneOp::Mesh);
    cube.graphNode = 41;
    cube.values[TranslateX] = 0.5F;
    const auto cubeRow = recipe.add(cube);
    SceneRecipeNode light = node(SceneOp::Light);
    light.graphNode = 42;
    const auto lightRow = recipe.add(light);
    SceneRecipeNode merge = node(SceneOp::Merge);
    merge.graphNode = 43;
    merge.inputs = {cubeRow, lightRow};
    const auto mergeRow = recipe.add(merge);
    SceneRecipeNode lift = node(SceneOp::Transform); // parent space: T(1, 0, 0) * S(2)
    lift.graphNode = 44;
    lift.values[TranslateX] = 1.0F;
    lift.values[UniformScale] = 2.0F;
    lift.inputs = {mergeRow, -1};
    const auto liftRow = recipe.add(lift);
    recipe.finalize();
    SceneRecipe renumbered = recipe;
    renumbered.nodes[0].graphNode = 99;
    renumbered.finalize();
    check(renumbered.hash == recipe.hash, "the graph node id is identity, not content (no new render)");

    SceneAssetCache assets;
    const SceneEvaluation evaluation = evaluateRecipe(recipe, assets, {});
    const Scene3D& scene = *evaluation.scene;
    require(scene.validate(nullptr) && scene.placements.size() == 4, "every row with a transform places something");
    const std::int32_t cubeNode = scene.find("cube");
    const std::int32_t lightNode = scene.find("light");
    require(cubeNode >= 0 && lightNode >= 0, "cube and light are in the scene");
    const auto rowsAround = [&](std::int32_t inner) {
        std::vector<std::int32_t> rows;
        for (std::int32_t p = placementOf(scene, inner); p >= 0; p = placementOf(scene, inner, p)) {
            rows.push_back(scene.placements[static_cast<std::size_t>(p)].row);
        }
        return rows;
    };
    check(rowsAround(cubeNode) == std::vector<std::int32_t>{cubeRow, liftRow}, "the cube, then the Transform 3D; the merge does not move its main input");
    check(rowsAround(lightNode) == std::vector<std::int32_t>{lightRow, mergeRow, liftRow}, "the light, the merge's offset, the Transform 3D");
    const Mat4 cubeSpace = scene.placements[static_cast<std::size_t>(placementOf(scene, cubeNode))].parent;
    {
        // Several objects inside one another, each turned and moved: from every
        // placement the same way leads to where the light is.
        SceneRecipe nested = recipe;
        nested.nodes[static_cast<std::size_t>(lightRow)].values[TranslateY] = 0.7F;
        nested.nodes[static_cast<std::size_t>(mergeRow)].values[MergeOffset + RotateZ] = 30.0F;
        nested.nodes[static_cast<std::size_t>(mergeRow)].values[MergeOffset + TranslateX] = -2.0F;
        nested.nodes[static_cast<std::size_t>(liftRow)].values[RotateY] = 45.0F;
        nested.finalize();
        const Scene3D there = *evaluateRecipe(nested, assets, {}).scene;
        const auto matrixOf = [&](std::int32_t row) {
            const SceneRecipeNode& node = nested.nodes[static_cast<std::size_t>(row)];
            return transformFromValues(node.values, transformBlockOf(node.op));
        };
        const Vec3 light = transformPoint(evaluateWorld(there)[static_cast<std::size_t>(lightNode)], {});
        Mat4 inner = Mat4::identity();
        for (std::int32_t p = placementOf(there, lightNode); p >= 0; p = placementOf(there, lightNode, p)) {
            const ScenePlacement& placement = there.placements[static_cast<std::size_t>(p)];
            inner = matrixOf(placement.row) * inner;
            check(near(transformPoint(placement.parent * inner, {}), light, 1e-4F), "a placement knows the space it is in");
        }
    }

    const std::vector<Mat4> world = evaluateWorld(scene);
    GizmoView view;
    view.width = 800;
    view.height = 600;
    const Mat4 cameraWorld = translation({0, 0, 10});
    view.viewProjection = projectionMatrix(CameraOptics{}, view.width, view.height) * viewMatrix(cameraWorld);
    view.eye = {0, 0, 10};
    const auto screen = [&](const Vec3& p) {
        const auto s = screenPoint(view, p);
        require(s.has_value(), "the point is in front of the camera");
        return *s;
    };

    const std::vector<float>& cubeValues = recipe.nodes[static_cast<std::size_t>(cubeRow)].values;
    GizmoFrame frame = gizmoFrame(cubeSpace, cubeValues, view);
    check(near(frame.origin, {2, 0, 0}, 1e-4F), "the gizmo sits on the node: " + text(frame.origin));
    check(near(frame.translate[0], {1, 0, 0}) && near(frame.translate[1], {0, 1, 0}),
          "translate handles follow the parent axes");
    {
        const auto a = screen(frame.origin);
        const auto b = screen(frame.origin + Vec3{frame.length, 0, 0});
        const float pixels = std::hypot(b[0] - a[0], b[1] - a[1]);
        check(std::fabs(pixels - 90.0F) < 4.5F, // measured in the view plane: perspective off-axis
              QStringLiteral("handles have a constant screen length (%1 px)").arg(pixels));
    }

    // Translate X: one world metre in a parent space scaled by 2 = 0.5.
    {
        const auto start = screen(frame.origin + Vec3{0.5F * frame.length, 0, 0});
        const auto end = screen(frame.origin + Vec3{0.5F * frame.length + 1.0F, 0, 0});
        check(pickHandle(frame, GizmoMode::Translate, view, start[0], start[1]) == GizmoHandle::X,
              "the X arrow is picked");
        GizmoDrag drag = beginDrag(frame, GizmoMode::Translate, GizmoHandle::X, cubeValues, start[0], start[1], view);
        const auto edits = dragEdits(drag, view, end[0], end[1]);
        check(edits.size() == 1 && edits[0].first == TranslateX && near(edits[0].second, 1.0F, 2e-3F),
              QStringLiteral("dragging X by 1 m edits Translate X in parent units (%1)")
                  .arg(edits.empty() ? -1.0F : edits[0].second));
        const auto centre = screen(frame.origin);
        check(pickHandle(frame, GizmoMode::Translate, view, centre[0], centre[1]) == GizmoHandle::Centre,
              "the centre is picked at the origin");
    }
    // Centre: in the view plane, converted into parent space.
    {
        const Vec3 normal = normalized(frame.origin - view.eye);
        const Vec3 along = normalized(cross(normal, {1, 0, 0}));
        const auto start = screen(frame.origin);
        const auto end = screen(frame.origin + along);
        GizmoDrag drag = beginDrag(frame, GizmoMode::Translate, GizmoHandle::Centre, cubeValues, start[0], start[1], view);
        const auto edits = dragEdits(drag, view, end[0], end[1]);
        require(edits.size() == 3, "the centre edits all three translate values");
        check(near(edits[0].second, 0.5F + along.x * 0.5F, 2e-3F) && near(edits[1].second, along.y * 0.5F, 2e-3F) &&
                  near(edits[2].second, along.z * 0.5F, 2e-3F),
              "the centre moves in the view plane");
    }

    // Rotate: gimbal axes of the Euler channels, turning direction on screen.
    std::vector<float> turned = node(SceneOp::Mesh).values;
    turned[RotateZ] = 90.0F; // XYZ: X first, Z last
    frame = gizmoFrame(Mat4::identity(), turned, view);
    check(near(frame.rotate[2], {0, 0, 1}) && near(frame.rotate[0], {0, 1, 0}, 1e-4F) &&
              near(frame.rotate[1], {-1, 0, 0}, 1e-4F),
          "the X / Y rings turn with the later Z rotation (gimbal)");
    {
        const auto c = screen(frame.origin);
        // A quarter turn counter-clockwise on screen about +Z (facing the viewer).
        GizmoDrag drag = beginDrag(frame, GizmoMode::Rotate, GizmoHandle::Z, turned, c[0] + 50.0F, c[1], view);
        const auto edits = dragEdits(drag, view, c[0], c[1] - 50.0F);
        check(edits.size() == 1 && edits[0].first == RotateZ && near(edits[0].second, 180.0F, 1e-2F),
              QStringLiteral("a counter-clockwise quarter turn adds 90 degrees (%1)")
                  .arg(edits.empty() ? 0.0F : edits[0].second));
        const auto ring = screen(gizmoRingPoint(frame, 2, 0.3F));
        check(pickHandle(frame, GizmoMode::Rotate, view, ring[0], ring[1]) == GizmoHandle::Z, "the Z ring is picked");
    }

    // Scale: one handle length of travel doubles the value.
    {
        const std::vector<float> plain = node(SceneOp::Mesh).values;
        frame = gizmoFrame(Mat4::identity(), plain, view);
        const auto start = screen(frame.origin + Vec3{0.5F * frame.length, 0, 0});
        const auto end = screen(frame.origin + Vec3{1.5F * frame.length, 0, 0});
        GizmoDrag drag = beginDrag(frame, GizmoMode::Scale, GizmoHandle::X, plain, start[0], start[1], view);
        const auto edits = dragEdits(drag, view, end[0], end[1]);
        check(edits.size() == 1 && edits[0].first == ScaleX && near(edits[0].second, 2.0F, 1e-2F),
              "dragging the scale handle by its length doubles Scale X");
    }

    // Picking: objects by their bounds, small targets win over meshes.
    {
        const auto cubeCentre = screen({2.4F, 0.3F, 0});
        check(pickNode(scene, world, view, cubeCentre[0], cubeCentre[1]) == cubeNode, "the cube is picked");
        const auto lamp = screen({1, 0, 0});
        check(pickNode(scene, world, view, lamp[0], lamp[1]) == lightNode, "the light wins at its position");
        check(pickNode(scene, world, view, 5.0F, 5.0F) == -1, "empty space picks nothing");
    }
}

// Normals from computeNormals(): smooth within the crease angle, split
// (hard) across it.
void testCreaseNormals() {
    const auto unitNormalsOk = [](const MeshData& mesh) {
        for (std::size_t i = 0; i < mesh.vertexCount(); ++i) {
            const Vec3 n{mesh.normals[i * 3], mesh.normals[i * 3 + 1], mesh.normals[i * 3 + 2]};
            if (!near(length(n), 1.0F, 1e-3F)) {
                return false;
            }
        }
        return true;
    };
    // A cube with shared corners (8 vertices): 90 degree edges are hard.
    MeshData cube;
    cube.positions = {-1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1, -1, -1, 1, 1, -1, 1, 1, 1, 1, -1, 1, 1};
    cube.indices = {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                    2, 3, 7, 2, 7, 6, 1, 2, 6, 1, 6, 5, 3, 0, 4, 3, 4, 7};
    MeshData hard = cube;
    hard.computeNormals();
    check(hard.vertexCount() == 24 && hard.triangleCount() == 12 && unitNormalsOk(hard),
          QStringLiteral("a shared-corner cube gets hard edges at 60 degrees (%1 vertices)").arg(hard.vertexCount()));
    bool axisAligned = true;
    for (std::size_t i = 0; i < hard.vertexCount(); ++i) {
        const float largest = std::max({std::fabs(hard.normals[i * 3]), std::fabs(hard.normals[i * 3 + 1]),
                                        std::fabs(hard.normals[i * 3 + 2])});
        axisAligned = axisAligned && near(largest, 1.0F, 1e-4F);
    }
    check(axisAligned, "every hard cube normal is a face normal");
    std::string error;
    check(hard.validate(&error), QString::fromStdString("the split mesh is valid: " + error));
    MeshData smooth = cube;
    smooth.computeNormals(180.0F);
    check(smooth.vertexCount() == 8 && unitNormalsOk(smooth), "180 degrees keeps one smooth normal per corner");

    // A finely tessellated sphere stays smooth: no vertex is split.
    MeshData sphere = *MeshPrimitives::sphere(32, 16);
    const std::size_t before = sphere.vertexCount();
    sphere.normals.clear();
    sphere.computeNormals();
    // Smooth = the normals follow the surface (radial); vertices used only
    // by the invisible pole slivers keep no direction (zero).
    int radial = 0;
    int undefined = 0;
    for (std::size_t i = 0; i < sphere.vertexCount(); ++i) {
        const Vec3 n{sphere.normals[i * 3], sphere.normals[i * 3 + 1], sphere.normals[i * 3 + 2]};
        const Vec3 p{sphere.positions[i * 3], sphere.positions[i * 3 + 1], sphere.positions[i * 3 + 2]};
        if (length(n) == 0.0F) {
            ++undefined;
        } else if (near(length(n), 1.0F, 1e-3F) && dot(n, normalized(p)) > 0.98F) {
            ++radial;
        }
    }
    check(sphere.vertexCount() == before && radial + undefined == static_cast<int>(before) && undefined <= 2,
          QStringLiteral("a sphere stays smooth (%1 -> %2 vertices, %3 radial, %4 without a face)")
              .arg(before).arg(sphere.vertexCount()).arg(radial).arg(undefined));
}

// pickNode on meshes: the screen rectangle first, then the triangles.
void testRayPicking() {
    // A picture frame (a square ring): its bounds cover the hole, its
    // triangles do not.
    auto frame = std::make_shared<MeshData>();
    const float outer = 1.0F;
    const float inner = 0.6F;
    frame->positions = {-outer, -outer, 0, outer, -outer, 0, outer, outer, 0, -outer, outer, 0,
                        -inner, -inner, 0, inner, -inner, 0, inner, inner, 0, -inner, inner, 0};
    frame->indices = {0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
    frame->computeNormals();
    frame->finalize();
    Scene3D scene;
    const std::int32_t ring = scene.addMesh("ring", frame, {}, Mat4::identity());
    const std::int32_t back = scene.addMesh("back", MeshPrimitives::plane(), {},
                                            translation({0, 0, -2}) * axisRotation(0, 90.0F) *
                                                scaling({0.5F, 0.5F, 0.5F}));
    const std::vector<Mat4> world = evaluateWorld(scene);
    GizmoView view;
    view.width = 800;
    view.height = 600;
    view.viewProjection = projectionMatrix(CameraOptics{}, view.width, view.height) * viewMatrix(translation({0, 0, 6}));
    view.eye = {0, 0, 6};
    const auto at = [&](const Vec3& p) {
        const auto s = screenPoint(view, p);
        require(s.has_value(), "the point is in front of the camera");
        return pickNode(scene, world, view, (*s)[0], (*s)[1]);
    };
    check(at({0.8F, 0, 0}) == ring, "the frame is picked on its border");
    check(at({0, 0, 0}) == back, "through the hole the mesh behind is picked, not the frame's bounds");
    check(at({0, 0.4F, 0}) == -1, "inside the hole beside the back plane nothing is picked");
}

// EffectChain::simplified() (the viewer's Simplified render type): every 3D
// render of the chain becomes a Primitive recipe with its own key, a render
// and its distance layer keep sharing one recipe, the original chain and
// recipe stay Final (the export).
void testSimplifiedChain() {
    SceneRecipe recipe;
    recipe.add(node(SceneOp::Mesh));
    recipe.finalize();
    auto shared = std::make_shared<const SceneRecipe>(recipe);
    EffectChain chain;
    require(chain.appendScene(shared, SceneLayer::Picture, nullptr, MediaFit::Fit) &&
                chain.appendScene(shared, SceneLayer::Depth, nullptr, MediaFit::Fit),
            "the scene passes could not be appended");
    const EffectChain simple = chain.simplified();
    require(simple.media().size() == 2 && simple.media()[0].scene && simple.media()[1].scene,
            "the simplified chain keeps both scene requests");
    const SceneRecipe& primitive = *simple.media()[0].scene;
    check(primitive.render.shading == Render3DOptions::Shading::Primitive && primitive.hash != recipe.hash,
          "the simplified render is a Primitive recipe with its own hash (no Final cache hit)");
    check(simple.media()[0].scene == simple.media()[1].scene && simple.media()[1].sceneLayer == SceneLayer::Depth,
          "colour and distance layer share the Primitive recipe");
    check(simple.media()[0].media != chain.media()[0].media, "the media key follows the new recipe");
    check(chain.media()[0].scene->render.shading == Render3DOptions::Shading::Final,
          "the original chain (the export) stays Final");
    check(simple.simplified() == simple, "simplifying twice changes nothing");
}

// The manager rules on their own (SceneManagers.h): frame ranges, gaps,
// slot priority, profiles and overrides.
void testManagerRules() {
    using namespace SceneValues;
    std::vector<float> cameras = defaultValues(sceneParameters(SceneOp::CameraManager));
    require(static_cast<int>(cameras.size()) == CameraManagerFloats, "camera manager layout");
    check(activeCameraSlot(cameras, 0, 0b0001) == 0 && activeCameraSlot(cameras, 123456, 0b0001) == 0,
          "by default slot 1 films the whole clip");
    check(activeCameraSlot(cameras, 0, 0) == -1, "no usable slot: a gap");
    // Slot 1 films 0..9, slot 2 films 20..29: 10..19 is a gap.
    cameras[cameraSlotValue(0, CameraSlotEnd)] = 9.0F;
    cameras[cameraSlotValue(1, CameraSlotStart)] = 20.0F;
    cameras[cameraSlotValue(1, CameraSlotEnd)] = 29.0F;
    check(activeCameraSlot(cameras, 9, 0b0011) == 0 && activeCameraSlot(cameras, 20, 0b0011) == 1,
          "ranges are inclusive");
    check(activeCameraSlot(cameras, 15, 0b0011) == -1 && activeCameraSlot(cameras, -1, 0b0011) == -1,
          "frames outside every range are gaps");
    check(activeCameraSlot(cameras, 25, 0b0001) == -1, "an unwired slot never films");
    cameras[cameraSlotValue(1, CameraSlotStart)] = 5.0F;
    check(activeCameraSlot(cameras, 7, 0b0011) == 0, "overlaps go to the lower slot");
    cameras[cameraSlotValue(0, CameraSlotOn)] = 0.0F;
    check(activeCameraSlot(cameras, 7, 0b0011) == 1, "a switched-off slot gives way");
    cameras[cameraSlotValue(1, CameraSlotStart)] = 30.0F; // start after end: empty
    check(activeCameraSlot(cameras, 29, 0b0011) == -1, "an empty range films nothing");

    // Profiles: presets of filmback and pixel aspect; 0 changes nothing.
    std::vector<float> camera = defaultValues(sceneParameters(SceneOp::Camera));
    camera[FilmbackWidth] = 10.0F;
    std::vector<float> untouched = camera;
    applyManager(SceneOp::CameraManager, cameras, 0, &untouched);
    check(untouched == camera, "profile 'From camera' keeps the camera's own filmback");
    const auto profileIndex = [](const char* prefix) {
        const std::vector<CameraProfile>& profiles = cameraProfiles();
        for (std::size_t i = 0; i < profiles.size(); ++i) {
            if (std::string(profiles[i].name).rfind(prefix, 0) == 0) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    const int fullFrame = profileIndex("Full Frame");
    const int anamorphic = profileIndex("Anamorphic");
    require(cameraProfiles().size() > 2 && fullFrame > 0 && anamorphic > 0, "profile presets exist");
    cameras[cameraSlotValue(2, CameraSlotProfile)] = static_cast<float>(fullFrame);
    std::vector<float> body = camera;
    applyManager(SceneOp::CameraManager, cameras, 2, &body);
    check(near(body[FilmbackWidth], 36.0F) && near(body[FilmbackHeight], 24.0F) && near(body[PixelAspect], 1.0F) &&
              near(body[FocalLength], camera[FocalLength]),
          "a profile sets filmback and pixel aspect, the lens stays");
    cameras[cameraSlotValue(2, CameraSlotProfile)] = static_cast<float>(anamorphic);
    applyManager(SceneOp::CameraManager, cameras, 2, &body);
    check(near(body[PixelAspect], 2.0F), "the anamorphic profile squeezes 2x");

    // Mesh Manager: visibility per slot, shading override.
    std::vector<float> meshes = defaultValues(sceneParameters(SceneOp::MeshManager));
    check(managerSlotOn(SceneOp::MeshManager, meshes, 3) && managerSlotOn(SceneOp::MeshManager, meshes, ManagerSlots - 1) &&
              !managerSlotOn(SceneOp::MeshManager, meshes, ManagerSlots),
          "mesh slots are visible by default, one beyond the last does not exist");
    meshes[MeshManagerVisible + 1] = 0.0F;
    check(!managerSlotOn(SceneOp::MeshManager, meshes, 1), "a hidden mesh slot is off");
    std::vector<float> mesh = defaultValues(sceneParameters(SceneOp::Mesh));
    std::vector<float> asMesh = mesh;
    applyManager(SceneOp::MeshManager, meshes, 0, &asMesh);
    check(asMesh == mesh, "'As mesh' changes nothing");
    meshes[MeshManagerShading] = 2.0F;
    applyManager(SceneOp::MeshManager, meshes, 0, &mesh);
    check(near(mesh[MeshUnlit], static_cast<float>(SurfaceShading::Unlit)), "the Unlit override switches the mesh to unlit");

    // Light Manager: tint and master intensity multiply.
    std::vector<float> lights = defaultValues(sceneParameters(SceneOp::LightManager));
    lights[LightManagerTint + 2] = 0.5F;
    lights[LightManagerIntensity] = 3.0F;
    std::vector<float> light = defaultValues(sceneParameters(SceneOp::Light));
    light[LightIntensity] = 2.0F;
    applyManager(SceneOp::LightManager, lights, 0, &light);
    check(near(light[LightIntensity], 6.0F) && near(light[LightColor + 2], 0.5F) && near(light[LightColor], 1.0F),
          "light tint and master intensity multiply");
}

// A manager is a list: there is always a free slot after the last one in use.
void testManyMeshes() {
    using namespace SceneValues;
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id))))].nodeId;
    };
    const int render = add("scene3d.render");
    const int meshes = add("scene3d.meshManager");
    const int cameras = add("scene3d.cameraManager");
    require(stack.connect(meshes, render, EffectPorts::MeshDock) && stack.connect(cameras, render, EffectPorts::CameraDock) && stack.connect(render, EffectStack::MediaOut),
            "two managers dock");
    check(stack.portsOf(meshes).size() == 4 && stack.slotsOf(meshes) == 4 && stack.slotsOf(render) == 0, "four slots to begin with");
    check(!stack.canConnect(add("scene3d.mesh"), meshes, 5), "no slot is left out");
    std::vector<int> nodes;
    for (int i = 0; i < ManagerSlots; ++i) {
        nodes.push_back(add("scene3d.mesh"));
        const int port = stack.bestPort(nodes.back(), meshes);
        check(port == i && stack.connect(nodes.back(), meshes, port), "a mesh dropped on the manager takes the next slot");
        check(static_cast<int>(stack.portsOf(meshes).size()) == std::clamp(i + 2, 4, ManagerSlots), "and the next one is there");
    }
    const std::vector<EffectPort> ports = stack.portsOf(meshes);
    check(ports[20].index == 20 && ports[20].label == QLatin1String("Mesh 21") && ports[20].accepts == SceneOp::Mesh, "they are numbered");
    // Cameras: the twelfth films.
    for (int i = 0; i < 12; ++i) {
        const int camera = add("scene3d.camera");
        require(stack.connect(camera, cameras, i), "a camera docks");
        std::vector<float> values = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(cameras))].values;
        values[static_cast<std::size_t>(cameraSlotValue(i, CameraSlotStart))] = static_cast<float>(10 * i);
        values[static_cast<std::size_t>(cameraSlotValue(i, CameraSlotEnd))] = static_cast<float>(10 * i + 9);
        stack.setValues(stack.indexOfNode(cameras), std::move(values));
    }
    const auto meshesAt = [](const EffectStack& graph, qint64 frame) {
        EffectContext context;
        context.totalFrames = 200;
        context.frame = context.sourceFrame = frame;
        const EffectChain chain = graph.chain(context);
        int seen = 0;
        for (const SceneRecipeNode& row : chain.media().size() == 1 ? chain.media()[0].scene->nodes : std::vector<SceneRecipeNode>()) {
            seen += row.op == SceneOp::Mesh ? 1 : 0;
        }
        return seen;
    };
    check(meshesAt(stack, 115) == ManagerSlots && meshesAt(stack, 125) == 0, "all meshes render; behind the twelfth camera there is a gap");
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    check(loaded == stack && meshesAt(loaded, 115) == ManagerSlots, "a project keeps them");
    // Gone nodes leave their slot open; the list ends behind the last one.
    EffectStack fewer = stack;
    fewer.remove(fewer.indexOfNode(nodes[5]));
    check(fewer.sourceOf(meshes, 5) == EffectStack::Unconnected && fewer.sourceOf(meshes, 6) == nodes[6] && meshesAt(fewer, 0) == ManagerSlots - 1, "one is removed, the others stay where they are");
    for (int i = 10; i < ManagerSlots; ++i) {
        fewer.disconnect(meshes, i);
    }
    check(fewer.slotsOf(meshes) == 11 && fewer.portsOf(meshes).size() == 11, "the list gets shorter again");
    EffectStack twice;
    twice.addNodes(stack);
    twice.addNodes(stack);
    const auto wired = [&twice](std::size_t from) {
        const EffectInstance& manager = twice.instances()[from + 1];
        return manager.inputAt(ManagerSlots - 1) > 0 && twice.indexOfNode(manager.inputAt(ManagerSlots - 1)) >= static_cast<int>(from);
    };
    check(wired(0) && wired(stack.instances().size()), "copies are wired to their own meshes");
}

// The managers in the effect graph: subcategories, typed docks, the
// zero-friction default, resolution into the recipe and camera gaps.
void testManagersInGraph() {
    using namespace SceneValues;
    const EffectCatalog& catalog = EffectCatalog::instance();
    const auto groupOf = [&](const char* id) {
        const EffectDefinition* definition = catalog.find(QString::fromLatin1(id));
        return definition ? definition->group() : QStringLiteral("?");
    };
    check(groupOf("scene3d.meshManager") == QLatin1String("Mesh") && groupOf("scene3d.mesh") == QLatin1String("Mesh") &&
              groupOf("scene3d.lightManager") == QLatin1String("Light") &&
              groupOf("scene3d.light") == QLatin1String("Light") &&
              groupOf("scene3d.cameraManager") == QLatin1String("Camera") &&
              groupOf("scene3d.camera") == QLatin1String("Camera") &&
              groupOf("scene3d.merge") == QLatin1String("General") &&
              groupOf("scene3d.transform") == QLatin1String("General") &&
              groupOf("scene3d.card") == QLatin1String("General") &&
              groupOf("scene3d.render") == QLatin1String("General"),
          "3D subcategories: Mesh, Light, Camera, General");
    {
        const EffectDefinition* render = catalog.find(QStringLiteral("scene3d.render"));
        require(render != nullptr, "Render 3D exists");
        const std::vector<EffectPort> ports = render->inputPorts();
        const auto docked = std::count_if(ports.begin(), ports.end(), [](const EffectPort& p) { return p.docked; });
        const std::optional<EffectPort> scene = render->port(EffectPorts::Main);
        check(docked == 3 && render->port(EffectPorts::CameraDock) &&
                  !render->port(EffectPorts::CameraDock)->required && scene && scene->required &&
                  scene->alternative == EffectPorts::MeshDock,
              "Render 3D: Scene (or a Mesh Manager) required, three optional docks on the bottom");
    }

    static SceneAssetCache assets;
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
        require(!instance.effectId.isEmpty(), QStringLiteral("%1 exists").arg(QLatin1String(id)));
        const int index = stack.addUnconnected(std::move(instance));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const auto instance = [&stack](int nodeId) -> const EffectInstance& {
        return stack.instances()[static_cast<std::size_t>(stack.indexOfNode(nodeId))];
    };
    const auto setValue = [&stack](int nodeId, int index, float value) {
        std::vector<float> values = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(nodeId))].values;
        values[static_cast<std::size_t>(index)] = value;
        stack.setValues(stack.indexOfNode(nodeId), std::move(values));
    };
    EffectContext context;
    context.totalFrames = 100;
    const auto at = [&context](qint64 frame) {
        EffectContext c = context;
        c.frame = frame;
        c.sourceFrame = frame;
        return c;
    };
    const auto recipeAt = [&](qint64 frame) -> std::shared_ptr<const SceneRecipe> {
        const EffectChain chain = stack.chain(at(frame));
        return chain.media().size() == 1 ? chain.media()[0].scene : nullptr;
    };

    // Zero friction: Mesh -> Render 3D (Media In as background) is a picture
    // at once; no manager is needed.
    const int mesh = add("scene3d.mesh");
    const int render = add("scene3d.render");
    require(stack.connect(mesh, render) && stack.connect(EffectStack::MediaIn, render, EffectPorts::Second) &&
                stack.connect(render, EffectStack::MediaOut) && stack.isConnected(),
            "Render 3D + Mesh 3D + Media In connect without managers");
    const std::shared_ptr<const SceneRecipe> plain = recipeAt(0);
    require(plain && plain->nodes.size() == 1 && plain->nodes[0].op == SceneOp::Mesh,
            "without managers the recipe is the plain scene");
    const std::uint64_t plainHash = plain->hash;

    // Typed docks: managers only into their dock, docks only take their manager.
    const int meshManager = add("scene3d.meshManager");
    const int lightManager = add("scene3d.lightManager");
    const int cameraManager = add("scene3d.cameraManager");
    const int light = add("scene3d.light");
    const int cameraA = add("scene3d.camera");
    const int cameraB = add("scene3d.camera");
    const int merge = add("scene3d.merge");
    check(!stack.canConnect(mesh, render, EffectPorts::MeshDock), "a mesh does not go into the Mesh Manager dock");
    check(!stack.canConnect(meshManager, render, EffectPorts::Main) &&
              !stack.canConnect(meshManager, merge, EffectPorts::Second) &&
              !stack.canConnect(meshManager, render, EffectPorts::LightDock),
          "a manager goes nowhere but into its own dock");
    check(!stack.canConnect(light, meshManager, 0) && !stack.canConnect(merge, cameraManager, 0) &&
              stack.canConnect(cameraA, cameraManager, 0),
          "manager slots take only their generator");
    check(stack.bestPort(meshManager, render) == EffectPorts::MeshDock &&
              stack.bestPort(cameraManager, render) == EffectPorts::CameraDock,
          "a manager dropped on Render 3D snaps into its dock");
    check(stack.bestPort(mesh, meshManager) == EffectPorts::Main, "a mesh dropped on a manager takes slot 1");
    check(recipeAt(0) && recipeAt(0)->hash == plainHash, "unconnected managers change nothing");

    // Mesh Manager: its meshes are added with the override; a hidden slot
    // and the same node elsewhere keep their own values.
    const int cube = add("scene3d.mesh");
    const int hidden = add("scene3d.mesh");
    require(stack.connect(meshManager, render, EffectPorts::MeshDock) && stack.connect(cube, meshManager, 0) &&
                stack.connect(mesh, meshManager, 1) && stack.connect(hidden, meshManager, 2),
            "Mesh Manager docks");
    setValue(meshManager, MeshManagerShading, 2.0F);       // Unlit
    setValue(meshManager, MeshManagerVisible + 2, 0.0F);   // slot 3 hidden
    {
        const std::shared_ptr<const SceneRecipe> recipe = recipeAt(0);
        require(recipe != nullptr, "scene with a Mesh Manager");
        std::string error;
        int meshes = 0;
        int unlit = 0;
        bool hiddenSeen = false;
        for (const SceneRecipeNode& row : recipe->nodes) {
            if (row.op == SceneOp::Mesh) {
                ++meshes;
                unlit += static_cast<int>(row.values[MeshUnlit]) == static_cast<int>(SurfaceShading::Unlit) ? 1 : 0;
                hiddenSeen = hiddenSeen || row.graphNode == hidden;
            }
        }
        check(recipe->validate(&error) && meshes == 3 && unlit == 2 && !hiddenSeen,
              "the scene mesh plus two managed meshes, both unlit, the hidden one left out");
        check(recipe->nodes.back().op == SceneOp::Merge, "managed meshes are merged in, root last");
        const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets, SceneImportOptions());
        check(evaluation.scene->meshes.size() == 3, "three meshes are rendered");
    }
    // Scene open: a docked Mesh Manager stands in for it.
    stack.disconnect(render, EffectPorts::Main);
    check(stack.isConnected() && recipeAt(0), "a Mesh Manager alone feeds Render 3D");
    stack.disconnect(render, EffectPorts::MeshDock);
    int open = -1;
    check(!stack.isConnected() && stack.outputState(&open) == EffectStack::OutputState::InputOpen && open == render,
          "neither Scene nor Mesh Manager: Render 3D reports its open input");
    require(stack.connect(mesh, render) && stack.connect(meshManager, render, EffectPorts::MeshDock),
            "reconnected");

    // Light Manager: lights scaled by the master intensity.
    require(stack.connect(lightManager, render, EffectPorts::LightDock) && stack.connect(light, lightManager, 0),
            "Light Manager docks");
    setValue(lightManager, LightManagerIntensity, 4.0F);
    {
        const std::shared_ptr<const SceneRecipe> recipe = recipeAt(0);
        require(recipe != nullptr, "scene with a Light Manager");
        const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets, SceneImportOptions());
        check(evaluation.scene->lights.size() == 1 && near(evaluation.scene->lights[0].intensity, 4.0F),
              "the managed light renders with the master intensity");
    }

    // Camera Manager: A films 0..9, B 20..29, 10..19 is a gap.
    setValue(cameraA, FocalLength, 24.0F);
    setValue(cameraB, FocalLength, 85.0F);
    require(stack.connect(cameraManager, render, EffectPorts::CameraDock) && stack.connect(cameraA, cameraManager, 0) &&
                stack.connect(cameraB, cameraManager, 1),
            "Camera Manager docks");
    setValue(cameraManager, cameraSlotValue(0, CameraSlotEnd), 9.0F);
    setValue(cameraManager, cameraSlotValue(1, CameraSlotStart), 20.0F);
    setValue(cameraManager, cameraSlotValue(1, CameraSlotEnd), 29.0F);
    check(stack.isTimeDependent(), "a docked Camera Manager makes the graph frame dependent");
    const auto activeFocal = [&](qint64 frame) {
        const std::shared_ptr<const SceneRecipe> recipe = recipeAt(frame);
        if (!recipe) {
            return -1.0F;
        }
        const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets, SceneImportOptions());
        const Scene3D& scene = *evaluation.scene;
        if (scene.activeCamera < 0) {
            return 0.0F;
        }
        return scene.cameras[static_cast<std::size_t>(scene.payload[static_cast<std::size_t>(scene.activeCamera)])]
            .focalLengthMm;
    };
    check(near(activeFocal(5), 24.0F) && near(activeFocal(25), 85.0F), "each range films with its camera");
    // An inactive camera stays out of the recipe: animating it leaves the
    // hash (the render cache key) alone.
    {
        EffectInstance animated = instance(cameraB);
        animated.animation.setKey(FocalLength, 0, 50.0F);
        animated.animation.setKey(FocalLength, 100, 150.0F);
        stack.setNodeData(stack.indexOfNode(cameraB), animated.values, animated.animation, nullptr);
        const std::shared_ptr<const SceneRecipe> five = recipeAt(5);
        const std::shared_ptr<const SceneRecipe> six = recipeAt(6);
        check(five && six && five->hash == six->hash, "an unused animated camera does not change the hash");
        int cameraRows = 0;
        for (const SceneRecipeNode& row : five->nodes) {
            cameraRows += row.op == SceneOp::Camera ? 1 : 0;
        }
        check(cameraRows == 1 && five->nodes.back().op == SceneOp::Merge &&
                  near(five->nodes.back().values[MergeCamera], 1.0F),
              "only the active camera enters the recipe, as the camera that renders");
    }
    testManyMeshes();
    // The gap: no picture at all, not even the background.
    {
        const EffectChain gap = stack.chain(at(15));
        check(gap.media().empty() && gap == EffectChain::blank(),
              "a camera gap renders nothing (transparent), no fallback camera");
        // The 3D view stays usable: the scene without a managed camera.
        const std::shared_ptr<const SceneRecipe> viewed = stack.sceneAtOutput(at(15));
        const bool managedCamera = viewed && std::any_of(viewed->nodes.begin(), viewed->nodes.end(), [](const SceneRecipeNode& row) {
            return row.op == SceneOp::Camera;
        });
        check(viewed && !managedCamera && stack.sceneAtOutput(at(5)),
              "in a gap the 3D view keeps the scene (no managed camera); the 2D picture stays empty");
    }
    // Profile of slot 1 overrides the filmback of camera A.
    setValue(cameraManager, cameraSlotValue(0, CameraSlotProfile), 1.0F); // Full Frame
    setValue(cameraA, FilmbackWidth, 10.0F);
    {
        const std::shared_ptr<const SceneRecipe> recipe = recipeAt(5);
        bool overridden = false;
        for (const SceneRecipeNode& row : recipe ? recipe->nodes : std::vector<SceneRecipeNode>{}) {
            overridden = overridden || (row.op == SceneOp::Camera && row.graphNode == cameraA &&
                                        near(row.values[FilmbackWidth], 36.0F));
        }
        check(overridden && near(instance(cameraA).values[FilmbackWidth], 10.0F),
              "the slot profile applies in the recipe; the Camera 3D node keeps its values");
    }
    // Project JSON keeps the docks.
    {
        const EffectStack restored = EffectStack::fromJson(stack.toJson());
        const EffectChain chain = restored.chain(at(5));
        check(restored == stack && chain.media().size() == 1 && chain.media()[0].scene->hash == recipeAt(5)->hash,
              "docks survive the project JSON round trip");
    }
    // Bypassed Camera Manager: ignored, the gap is gone.
    stack.setEnabled(stack.indexOfNode(cameraManager), false);
    check(recipeAt(15) != nullptr, "a bypassed Camera Manager is ignored");
    stack.setEnabled(stack.indexOfNode(cameraManager), true);
    // Removing a manager frees its dock.
    stack.remove(stack.indexOfNode(cameraManager));
    check(instance(render).inputAt(EffectPorts::CameraDock) == EffectStack::Unconnected && recipeAt(15) != nullptr,
          "removing the Camera Manager frees the dock");
    std::printf("managers: rules, docks, recipe, gaps, profiles ok\n");
}
} // namespace

// Lens distortion (Camera Tracker (3D) lens in Render 3D): the model, the
// overscan, the LensDistort kernel (CPU reference) and the Render 3D graph.
void testLensDistortion() {
    // The model: undistort inverts distort; barrel needs an overscan, a
    // pincushion and a pinhole none.
    const LensDistortion barrel{-0.12F, 0.02F, 0.001F, -0.0005F};
    double inverse = 0.0;
    for (double x = -0.7; x <= 0.7; x += 0.1) {
        for (double y = -0.4; y <= 0.4; y += 0.1) {
            double xd = 0.0;
            double yd = 0.0;
            double ux = 0.0;
            double uy = 0.0;
            barrel.distort(x, y, &xd, &yd);
            barrel.undistort(xd, yd, &ux, &uy);
            inverse = std::max({inverse, std::abs(ux - x), std::abs(uy - y)});
        }
    }
    check(inverse < 1e-6, QStringLiteral("undistort inverts distort (%1)").arg(inverse));
    constexpr float SlopeRight = 0.6F;
    constexpr float SlopeTop = 0.3375F;
    const float overscan = barrel.overscan(SlopeRight, SlopeTop);
    double reach = 0.0;
    for (const double nx : {-1.0, 1.0}) {
        for (double ny = -1.0; ny <= 1.0; ny += 0.125) {
            double x = 0.0;
            double y = 0.0;
            barrel.undistort(nx * SlopeRight, ny * SlopeTop, &x, &y);
            reach = std::max({reach, std::abs(x) / (SlopeRight * overscan), std::abs(y) / (SlopeTop * overscan)});
        }
    }
    check(overscan > 1.01F && overscan < LensDistortion::MaximumOverscan && reach <= 1.0,
          QStringLiteral("barrel: overscan %1 covers the whole picture edge (%2)").arg(overscan).arg(reach));
    check(LensDistortion{0.1F, 0.0F, 0.0F, 0.0F}.overscan(SlopeRight, SlopeTop) == 1.0F &&
              LensDistortion().overscan(SlopeRight, SlopeTop) == 1.0F,
          "pincushion and pinhole need no overscan");

    // The kernel: a ramp (r = u, g = v of the render) read where the lens says.
    QImage ramp(96, 54, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < ramp.height(); ++y) {
        auto* row = reinterpret_cast<float*>(ramp.scanLine(y));
        for (int x = 0; x < ramp.width(); ++x) {
            row[4 * x] = (x + 0.5F) / static_cast<float>(ramp.width());
            row[4 * x + 1] = (y + 0.5F) / static_cast<float>(ramp.height());
            row[4 * x + 2] = 0.0F;
            row[4 * x + 3] = 1.0F;
        }
    }
    EffectChain lens;
    require(lens.appendLensDistortion(barrel.coefficients(), SlopeRight, SlopeTop, overscan, 0), "LensDistort pass");
    const QImage distorted = lens.applyReference(ramp);
    double worst = 0.0;
    float coverage = 1.0F;
    for (int y = 0; y < ramp.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(distorted.constScanLine(y));
        for (int x = 0; x < ramp.width(); ++x) {
            double ux = 0.0;
            double uy = 0.0;
            barrel.undistort(((x + 0.5) / ramp.width() * 2.0 - 1.0) * SlopeRight,
                             ((y + 0.5) / ramp.height() * 2.0 - 1.0) * SlopeTop, &ux, &uy);
            const double u = (ux / (SlopeRight * overscan) + 1.0) * 0.5;
            const double v = (uy / (SlopeTop * overscan) + 1.0) * 0.5;
            worst = std::max({worst, std::abs(row[4 * x] - u), std::abs(row[4 * x + 1] - v)});
            coverage = std::min(coverage, row[4 * x + 3]);
        }
    }
    check(worst < 2e-4 && coverage > 0.999F,
          QStringLiteral("LensDistort reads each pixel's undistorted ray (%1), no empty border").arg(worst));
    EffectChain pinhole;
    check(pinhole.appendLensDistortion({0.0F, 0.0F, 0.0F, 0.0F}, SlopeRight, SlopeTop, 1.0F) &&
              pinhole.passes().empty(),
          "no distortion: no pass");
    check(lens.simplified().passes().front().parameters[LensProgram::Filter] == 2.0F, "the Simplified viewer samples it cheaply");

    // Render 3D: a camera with distortion renders overscanned and is
    // distorted back, before it goes over the background; without
    // distortion nothing changes (no pass, same hash).
    static SceneAssetCache assets;
    auto host = std::make_shared<SceneHost>();
    host->evaluate = [](const SceneRecipe& recipe) { return evaluateRecipe(recipe, assets, SceneImportOptions()); };
    SceneHost::setShared(host);
    EffectContext context;
    context.totalFrames = 10;
    context.pictureAspect = 16.0F / 9.0F;
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int mesh = add("scene3d.mesh");
    const int camera = add("scene3d.camera");
    const int merge = add("scene3d.merge");
    const int render = add("scene3d.render");
    require(stack.connect(mesh, merge) && stack.connect(camera, merge, EffectPorts::Second) &&
                stack.connect(merge, render) && stack.connect(EffectStack::MediaIn, render, EffectPorts::Second) &&
                stack.connect(render, EffectStack::MediaOut),
            "Mesh + Camera -> Merge -> Render 3D over Media In");
    const auto setCamera = [&](int valueIndex, float value) {
        const int index = stack.indexOfNode(camera);
        std::vector<float> values = stack.instances()[static_cast<std::size_t>(index)].values;
        values[static_cast<std::size_t>(valueIndex)] = value;
        stack.setValues(index, std::move(values));
    };
    setCamera(SceneValues::TranslateZ, 5.0F);
    // The merge renders through its second input's camera.
    {
        const int index = stack.indexOfNode(merge);
        std::vector<float> values = stack.instances()[static_cast<std::size_t>(index)].values;
        values[SceneValues::MergeCamera] = 1.0F;
        stack.setValues(index, std::move(values));
    }
    const EffectChain plain = stack.chain(context);
    require(plain.media().size() == 1 && plain.media()[0].scene, "a render slot");
    const std::uint64_t plainHash = plain.media()[0].scene->hash;
    check(firstIndexOf(kernelsOf(plain), EffectKernel::LensDistort) < 0 && plain.media()[0].scene->overscan == 1.0F,
          "a pinhole camera: no LensDistort pass, no overscan");

    setCamera(CameraLensValues::Mode, static_cast<float>(CameraLensValues::Manual));
    setCamera(CameraLensValues::K1, -0.12F);
    const EffectChain distortedChain = stack.chain(context);
    const std::vector<EffectKernel> kernels = kernelsOf(distortedChain);
    const int lensPass = firstIndexOf(kernels, EffectKernel::LensDistort);
    require(distortedChain.media().size() == 1 && distortedChain.media()[0].scene && lensPass >= 0,
            "a distorted camera adds a LensDistort pass");
    const SceneRecipe& overscanned = *distortedChain.media()[0].scene;
    const EffectPass& pass = distortedChain.passes()[static_cast<std::size_t>(lensPass)];
    CameraOptics optics;
    const FrustumSlope slope = frustumSlope(optics, 1600, 900);
    check(overscanned.overscan > 1.0F && overscanned.hash != plainHash &&
              std::abs(pass.parameters[LensProgram::ReadAcross] * slope.right * overscanned.overscan - 0.5F) < 1e-5F &&
              pass.parameters[LensProgram::K1] == -0.12F &&
              std::abs(pass.parameters[LensProgram::AcrossShift] + slope.right) < 1e-5F &&
              std::abs(pass.parameters[LensProgram::DownShift] + slope.top) < 1e-4F,
          QStringLiteral("the render is overscanned (%1) and distorted with the camera's lens and slopes")
              .arg(overscanned.overscan));
    check(firstIndexOf(kernels, EffectKernel::MediaSource) < lensPass &&
              firstIndexOf(kernels, EffectKernel::Merge) > lensPass,
          "the render is distorted before it goes over the background (the plate is not distorted again)");
    // The overscanned camera: the gate grows, the focal length stays.
    const SceneEvaluation evaluation = evaluateRecipe(overscanned, assets, SceneImportOptions());
    const Scene3D& scene = *evaluation.scene;
    require(scene.activeCamera >= 0, "the camera renders");
    const CameraOptics& wide = scene.cameras[static_cast<std::size_t>(scene.payload[static_cast<std::size_t>(scene.activeCamera)])];
    check(std::abs(wide.filmbackWidthMm - 36.0F * overscanned.overscan) < 1e-4F && wide.focalLengthMm == 35.0F &&
              wide.distortion.k1 == -0.12F,
          "overscan widens the active camera's gate");
    // Off: a pinhole again, the old hash.
    setCamera(CameraLensValues::Mode, static_cast<float>(CameraLensValues::Off));
    const EffectChain off = stack.chain(context);
    check(off.media().size() == 1 && off.media()[0].scene->hash == plainHash &&
              firstIndexOf(kernelsOf(off), EffectKernel::LensDistort) < 0,
          "Lens Distortion Off: the pinhole render and its hash");
    SceneHost::setShared(nullptr);
}

int main() {
    testMatrices();
    testCamera();
    testMeshes();
    testSceneTables();
    testMerge();
    testConventions();
    testObj();
    testUsd();
    testAssetCache();
    testRecipeAndEvaluator();
    testFrameData();
    testRenderCache();
    testGraphCompile();
    testInertia();
    testCards();
    testOrbitCamera();
    testGizmos();
    testCreaseNormals();
    testRayPicking();
    testSimplifiedChain();
    testManagerRules();
    testManagersInGraph();
    testLensDistortion();
    return fxtest::finish("scene3d_tests");
}
