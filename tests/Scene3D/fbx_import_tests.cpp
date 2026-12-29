// FBX (built with FX_UFBX_ROOT): takes, materials and their pictures out of a small file
// written here.

#include "Support/TestCheck.h"

#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Import/SceneImporter.h"

#include <cmath>
#include <filesystem>
#include <fstream>

using fxtest::check;
using fxtest::require;

namespace {

namespace fs = std::filesystem;

bool near(float a, float b, float tolerance = 1e-3F) { return std::fabs(a - b) <= tolerance; }

constexpr const char* Second = "46186158000"; // in the ticks of the format

// Moves "Mover" along X by `centimetres` in a second.
std::string take(int id, const char* name, int centimetres) {
    const auto text = [id](int add) { return std::to_string(id + add); };
    return "AnimationStack: " + text(0) + ", \"AnimStack::" + name + "\", \"\" {\nProperties70: {\nP: \"LocalStart\", \"KTime\", \"Time\", \"\",0\nP: \"LocalStop\", \"KTime\", \"Time\", \"\"," + Second +
           "\nP: \"ReferenceStop\", \"KTime\", \"Time\", \"\"," + Second + "\n}\n}\nAnimationLayer: " + text(1) + ", \"AnimLayer::Base\", \"\" {\n}\nAnimationCurveNode: " + text(2) +
           ", \"AnimCurveNode::T\", \"\" {\nProperties70: {\nP: \"d|X\", \"Number\", \"\", \"A\",0\nP: \"d|Y\", \"Number\", \"\", \"A\",0\nP: \"d|Z\", \"Number\", \"\", \"A\",0\n}\n}\n"
           "AnimationCurve: " + text(3) + ", \"AnimCurve::\", \"\" {\nDefault: 0\nKeyVer: 4008\nKeyTime: *2 {\na: 0," + Second + "\n}\nKeyValueFloat: *2 {\na: 0," +
           std::to_string(centimetres) + "\n}\nKeyAttrFlags: *1 {\na: 4\n}\nKeyAttrDataFloat: *4 {\na: 0,0,0,0\n}\nKeyAttrRefCount: *1 {\na: 2\n}\n}\n";
}
std::string links(int id) {
    const auto text = [id](int add) { return std::to_string(id + add); };
    return "C: \"OO\"," + text(1) + "," + text(0) + "\nC: \"OO\"," + text(2) + "," + text(1) + "\nC: \"OP\"," + text(2) + ",200, \"Lcl Translation\"\nC: \"OP\"," + text(3) + "," + text(2) + ", \"d|X\"\n";
}

fs::path write(const fs::path& folder) {
    const fs::path path = folder / "takes.fbx";
    std::ofstream out(path, std::ios::binary);
    out << "; FBX 7.4.0 project file\nFBXHeaderExtension:  {\nFBXVersion: 7400\n}\nGlobalSettings:  {\nVersion: 1000\nProperties70:  {\n"
           "P: \"UpAxis\", \"int\", \"Integer\", \"\",1\nP: \"UpAxisSign\", \"int\", \"Integer\", \"\",1\nP: \"FrontAxis\", \"int\", \"Integer\", \"\",2\n"
           "P: \"FrontAxisSign\", \"int\", \"Integer\", \"\",1\nP: \"CoordAxis\", \"int\", \"Integer\", \"\",0\nP: \"CoordAxisSign\", \"int\", \"Integer\", \"\",1\n"
           "P: \"UnitScaleFactor\", \"double\", \"Number\", \"\",1\nP: \"TimeMode\", \"enum\", \"\", \"\",11\n}\n}\nObjects:  {\n"
           "Geometry: 100, \"Geometry::Quad\", \"Mesh\" {\nVertices: *18 {\na: -100,-100,0,0,-100,0,0,100,0,-100,100,0,100,-100,0,100,100,0\n}\n"
           "PolygonVertexIndex: *8 {\na: 0,1,2,-4,1,4,5,-3\n}\nGeometryVersion: 124\n"
           "LayerElementMaterial: 0 {\nVersion: 101\nName: \"\"\nMappingInformationType: \"ByPolygon\"\nReferenceInformationType: \"IndexToDirect\"\nMaterials: *2 {\na: 0,1\n}\n}\n"
           "Layer: 0 {\nVersion: 100\nLayerElement:  {\nType: \"LayerElementMaterial\"\nTypedIndex: 0\n}\n}\n}\n"
           "Model: 200, \"Model::Mover\", \"Mesh\" {\nVersion: 232\n}\n"
           "Material: 300, \"Material::Red\", \"\" {\nVersion: 102\nShadingModel: \"phong\"\nProperties70:  {\nP: \"DiffuseColor\", \"Color\", \"\", \"A\",1,0,0\n}\n}\n"
           "Material: 301, \"Material::Worn\", \"\" {\nVersion: 102\nShadingModel: \"phong\"\nProperties70:  {\nP: \"DiffuseColor\", \"Color\", \"\", \"A\",0.5,0.5,0.5\n}\n}\n"
           "Texture: 310, \"Texture::Wood\", \"\" {\nType: \"TextureVideoClip\"\nVersion: 202\nFileName: \"D:\\\\gone\\\\wood.png\"\nRelativeFilename: \"wood.png\"\n}\n"
        << take(400, "Walk", 100) << take(500, "Run", 500)
        << "}\nConnections:  {\nC: \"OO\",200,0\nC: \"OO\",100,200\nC: \"OO\",300,200\nC: \"OO\",301,200\nC: \"OP\",310,301, \"DiffuseColor\"\n"
        << links(400) << links(500) << "}\n";
    return path;
}

float xAt(SceneAssetCache& cache, const fs::path& path, int number, double frame) {
    SceneImportOptions options;
    options.take = number;
    const SceneAsset asset = cache.load(path, options, frame);
    require(asset.scene != nullptr, QString::fromStdString(asset.error));
    const std::int32_t row = asset.scene->find("Mover");
    require(row >= 0, "the mover");
    return transformPoint(evaluateWorld(*asset.scene)[static_cast<std::size_t>(row)], {}).x;
}

} // namespace

