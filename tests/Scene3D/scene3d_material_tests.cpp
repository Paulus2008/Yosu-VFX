// Materials out of files: what .mtl and UsdPreviewSurface say arrives in the scene and in
// the picture; every file a scene is made of is watched, and only changes count.

#include "Support/GraphBuild.h"
#include "Support/SceneStage.h"
#include "Support/TestCheck.h"

#include "backend/Effects/Stack/EffectStack.h"
#include "backend/RenderCore/Scene3D/SceneFilePictures.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Import/FileSet.h"
#include "backend/Scene3D/Import/MaterialLibrary.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Import/SceneImporter.h"
#include "backend/Scene3D/Model/Merge3D.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

using fxtest::check;
using fxtest::Pixel;
using fxtest::require;

namespace {

namespace fs = std::filesystem;

bool near(float a, float b, float tolerance = 1e-3F) { return std::fabs(a - b) <= tolerance; }
QString text(const Pixel& p) { return QStringLiteral("(%1, %2, %3, %4)").arg(p[0]).arg(p[1]).arg(p[2]).arg(p[3]); }

class Folder final {
public:
    Folder() { require(dir_.isValid(), "temporary folder"); }
    fs::path operator/(const char* name) const { return fs::u8path(dir_.path().toStdString()) / fs::u8path(name); }
    fs::path write(const char* name, const std::string& content) const {
        const fs::path path = *this / name;
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << content;
        require(static_cast<bool>(out.flush()), QStringLiteral("write %1").arg(QString::fromUtf8(name)));
        return path;
    }
    fs::path picture(const char* name, QColor color, int size = 4) const {
        QImage image(size, size, QImage::Format_RGBA8888);
        image.fill(color);
        const fs::path path = *this / name;
        fs::create_directories(path.parent_path());
        require(image.save(QString::fromStdString(path.u8string())), QStringLiteral("save %1").arg(QString::fromUtf8(name)));
        return path;
    }

private:
    QTemporaryDir dir_;
};

// Two quads in one object, left "one" and right "two", facing +Z.
const char* const Quads = "mtllib two parts.mtl\no Pair\nv -1 -1 0\nv 0 -1 0\nv 0 1 0\nv -1 1 0\nv 1 -1 0\nv 1 1 0\n"
                          "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\n"
                          "usemtl one\nf 1/1/1 2/2/1 3/3/1 4/4/1\nusemtl two\nf 2/1/1 5/2/1 6/3/1 3/4/1\n";

void testHash() {
    const auto of = [](const std::string& text) { return xxHash64(text.data(), text.size()); };
    check(of("") == 0xEF46DB3751D8E999ULL && of("a") == 0xD24EC4F1A98C6E5BULL && of("abc") == 0x44BC2CF5AD770999ULL &&
              of("Nobody inspects the spammish repetition") == 0xFBCEA83C8A378BF1ULL,
          "XXH64 gives the published values");
}

void testFileSet() {
    const Folder folder;
    const fs::path one = folder.write("one.txt", "same size A");
    const fs::path two = folder / "two.txt"; // comes later
    FileSet files({one, two});
    const std::uint64_t first = files.version();
    check(first != 0 && files.version() == first, "nothing changes: the same");
    fs::last_write_time(one, fs::last_write_time(one) + std::chrono::hours(1));
    check(files.version() == first, "a new time alone is no change");
    folder.write("one.txt", "same size B");
    fs::last_write_time(one, fs::last_write_time(one) + std::chrono::hours(2));
    const std::uint64_t second = files.version();
    check(second != first, "another content of the same size is one");
    const auto stamp = fs::last_write_time(one);
    folder.write("one.txt", "same size C");
    fs::last_write_time(one, stamp);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    check(files.version() != second, "even with the same time, a second later");
    const std::uint64_t third = files.version();
    folder.write("two.txt", "x");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    check(files.version() != third, "a missing file that appears");
    fs::remove(one);
    check(files.version() == 0, "without the first there is nothing");
}

void testLibrary() {
    const Folder folder;
    folder.picture("maps/a wood.png", Qt::red);
    folder.write("two parts.mtl", "# comment\r\nnewmtl one\r\nKd 0.25 0.5 0.75\r\nKe 2 0 0\r\nPr 0.3\r\nPm 1\r\nTr 0.25\r\n"
                                  "newmtl two\nKd 0.1 0.1 0.1\nNs 30\nmap_Kd -s 2 2 1 -o 0.5 maps\\a wood.png\nmap_Bump -bm 3 bump.png\nmap_d mask.png\nmap_Pr -imfchan b rough.png\n");
    const SceneImportResult result = SceneImporterRegistry::instance().import(folder.write("quads.obj", Quads), {});
    require(result.ok(), QString::fromStdString(result.error));
    const Scene3D& scene = result.scene;
    std::string reason;
    check(scene.validate(&reason), QString::fromStdString(reason));
    require(scene.parts.size() == 1 && scene.parts[0].size() == 2, "a material for each part");
    const SurfaceMaterial& one = scene.parts[0][0];
    const SurfaceMaterial& two = scene.parts[0][1];
    check(near(one.baseColor[2], 0.75F) && near(one.emission[0], 2.0F) && near(one.roughness, 0.3F) && near(one.metallic, 1.0F) &&
              near(one.opacity, 0.75F) && one.alpha == SurfaceAlpha::Blend,
          "the values of a PBR material");
    check(near(two.roughness, 1.0F) && near(two.baseColor[0], 1.0F), "a picture takes the place of the value");
    MaterialLibrary library;
    Scene3D unused;
    require(library.read(folder.write("shiny.mtl", "newmtl old school\nNs 30\nd 1\n"), &unused) && library.find("old school"), "names hold spaces");
    check(near(library.find("old school")->roughness, 0.5F) && library.find("old school")->alpha == SurfaceAlpha::Opaque, "Ns 30 is a roughness of 0.5");
    const auto fileOf = [&](TextureSlot slot) {
        const std::int32_t row = rowOfFile(two.texture(slot));
        require(row >= 0, "the slot has a file");
        return scene.files[static_cast<std::size_t>(row)];
    };
    const SceneFile base = fileOf(TextureSlot::BaseColor);
    check(fs::u8path(base.path) == (folder / "maps/a wood.png").lexically_normal() && fs::u8path(base.alpha) == (folder / "mask.png").lexically_normal() && !base.data,
          "options are skipped, names hold spaces and backslashes: " + QString::fromStdString(base.path));
    const SceneFile bump = fileOf(TextureSlot::Normal);
    check(near(bump.relief, 3.0F) && bump.data && bump.normals, "heights with their strength");
    check(fileOf(TextureSlot::Roughness).channel == 2, "the channel that counts");
    check(result.files.size() >= 5, QStringLiteral("library and pictures are watched: %1").arg(result.files.size()));

    // Two scenes with files of their own in one.
    const Scene3D both = mergeScenes({{&scene, Mat4::identity(), {}}, {&scene, Mat4::identity(), {}}});
    check(both.validate(&reason), QString::fromStdString(reason));
    const std::int32_t moved = rowOfFile(both.parts[1][1].texture(TextureSlot::Normal));
    require(moved >= 0 && static_cast<std::size_t>(moved) < both.files.size(), "the merged scene knows the file");
    check(both.files[static_cast<std::size_t>(moved)] == bump, "merging keeps every material with its file");
}

void testPictures() {
    const Folder folder;
    SceneFile file;
    file.path = folder.picture("red.png", QColor(255, 0, 0)).u8string();
    file.alpha = folder.picture("half.png", QColor(128, 128, 128), 2).u8string();
    const auto pixel = [](const SceneFile& f, int x, int y) {
        const SceneFilePictures::Picture picture = SceneFilePictures::read(f);
        require(picture.frame != nullptr, picture.error);
        return picture.frame->toCpuImage().pixelColor(x, y);
    };
    check(pixel(file, 1, 1).red() == 255 && std::abs(pixel(file, 1, 1).alpha() - 128) <= 1, "opacity out of another file");
    QImage ramp(16, 16, QImage::Format_RGBA8888);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            ramp.setPixelColor(x, y, QColor(10 * x, 10 * x, 10 * x));
        }
    }
    require(ramp.save(QString::fromStdString((folder / "ramp.png").u8string())), "ramp");
    SceneFile heights;
    heights.path = (folder / "ramp.png").u8string();
    heights.relief = 1.0F;
    heights.data = heights.normals = true;
    const QColor slope = pixel(heights, 8, 8);
    check(slope.redF() < 0.49 && std::fabs(slope.greenF() - 0.5) < 0.01 && slope.blueF() > 0.9, "heights that rise to the right lean to the left");
    heights.path = folder.picture("normal.png", QColor(200, 128, 220)).u8string();
    check(pixel(heights, 0, 0).red() == 200, "normals under the name of bumps stay as they are");
    SceneFile lost;
    lost.path = (folder / "lost.png").u8string();
    check(!SceneFilePictures::read(lost).frame && !SceneFilePictures::read(lost).error.isEmpty(), "a missing file says so");
}

