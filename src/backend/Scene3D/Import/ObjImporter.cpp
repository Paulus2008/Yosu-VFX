// Wavefront OBJ importer: static meshes (v, vt, vn, f), objects and groups
// (o, g) as mesh nodes, materials (usemtl) as sub-meshes. Polygons are
// triangulated as fans, negative (relative) indices are resolved, and every
// distinct v/vt/vn corner becomes one vertex (hash deduplicated), so the
// result is an indexed SoA mesh ready for the GPU. Smoothing groups, lines,
// points and free-form geometry are ignored (with a warning where it matters).
//
// The file is read in one block and parsed in place with a locale-
// independent number parser: no per-line allocation, no iostreams.

#include "MaterialLibrary.h"
#include "SceneImporter.h"
#include "TextNumbers.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace {

bool parseInt(const char*& p, const char* end, long* value) {
    bool negative = false;
    if (p < end && (*p == '+' || *p == '-')) {
        negative = *p == '-';
        ++p;
    }
    long result = 0;
    bool digits = false;
    while (p < end && *p >= '0' && *p <= '9') {
        result = result * 10 + (*p - '0');
        ++p;
        digits = true;
    }
    *value = negative ? -result : result;
    return digits;
}

struct CornerKey {
    std::int32_t v;
    std::int32_t t;
    std::int32_t n;
    bool operator==(const CornerKey& o) const { return v == o.v && t == o.t && n == o.n; }
};

struct CornerHash {
    std::size_t operator()(const CornerKey& k) const {
        std::uint64_t h = static_cast<std::uint32_t>(k.v);
        h = h * 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint32_t>(k.t);
        h = h * 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint32_t>(k.n);
        return static_cast<std::size_t>(h ^ (h >> 29));
    }
};

// The mesh node being filled.
struct ObjectBuilder {
    std::string name;
    MeshData mesh;
    std::unordered_map<CornerKey, std::uint32_t, CornerHash> corners;
    std::string material;
    std::uint32_t subMeshStart = 0;
    bool missingUv = false;
    bool missingNormal = false;
    bool anyUv = false;
    bool anyNormal = false;

    void closeSubMesh() {
        const auto count = static_cast<std::uint32_t>(mesh.indices.size()) - subMeshStart;
        if (count > 0) {
            mesh.subMeshes.push_back({subMeshStart, count, material});
        }
        subMeshStart = static_cast<std::uint32_t>(mesh.indices.size());
    }
};

class ObjImporter final : public SceneImporter {
public:
    std::string name() const override { return "Wavefront OBJ"; }
    std::vector<std::string> extensions() const override { return {"obj"}; }