int main() {
    const fs::path folder = fs::temp_directory_path() / "fx_fbx_import_tests";
    fs::create_directories(folder);
    std::ofstream(folder / "wood.png") << "picture";
    const fs::path path = write(folder);
    const SceneImportResult result = SceneImporterRegistry::instance().import(path, {});
    require(result.ok(), QString::fromStdString(result.error));
    std::string reason;
    check(result.scene.validate(&reason), QString::fromStdString(reason));
    require(result.scene.meshes.size() == 1 && result.scene.parts[0].size() == 2, "a material for each part");
    check(near(result.scene.meshes[0]->boundsMax.x, 1.0F) && result.scene.meshes[0]->triangleCount() == 4, "centimetres become metres");
    check(result.scene.meshes[0]->vertexCount() == 6, "corners that are the same are one vertex");
    check(near(result.scene.parts[0][0].baseColor[0], 1.0F) && near(result.scene.parts[0][0].baseColor[1], 0.0F), "its colour");
    const std::int32_t wood = rowOfFile(result.scene.parts[0][1].texture(TextureSlot::BaseColor));
    require(wood == 0, "the picture of the second material");
    check(fs::exists(fs::u8path(result.scene.files[0].path)), "found beside the file: " + QString::fromStdString(result.scene.files[0].path));
    require(result.animation != nullptr, "it moves");
    check(near(static_cast<float>(result.animation->last()), 24.0F), QStringLiteral("a second at 24 frames: %1").arg(result.animation->last()));
    SceneAssetCache cache;
    check(near(xAt(cache, path, 1, 12.0), 0.5F) && near(xAt(cache, path, 1, 100.0), 1.0F), QStringLiteral("the first take: %1 m").arg(xAt(cache, path, 1, 12.0)));
    check(near(xAt(cache, path, 2, 12.0), 2.5F) && near(xAt(cache, path, 2, 0.0), 0.0F), "the second one");
    SceneImportOptions third;
    third.take = 3;
    const SceneAsset asset = cache.load(path, third, 0.0);
    check(asset.scene && asset.warnings.size() == 1 && asset.warnings[0].find("2 Run") != std::string::npos, "one that is not there says which are");
    fs::remove_all(folder);
    return fxtest::finish("fbx_import_tests");
}