const char* const Stage_ = "#usda 1.0\n(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n";

std::string preview(const char* name, const std::string& inputs) {
    return std::string("    def Material \"") + name + "\"\n    {\n        token outputs:surface.connect = </World/" + name +
           "/Surface.outputs:surface>\n        def Shader \"Surface\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n" + inputs +
           "            token outputs:surface\n        }\n";
}

void testUsdMaterials() {
    if (!SceneImporterRegistry::instance().forPath("a.usda")->available()) {
        std::printf("OpenUSD not built in: its materials are not tested\n");
        return;
    }
    const Folder folder;
    folder.picture("tex/wood.png", Qt::green);
    folder.write("mesh.usda",
                 std::string(Stage_) +
                     "def Xform \"World\"\n{\n    def Mesh \"Pair\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                     "        int[] faceVertexCounts = [4, 4, 4]\n        int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 5, 2, 0, 1, 2, 3]\n"
                     "        point3f[] points = [(-1, -1, 0), (0, -1, 0), (0, 1, 0), (-1, 1, 0), (1, -1, 0), (1, 1, 0)]\n"
                     "        texCoord2f[] primvars:map1 = [(0, 0), (0.5, 0), (0.5, 1), (0, 1), (1, 0), (1, 1)] (\n            interpolation = \"vertex\"\n        )\n"
                     "        rel material:binding = </World/Plain>\n"
                     "        def GeomSubset \"right\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                     "            uniform token elementType = \"face\"\n            uniform token familyName = \"materialBind\"\n            int[] indices = [1]\n"
                     "            rel material:binding = </World/Wood>\n        }\n    }\n" +
                     preview("Plain", "            color3f inputs:diffuseColor = (0.2, 0.4, 0.6)\n            float inputs:roughness = 0.25\n            float inputs:metallic = 0.5\n"
                                      "            color3f inputs:emissiveColor = (3, 0, 0)\n            float inputs:opacity = 0.5\n") +
                     "    }\n" +
                     preview("Wood", "            color3f inputs:diffuseColor.connect = </World/Wood/Tex.outputs:rgb>\n            float inputs:roughness.connect = </World/Wood/Tex.outputs:r>\n") +
                     "        def Shader \"Tex\"\n        {\n            uniform token info:id = \"UsdUVTexture\"\n            asset inputs:file = @./tex/wood.png@\n"
                     "            float2 inputs:st.connect = </World/Wood/Reader.outputs:result>\n            float3 outputs:rgb\n            float outputs:r\n        }\n"
                     "        def Shader \"Reader\"\n        {\n            uniform token info:id = \"UsdPrimvarReader_float2\"\n            string inputs:varname = \"map1\"\n            float2 outputs:result\n        }\n    }\n}\n");
    folder.write("middle.usda", std::string(Stage_) + "def \"World\" (\n    payload = @./mesh.usda@</World>\n)\n{\n}\n");
    const fs::path root = folder.write("root.usda", "#usda 1.0\n(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n    subLayers = [@./middle.usda@]\n)\n");
    const SceneImportResult result = SceneImporterRegistry::instance().import(root, {});
    require(result.ok(), QString::fromStdString(result.error));
    std::string reason;
    check(result.scene.validate(&reason), QString::fromStdString(reason));
    require(result.scene.meshes.size() == 1 && result.scene.parts[0].size() == 2, "the subset is a part of its own");
    const MeshData& mesh = *result.scene.meshes[0];
    check(mesh.subMeshes[0].indexCount == 12 && mesh.subMeshes[1].indexCount == 6 && mesh.indices.size() == 18, "faces of one material follow each other");
    check(!mesh.uvs.empty(), "the uv set the pictures name");
    const SurfaceMaterial& plain = result.scene.parts[0][0];
    const SurfaceMaterial& wood = result.scene.parts[0][1];
    check(near(plain.baseColor[1], 0.4F) && near(plain.roughness, 0.25F) && near(plain.metallic, 0.5F) && near(plain.emission[0], 3.0F) &&
              near(plain.opacity, 0.5F) && plain.alpha == SurfaceAlpha::Blend,
          "the values of a preview surface");
    const std::int32_t base = rowOfFile(wood.texture(TextureSlot::BaseColor));
    const std::int32_t rough = rowOfFile(wood.texture(TextureSlot::Roughness));
    require(base >= 0 && rough >= 0, "pictures of the preview surface");
    check(fs::equivalent(fs::u8path(result.scene.files[static_cast<std::size_t>(base)].path), folder / "tex/wood.png") &&
              result.scene.files[static_cast<std::size_t>(rough)].channel == 0 && result.scene.files[static_cast<std::size_t>(rough)].data,
          "resolved beside the layer that names it; the channel of the output");

    // Payload in a sublayer and its picture: a change of either is seen, and read anew.
    SceneAssetCache cache;
    const SceneAsset first = cache.load(root, {});
    require(first.scene != nullptr, QString::fromStdString(first.error));
    check(cache.load(root, {}).scene == first.scene && cache.importCount() == 1, "unchanged");
    std::ifstream in(folder / "mesh.usda", std::ios::binary);
    std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const std::string::size_type at = source.find("(0.2, 0.4, 0.6)");
    source.replace(at, 15, "(0.2, 0.9, 0.6)");
    folder.write("mesh.usda", source);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const SceneAsset second = cache.load(root, {});
    require(second.scene != nullptr, QString::fromStdString(second.error));
    check(second.version != first.version && near(second.scene->parts[0][0].baseColor[1], 0.9F), "a changed payload of a sublayer is read again");
    folder.picture("tex/wood.png", Qt::blue);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const SceneAsset third = cache.load(root, {});
    check(third.version != second.version && third.scene->files[static_cast<std::size_t>(base)].version != second.scene->files[static_cast<std::size_t>(base)].version,
          "and a changed picture");
}