    SceneImportResult import(const std::filesystem::path& path,
                             const SceneImportOptions& options) const override {
        SceneImportResult result;
        result.source = options.assumed; // OBJ carries no axis or unit metadata
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) {
            result.error = "cannot open " + path.u8string();
            return result;
        }
        const std::streamoff size = file.tellg();
        std::string text(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
        file.seekg(0);
        if (size > 0 && !file.read(text.data(), size)) {
            result.error = "cannot read " + path.u8string();
            return result;
        }
        parse(text, path, options, &result);
        if (!result.ok()) {
            result.scene = Scene3D();
            return result;
        }
        normalizeScene(result.scene, result.source);
        result.scene.makeNamesUnique();
        return result;
    }

private:
    static void parse(const std::string& text, const std::filesystem::path& path,
                      const SceneImportOptions& options, SceneImportResult* result) {
        const std::string fileName = path.stem().u8string();
        MaterialLibrary library;
        std::vector<float> positions;
        std::vector<float> texcoords;
        std::vector<float> normals;
        ObjectBuilder object;
        object.name = fileName;
        bool warnedLines = false;
        std::size_t lineNumber = 0;

        const auto finishObject = [&](std::string nextName) {
            object.closeSubMesh();
            if (!object.mesh.indices.empty()) {
                emit(std::move(object), options, result);
            }
            std::string material = std::move(object.material); // goes on over groups
            object = ObjectBuilder();
            object.name = std::move(nextName);
            object.material = std::move(material);
        };

        const char* p = text.data();
        const char* end = p + text.size();
        while (p < end && result->ok()) {
            const char* lineEnd = static_cast<const char*>(std::memchr(p, '\n', static_cast<std::size_t>(end - p)));
            if (!lineEnd) {
                lineEnd = end;
            }
            ++lineNumber;
            Cursor line{p, lineEnd};
            p = lineEnd + 1;
            const std::pair<const char*, const char*> keyToken = line.token();
            const char* keyStart = keyToken.first;
            const char* keyEnd = keyToken.second;
            const std::size_t keyLength = static_cast<std::size_t>(keyEnd - keyStart);
            const auto is = [&](const char* key) {
                return keyLength == std::strlen(key) && std::memcmp(keyStart, key, keyLength) == 0;
            };
            if (keyLength == 0 || *keyStart == '#') {
                continue;
            }
            if (is("v")) {
                if (!readFloats(line, 3, &positions)) {
                    fail(result, lineNumber, "vertex needs 3 coordinates");
                }
            } else if (is("vt")) {
                if (!readFloats(line, 2, &texcoords)) {
                    fail(result, lineNumber, "texture coordinate needs 2 values");
                }
            } else if (is("vn")) {
                if (!readFloats(line, 3, &normals)) {
                    fail(result, lineNumber, "normal needs 3 values");
                }
            } else if (is("f")) {
                face(line, positions, texcoords, normals, &object, result, lineNumber);
            } else if (is("o") || is("g")) {
                const std::string nextName = line.rest();
                finishObject(nextName.empty() ? fileName : nextName);
            } else if (is("usemtl")) {
                object.closeSubMesh();
                object.material = line.rest();
            } else if (is("mtllib")) {
                libraries(line, path.parent_path(), &library, result);
            } else if ((is("l") || is("p")) && !warnedLines) {
                result->warnings.push_back("lines and points are ignored");
                warnedLines = true;
            }
            // s, vp, curv, ...: ignored
        }
        if (result->ok()) {
            finishObject({});
            dress(library, result);
            if (result->scene.isEmpty()) {
                result->error = "the file contains no faces";
            }
        }
    }

    // One name that may hold spaces, or several without.
    static void libraries(Cursor line, const std::filesystem::path& folder, MaterialLibrary* library, SceneImportResult* result) {
        Cursor names = line;
        const std::filesystem::path whole = folder / std::filesystem::u8path(line.rest());
        std::error_code error;
        if (std::filesystem::exists(whole, error)) {
            library->read(whole, &result->scene);
            return;
        }
        for (auto token = names.token(); token.first != token.second; token = names.token()) {
            const std::string name(token.first, token.second);
            if (!library->read(folder / std::filesystem::u8path(name), &result->scene)) {
                result->warnings.push_back("material library not found: " + name);
            }
        }
    }

    // The materials of the libraries on the parts that name them.
    static void dress(const MaterialLibrary& library, SceneImportResult* result) {
        Scene3D& scene = result->scene;
        for (std::size_t mesh = 0; mesh < scene.meshes.size(); ++mesh) {
            const std::vector<SubMesh>& parts = scene.meshes[mesh]->subMeshes;
            if (std::none_of(parts.begin(), parts.end(), [&](const SubMesh& part) { return library.find(part.material) != nullptr; })) {
                continue;
            }
            for (const SubMesh& part : parts) {
                const SurfaceMaterial* material = library.find(part.material);
                scene.parts[mesh].push_back(material ? *material : SurfaceMaterial());
            }
            scene.materials[mesh] = scene.parts[mesh].front();
        }
        result->files.insert(result->files.end(), library.files().begin(), library.files().end());
    }

    static void fail(SceneImportResult* result, std::size_t line, const char* reason) {
        result->error = "line " + std::to_string(line) + ": " + reason;
    }

    static bool readFloats(Cursor& line, int count, std::vector<float>* out) {
        for (int i = 0; i < count; ++i) {
            line.skipSpaces();
            float value = 0.0F;
            if (!parseFloat(line.p, line.end, &value)) {
                return false;
            }
            out->push_back(value);
        }
        return true; // extra values (w, vertex colours) are ignored
    }

    // Resolves an OBJ index (1-based, negative = relative) into 0-based, or -1.
    static std::int32_t resolve(long index, std::size_t count) {
        if (index > 0 && static_cast<std::size_t>(index) <= count) {
            return static_cast<std::int32_t>(index - 1);
        }
        if (index < 0 && static_cast<std::size_t>(-index) <= count) {
            return static_cast<std::int32_t>(static_cast<long>(count) + index);
        }
        return -1;
    }