void testNode() {
    const Folder folder;
    folder.write("two parts.mtl", "newmtl one\nKd 1 0 0\nnewmtl two\nKd 0 1 0\n");
    const fs::path path = folder.write("quads.obj", Quads);
    SceneAssetCache assets;
    SceneRecipeNode mesh;
    mesh.op = SceneOp::Mesh;
    mesh.values = defaultValues(sceneParameters(SceneOp::Mesh));
    mesh.values[SceneValues::MeshSource] = static_cast<float>(SceneValues::MeshSourceKind::File);
    mesh.text = path.u8string();
    const auto evaluated = [&](float materials) {
        mesh.values[SceneValues::MeshMaterials] = materials;
        mesh.values[SceneValues::MeshUnlit] = static_cast<float>(SurfaceShading::Unlit);
        SceneRecipe recipe;
        recipe.add(mesh);
        recipe.finalize();
        return evaluateRecipe(recipe, assets, {});
    };
    const SceneEvaluation file = evaluated(0.0F);
    require(file.scene->parts.size() == 1 && file.scene->parts[0].size() == 2, "materials of the file");
    check(near(file.scene->parts[0][0].baseColor[0], 1.0F) && file.scene->parts[0][1].shading == SurfaceShading::Unlit,
          "colours from the file, the shading from the node");
    const SceneEvaluation own = evaluated(1.0F);
    check(own.scene->parts[0].empty() && near(own.scene->materials[0].baseColor[0], mesh.values[SceneValues::MeshColor]), "This Node: one material for all");
}