    static void face(Cursor& line, const std::vector<float>& positions,
                     const std::vector<float>& texcoords, const std::vector<float>& normals,
                     ObjectBuilder* object, SceneImportResult* result, std::size_t lineNumber) {
        // Corner indices of this polygon into the object's vertices.
        std::uint32_t polygon[64];
        int cornerCount = 0;
        for (;;) {
            auto [start, stop] = line.token();
            if (start == stop) {
                break;
            }
            const char* q = start;
            long v = 0;
            long t = 0;
            long n = 0;
            if (!parseInt(q, stop, &v)) {
                fail(result, lineNumber, "face corner without vertex index");
                return;
            }
            if (q < stop && *q == '/') {
                ++q;
                if (q < stop && *q != '/') {
                    parseInt(q, stop, &t);
                }
                if (q < stop && *q == '/') {
                    ++q;
                    parseInt(q, stop, &n);
                }
            }
            CornerKey key{resolve(v, positions.size() / 3), t ? resolve(t, texcoords.size() / 2) : -1,
                          n ? resolve(n, normals.size() / 3) : -1};
            if (key.v < 0 || (t && key.t < 0) || (n && key.n < 0)) {
                fail(result, lineNumber, "face index out of range");
                return;
            }
            if (cornerCount == 64) {
                fail(result, lineNumber, "polygon with more than 64 corners");
                return;
            }
            polygon[cornerCount++] = corner(key, positions, texcoords, normals, object);
        }
        if (cornerCount < 3) {
            fail(result, lineNumber, "face with fewer than 3 corners");
            return;
        }
        for (int i = 1; i + 1 < cornerCount; ++i) { // fan, keeps the winding
            object->mesh.indices.insert(object->mesh.indices.end(),
                                        {polygon[0], polygon[i], polygon[i + 1]});
        }
    }

    static std::uint32_t corner(const CornerKey& key, const std::vector<float>& positions,
                                const std::vector<float>& texcoords,
                                const std::vector<float>& normals, ObjectBuilder* object) {
        const auto found = object->corners.find(key);
        if (found != object->corners.end()) {
            return found->second;
        }
        MeshData& mesh = object->mesh;
        const auto index = static_cast<std::uint32_t>(mesh.vertexCount());
        const std::size_t v = static_cast<std::size_t>(key.v) * 3;
        mesh.positions.insert(mesh.positions.end(), {positions[v], positions[v + 1], positions[v + 2]});
        if (key.t >= 0) {
            const std::size_t t = static_cast<std::size_t>(key.t) * 2;
            mesh.uvs.insert(mesh.uvs.end(), {texcoords[t], texcoords[t + 1]});
            object->anyUv = true;
        } else {
            mesh.uvs.insert(mesh.uvs.end(), {0.0F, 0.0F});
            object->missingUv = true;
        }
        if (key.n >= 0) {
            const std::size_t n = static_cast<std::size_t>(key.n) * 3;
            mesh.normals.insert(mesh.normals.end(), {normals[n], normals[n + 1], normals[n + 2]});
            object->anyNormal = true;
        } else {
            mesh.normals.insert(mesh.normals.end(), {0.0F, 0.0F, 0.0F});
            object->missingNormal = true;
        }
        object->corners.emplace(key, index);
        return index;
    }

    static void emit(ObjectBuilder object, const SceneImportOptions& options,
                     SceneImportResult* result) {
        MeshData& mesh = object.mesh;
        if (!object.anyUv) {
            mesh.uvs.clear();
        }
        if (object.missingNormal) {
            if (options.computeMissingNormals) {
                if (object.anyNormal) {
                    result->warnings.push_back(object.name +
                                               ": some corners lack normals; all recomputed");
                }
                mesh.computeNormals(options.normalCreaseDegrees);
            } else {
                mesh.normals.clear();
            }
        }
        mesh.finalize();
        std::string error;
        if (!mesh.validate(&error)) {
            result->error = object.name + ": " + error;
            return;
        }
        result->scene.addMesh(object.name, std::make_shared<MeshData>(std::move(mesh)),
                              SurfaceMaterial{}, Mat4::identity());
    }
};

} // namespace

std::unique_ptr<const SceneImporter> createObjImporter() {
    return std::make_unique<ObjImporter>();
}