// The whole way: the node with an OBJ, its library and pictures, rendered.
void testRender(const std::shared_ptr<VulkanContext>& context) {
    const Folder folder;
    folder.picture("blue.png", QColor(0, 0, 255), 64);
    folder.write("two parts.mtl", "newmtl one\nKd 0 0 0\nKe 1 0 0\nnewmtl two\nmap_Kd blue.png\nmap_Ke blue.png\n");
    const fs::path path = folder.write("quads.obj", Quads);
    EffectStack stack;
    const auto add = [&stack](const char* id) { return stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id))); };
    const int mesh = add("scene3d.mesh");
    stack.setText(mesh, QString::fromStdString(path.u8string()));
    std::vector<float> values = stack.instances()[static_cast<std::size_t>(mesh)].values;
    values[SceneValues::MeshSource] = static_cast<float>(SceneValues::MeshSourceKind::File);
    require(stack.setValues(mesh, values), "from a file");
    const int meshNode = stack.instances()[static_cast<std::size_t>(mesh)].nodeId;
    const int render = stack.instances()[static_cast<std::size_t>(add("scene3d.render"))].nodeId;
    require(stack.connect(meshNode, render) && stack.connect(render, EffectStack::MediaOut), "graph");
    constexpr int Size = 128;
    const EffectChain chain = stack.chain(fxtest::contextOf({Size, Size}));
    require(chain.media().size() == 1 && chain.media()[0].isScene(), "one scene");
    const auto make = [&] {
        auto source = std::make_unique<SceneFrameSource>(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr),
                                                         VulkanContext::Queue::Graphics, context);
        SceneFrameSource::Settings settings;
        settings.renderSize = {Size, Size};
        source->setSettings(settings);
        return source;
    };
    const auto look = [&](SceneFrameSource& source, int x) {
        const auto frame = source.frame(chain.media()[0], {});
        require(frame != nullptr, source.lastError());
        return fxtest::pixelAt(frame->deviceImage->readback(), x, Size / 2);
    };
    const auto waits = make();
    const Pixel left = look(*waits, Size * 3 / 8);
    const Pixel right = look(*waits, Size * 5 / 8);
    check(left[0] > 0.9F && left[2] < 0.2F, "the left half glows red: " + text(left));
    check(right[2] > 0.8F && right[0] < 0.3F, "the right one wears its picture: " + text(right));
    check(waits->statistics().renders == 1, "one render, it waited for the picture");
    const ScenePictures pictures = waits->pictures(*chain.media()[0].scene, {});
    check(pictures.images.size() == waits->pictures(*chain.media()[0].scene, {}).images.size() && !pictures.images.empty() && pictures.images[0].image, "the 3D view gets them too");

    // The viewer does not wait: first without, then told.
    const auto view = make();
    std::atomic<int> ready{0};
    view->setPicturesReady([&ready] { ++ready; });
    QElapsedTimer timer;
    timer.start();
    look(*view, 0);
    while (ready == 0 && timer.elapsed() < 5000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(ready > 0, "it is told when the picture is there");
    const Pixel later = look(*view, Size * 5 / 8);
    check(later[2] > 0.8F && later[0] < 0.3F, "and shows it: " + text(later));

    // A picture painted over is seen without touching the scene.
    folder.picture("blue.png", QColor(0, 255, 0), 64);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const Pixel green = look(*waits, Size * 5 / 8);
    check(green[1] > 0.8F && green[2] < 0.25F * green[1], "a changed picture renders anew: " + text(green));
    const std::uint64_t renders = waits->statistics().renders;
    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(5));
    look(*waits, 0);
    check(waits->statistics().renders == renders, "a touched file does not");
}

void measure() {
    const Folder folder;
    std::vector<fs::path> files;
    for (int i = 0; i < 100; ++i) {
        files.push_back(folder.write(("layer" + std::to_string(i) + ".usda").c_str(), std::string(4000, static_cast<char>('a' + i % 26))));
    }
    FileSet set(files);
    set.version();
    QElapsedTimer timer;
    timer.start();
    int looks = 0;
    for (; timer.elapsed() < 500; ++looks) {
        set.version();
    }
    std::printf("100 watched files: %.4f ms a question, %d in half a second\n", static_cast<double>(timer.nsecsElapsed()) / 1e6 / looks, looks);
    const std::vector<char> block(std::size_t(64) << 20, 'x');
    timer.restart();
    const std::uint64_t hash = xxHash64(block.data(), block.size());
    std::printf("XXH64: %.1f GB/s (%llx)\n", 0.0625 / (static_cast<double>(timer.nsecsElapsed()) / 1e9), static_cast<unsigned long long>(hash));
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testHash();
    testFileSet();
    testLibrary();
    testPictures();
    testUsdMaterials();
    testNode();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        testRender(context);
    } else {
        std::printf("scene3d_material_tests: no GPU, renders skipped: %s\n", qPrintable(error));
    }
    measure();
    return fxtest::finish("scene3d_material_tests");
}
