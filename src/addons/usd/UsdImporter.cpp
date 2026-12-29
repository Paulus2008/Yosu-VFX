// OpenUSD importer: traverses the composed UsdStage (references, payloads
// and instancing resolved by USD itself), keeps the prim hierarchy as nodes
// (Xformable -> local matrix), meshes (UsdGeomMesh: points, face counts and
// indices, orientation, normals and the "st" primvar with any
// interpolation) and cameras (UsdGeomCamera). Stage metadata (upAxis,
// metersPerUnit) is the source convention. Materials (UsdPreviewSurface, bound to a mesh
// or to a subset of its faces) with their pictures, also out of a .usdz. Time samples of transforms, points,
// normals and cameras become a SceneAnimation; USD interpolates between them.
//
// This file is the add-on yosu_usd (CMakeLists.txt); the program loads it, see
// backend/Scene3D/Import/UsdAddon.cpp.

#include "backend/Scene3D/Import/SceneImporter.h"
#include "backend/Scene3D/Import/UsdAddon.h"

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/utils.h>

#include <algorithm>
#include <map>
#include <numeric>
#include <shared_mutex>
#include <unordered_map>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// GfMatrix4d is row-major for row vectors (p' = p M); Mat4 is column-major
// for column vectors (p' = M p): the same 16 numbers in memory order.
Mat4 toMat4(const GfMatrix4d& matrix) {
    Mat4 result;
    const double* data = matrix.GetArray();
    for (std::size_t i = 0; i < 16; ++i) {
        result.m[i] = static_cast<float>(data[i]);
    }
    return result;
}

struct CornerKey {
    int point;
    int normal;
    int uv;
    bool operator==(const CornerKey& o) const {
        return point == o.point && normal == o.normal && uv == o.uv;
    }
};
struct CornerHash {
    std::size_t operator()(const CornerKey& k) const {
        std::uint64_t h = static_cast<std::uint32_t>(k.point);
        h = h * 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint32_t>(k.normal);
        h = h * 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint32_t>(k.uv);
        return static_cast<std::size_t>(h ^ (h >> 29));
    }
};

// Index of a primvar value for corner `corner` of face `face` at point `point`.
int primvarIndex(const TfToken& interpolation, int point, int face, int corner) {
    if (interpolation == UsdGeomTokens->faceVarying) {
        return corner;
    }
    if (interpolation == UsdGeomTokens->uniform) {
        return face;
    }
    if (interpolation == UsdGeomTokens->constant) {
        return 0;
    }
    return point; // vertex, varying
}

// Which point and normal of the prim each vertex of the triangle mesh came from:
// a mesh that deforms is filled from it at every time, so its vertices
// correspond between times.
struct MeshSource {
    std::shared_ptr<const MeshData> mesh; // as authored, at the first time
    std::vector<int> pointOf;
    std::vector<int> normalOf; // empty: normals computed from the points
};

// Stages share their layers: while one is read again nobody may look at another.
std::shared_mutex& stages() {
    static std::shared_mutex mutex;
    return mutex;
}

// UsdPreviewSurface materials of a stage; each is read once.
class Materials final {
public:
    Materials(Scene3D* scene, SceneImportResult* result) : scene_(scene), result_(result) {}

    // The uv set the pictures of `material` are laid out by; empty: "st".
    TfToken uvsOf(const UsdShadeMaterial& material) {
        of(material);
        const auto found = uvs_.find(material.GetPath());
        return found == uvs_.end() ? TfToken() : found->second;
    }

    const SurfaceMaterial& of(const UsdShadeMaterial& material) {
        const SdfPath path = material ? material.GetPath() : SdfPath();
        const auto known = known_.find(path);
        if (known != known_.end()) {
            return known->second;
        }
        SurfaceMaterial made;
        const UsdShadeShader surface = material ? material.ComputeSurfaceSource() : UsdShadeShader();
        TfToken id;
        if (surface && surface.GetShaderId(&id) && id == TfToken("UsdPreviewSurface")) {
            made.baseColor = {0.18F, 0.18F, 0.18F}; // what the values are when nobody says so
            uv_ = TfToken();
            color(surface, "diffuseColor", TextureSlot::BaseColor, &made.baseColor, &made);
            color(surface, "emissiveColor", TextureSlot::Emission, &made.emission, &made);
            number(surface, "metallic", TextureSlot::Metallic, &made.metallic, &made);
            number(surface, "roughness", TextureSlot::Roughness, &made.roughness, &made);
            opacity(surface, &made);
            normal(surface, &made);
            if (!uv_.IsEmpty()) {
                uvs_[path] = uv_;
            }
        } else if (material) {
            result_->warnings.push_back(path.GetString() + ": only UsdPreviewSurface materials are read");
        }
        return known_.emplace(path, made).first->second;
    }

private:
    // Where an input gets its value from: a picture or an attribute.
    struct Source {
        UsdAttribute value;
        UsdShadeShader texture;
        TfToken output;
    };
    static Source sourceOf(const UsdShadeShader& shader, const char* name) {
        Source source;
        const UsdShadeInput input = shader.GetInput(TfToken(name));
        if (!input) {
            return source;
        }
        const UsdShadeAttributeVector producing = UsdShadeUtils::GetValueProducingAttributes(input);
        if (producing.empty()) {
            return source;
        }
        const UsdAttribute& attribute = producing.front();
        if (UsdShadeUtils::GetType(attribute.GetName()) == UsdShadeAttributeType::Output) {
            source.texture = UsdShadeShader(attribute.GetPrim());
            source.output = UsdShadeUtils::GetBaseNameAndType(attribute.GetName()).first;
            TfToken id;
            if (!source.texture || !source.texture.GetShaderId(&id) || id != TfToken("UsdUVTexture")) {
                source.texture = UsdShadeShader();
            }
        } else {
            source.value = attribute;
        }
        return source;
    }

    template <typename T>
    static bool valueOf(const UsdShadeShader& shader, const char* name, T* out) {
        const Source source = sourceOf(shader, name);
        return source.value && source.value.Get(out, UsdTimeCode::EarliestTime());
    }

    static int channelOf(const TfToken& output) {
        const std::string& name = output.GetString();
        return name == "r" ? 0 : name == "g" ? 1 : name == "b" ? 2 : name == "a" ? 3 : -1;
    }

    // The picture of a UsdUVTexture; false: it names none.
    bool fileOf(const UsdShadeShader& texture, bool data, SceneFile* out) {
        SdfAssetPath asset;
        if (!valueOf(texture, "file", &asset)) {
            return false;
        }
        const std::string resolved = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        if (resolved.empty()) {
            return false;
        }
        TfToken space("auto");
        valueOf(texture, "sourceColorSpace", &space);
        out->data = data || space == TfToken("raw");
        out->path = resolved;
        if (ArIsPackageRelativePath(resolved)) {
            const std::shared_ptr<ArAsset> file = ArGetResolver().OpenAsset(ArResolvedPath(resolved));
            const std::shared_ptr<const char> buffer = file ? file->GetBuffer() : nullptr;
            if (buffer) {
                const auto* bytes = reinterpret_cast<const unsigned char*>(buffer.get());
                out->bytes = std::make_shared<const std::vector<unsigned char>>(bytes, bytes + file->GetSize());
            } else {
                result_->warnings.push_back(resolved + ": not in the package");
            }
        } else {
            result_->files.push_back(std::filesystem::u8path(resolved));
        }
        // The primvar behind its coordinates, past a transform.
        const UsdShadeInput st = texture.GetInput(TfToken("st"));
        UsdShadeShader reader = st ? shaderBehind(st) : UsdShadeShader();
        TfToken id;
        if (reader && reader.GetShaderId(&id) && id == TfToken("UsdTransform2d")) {
            result_->warnings.push_back(texture.GetPath().GetString() + ": the transform of its coordinates is ignored");
            const UsdShadeInput in = reader.GetInput(TfToken("in"));
            reader = in ? shaderBehind(in) : UsdShadeShader();
        }
        if (reader && uv_.IsEmpty()) {
            std::string name;
            TfToken token;
            if (valueOf(reader, "varname", &name)) {
                uv_ = TfToken(name);
            } else if (valueOf(reader, "varname", &token)) {
                uv_ = token;
            }
        }
        return true;
    }
    static UsdShadeShader shaderBehind(const UsdShadeInput& input) {
        const UsdShadeAttributeVector producing = UsdShadeUtils::GetValueProducingAttributes(input);
        return producing.empty() ? UsdShadeShader() : UsdShadeShader(producing.front().GetPrim());
    }

    void color(const UsdShadeShader& surface, const char* name, TextureSlot slot, std::array<float, 3>* out, SurfaceMaterial* material) {
        const Source source = sourceOf(surface, name);
        SceneFile file;
        GfVec3f value;
        if (source.texture && fileOf(source.texture, false, &file)) {
            file.channel = channelOf(source.output);
            material->texture(slot) = scene_->addFile(std::move(file));
            *out = {1.0F, 1.0F, 1.0F};
        } else if (source.value && source.value.Get(&value, UsdTimeCode::EarliestTime())) {
            *out = {value[0], value[1], value[2]};
        }
    }
    void number(const UsdShadeShader& surface, const char* name, TextureSlot slot, float* out, SurfaceMaterial* material) {
        const Source source = sourceOf(surface, name);
        SceneFile file;
        float value = 0.0F;
        if (source.texture && fileOf(source.texture, true, &file)) {
            // The channels the renderer reads anyway may share one picture.
            const int own = slot == TextureSlot::Metallic ? 2 : 1;
            file.channel = channelOf(source.output) == own ? -1 : channelOf(source.output);
            material->texture(slot) = scene_->addFile(std::move(file));
            *out = 1.0F;
        } else if (source.value && source.value.Get(&value, UsdTimeCode::EarliestTime())) {
            *out = std::clamp(value, 0.0F, 1.0F);
        }
    }
    void opacity(const UsdShadeShader& surface, SurfaceMaterial* material) {
        const Source source = sourceOf(surface, "opacity");
        float threshold = 0.0F;
        valueOf(surface, "opacityThreshold", &threshold);
        SceneFile file;
        float value = 1.0F;
        if (source.texture && fileOf(source.texture, true, &file)) {
            const std::int32_t base = rowOfFile(material->texture(TextureSlot::BaseColor));
            const bool same = base >= 0 && scene_->files[static_cast<std::size_t>(base)].path == file.path;
            if (!same && !file.bytes) { // the alpha of the same picture is there already
                SceneFile both = base >= 0 ? scene_->files[static_cast<std::size_t>(base)] : SceneFile();
                both.alpha = file.path;
                material->texture(TextureSlot::BaseColor) = scene_->addFile(std::move(both));
            }
            value = 0.0F;
        } else if (source.value) {
            source.value.Get(&value, UsdTimeCode::EarliestTime());
            material->opacity = std::clamp(value, 0.0F, 1.0F);
        }
        if (value < 1.0F) {
            material->alpha = threshold > 0.0F ? SurfaceAlpha::Cutout : SurfaceAlpha::Blend;
            material->alphaThreshold = threshold > 0.0F ? threshold : material->alphaThreshold;
        }
    }
    void normal(const UsdShadeShader& surface, SurfaceMaterial* material) {
        const Source source = sourceOf(surface, "normal");
        SceneFile file;
        if (source.texture && fileOf(source.texture, true, &file)) {
            file.normals = true;
            material->texture(TextureSlot::Normal) = scene_->addFile(std::move(file));
        }
    }

    Scene3D* scene_;
    SceneImportResult* result_;
    std::map<SdfPath, SurfaceMaterial> known_;
    std::map<SdfPath, TfToken> uvs_;
    TfToken uv_; // of the material that is read
};

// Which material each face has: rows of `materials`; its first one is that of the mesh.
struct Dress {
    std::vector<UsdShadeMaterial> materials;
    std::vector<int> face; // empty: all the first
};
Dress dressOf(const UsdGeomMesh& mesh) {
    Dress dress;
    UsdShadeMaterialBindingAPI binding(mesh.GetPrim());
    dress.materials.push_back(binding.ComputeBoundMaterial());
    for (const UsdGeomSubset& subset : binding.GetMaterialBindSubsets()) {
        VtIntArray faces;
        TfToken kind;
        subset.GetElementTypeAttr().Get(&kind);
        if (kind != UsdGeomTokens->face || !subset.GetIndicesAttr().Get(&faces, UsdTimeCode::EarliestTime())) {
            continue;
        }
        const int row = static_cast<int>(dress.materials.size());
        dress.materials.push_back(UsdShadeMaterialBindingAPI(subset.GetPrim()).ComputeBoundMaterial());
        for (const int face : faces) {
            if (face >= 0) {
                if (static_cast<std::size_t>(face) >= dress.face.size()) {
                    dress.face.resize(static_cast<std::size_t>(face) + 1, 0);
                }
                dress.face[static_cast<std::size_t>(face)] = row;
            }
        }
    }
    return dress;
}

// The triangles of faces with one material follow each other (MeshData::subMeshes, named
// by the row of Dress::materials).
MeshSource readMesh(const UsdGeomMesh& mesh, const Dress& dress, const TfToken& uvSet, const UsdTimeCode time, std::string* warning) {
    MeshSource source;
    VtVec3fArray points;
    VtIntArray counts;
    VtIntArray indices;
    mesh.GetPointsAttr().Get(&points, time);
    mesh.GetFaceVertexCountsAttr().Get(&counts, time);
    mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
    if (points.empty() || counts.empty() || indices.empty()) {
        return source;
    }
    TfToken orientation = UsdGeomTokens->rightHanded;
    mesh.GetOrientationAttr().Get(&orientation, time);
    const bool flip = orientation == UsdGeomTokens->leftHanded;

    VtVec3fArray normals;
    TfToken normalInterpolation = mesh.GetNormalsInterpolation();
    mesh.GetNormalsAttr().Get(&normals, time);
    VtVec2fArray uvs;
    TfToken uvInterpolation;
    const UsdGeomPrimvarsAPI primvars(mesh.GetPrim());
    UsdGeomPrimvar st = primvars.GetPrimvar(uvSet.IsEmpty() ? TfToken("st") : uvSet);
    st = st ? st : primvars.GetPrimvar(TfToken("st"));
    if (st && st.ComputeFlattened(&uvs, time)) {
        uvInterpolation = st.GetInterpolation();
    }

    auto out = std::make_shared<MeshData>();
    std::unordered_map<CornerKey, std::uint32_t, CornerHash> corners;
    std::vector<std::uint32_t> polygon;
    std::vector<std::size_t> firstCorner(counts.size() + 1, 0);
    for (std::size_t face = 0; face < counts.size(); ++face) {
        firstCorner[face + 1] = firstCorner[face] + static_cast<std::size_t>(std::max(counts[face], 0));
    }
    const auto dressed = [&dress](std::size_t face) { return face < dress.face.size() ? dress.face[face] : 0; };
    std::vector<std::size_t> faces(counts.size());
    std::iota(faces.begin(), faces.end(), std::size_t(0));
    if (!dress.face.empty()) {
        std::stable_sort(faces.begin(), faces.end(), [&](std::size_t a, std::size_t b) { return dressed(a) < dressed(b); });
    }
    const auto closePart = [&out](const std::string& name) {
        const std::uint32_t first = out->subMeshes.empty() ? 0 : out->subMeshes.back().firstIndex + out->subMeshes.back().indexCount;
        const auto count = static_cast<std::uint32_t>(out->indices.size()) - first;
        if (count > 0) {
            out->subMeshes.push_back({first, count, name});
        }
    };
    int part = 0;
    for (const std::size_t face : faces) {
        const int count = counts[face];
        std::size_t corner = firstCorner[face];
        if (dressed(face) != part) {
            closePart(std::to_string(part));
            part = dressed(face);
        }
        if (count < 3 || corner + static_cast<std::size_t>(count) > indices.size()) {
            continue;
        }
        polygon.clear();
        for (int c = 0; c < count; ++c, ++corner) {
            const int point = indices[corner];
            if (point < 0 || static_cast<std::size_t>(point) >= points.size()) {
                *warning = "face index out of range (skipped)";
                continue;
            }
            int n = normals.empty() ? -1
                                    : primvarIndex(normalInterpolation, point, static_cast<int>(face),
                                                   static_cast<int>(corner));
            int t = uvs.empty() ? -1
                                : primvarIndex(uvInterpolation, point, static_cast<int>(face),
                                               static_cast<int>(corner));
            if (n >= static_cast<int>(normals.size())) {
                n = -1;
            }
            if (t >= static_cast<int>(uvs.size())) {
                t = -1;
            }
            const CornerKey key{point, n, t};
            auto found = corners.find(key);
            if (found == corners.end()) {
                const auto row = static_cast<std::uint32_t>(out->vertexCount());
                const GfVec3f& p = points[static_cast<std::size_t>(point)];
                out->positions.insert(out->positions.end(), {p[0], p[1], p[2]});
                source.pointOf.push_back(point);
                if (!normals.empty()) {
                    const GfVec3f v = n >= 0 ? normals[static_cast<std::size_t>(n)] : GfVec3f(0, 0, 0);
                    out->normals.insert(out->normals.end(), {v[0], v[1], v[2]});
                    source.normalOf.push_back(n);
                }
                if (!uvs.empty()) {
                    const GfVec2f v = t >= 0 ? uvs[static_cast<std::size_t>(t)] : GfVec2f(0, 0);
                    out->uvs.insert(out->uvs.end(), {v[0], v[1]});
                }
                found = corners.emplace(key, row).first;
            }
            polygon.push_back(found->second);
        }
        for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
            if (flip) {
                out->indices.insert(out->indices.end(), {polygon[0], polygon[i + 1], polygon[i]});
            } else {
                out->indices.insert(out->indices.end(), {polygon[0], polygon[i], polygon[i + 1]});
            }
        }
    }
    if (out->indices.empty()) {
        return source;
    }
    closePart(std::to_string(part));
    // Authored normals keep their direction for either orientation; only the
    // index order above depends on it.
    if (normals.empty()) {
        const std::vector<std::uint32_t> before = out->indices;
        out->computeNormals(); // hard edges get vertices of their own
        source.pointOf.resize(out->vertexCount(), 0);
        for (std::size_t c = 0; c < before.size(); ++c) {
            source.pointOf[out->indices[c]] = source.pointOf[before[c]];
        }
    }
    out->finalize();
    source.mesh = std::move(out);
    return source;
}

// `source` with the points (and normals) of `time`.
std::shared_ptr<MeshData> deformed(const UsdGeomMesh& mesh, const MeshSource& source, const UsdTimeCode time) {
    auto out = std::make_shared<MeshData>(*source.mesh);
    VtVec3fArray points;
    VtVec3fArray normals;
    mesh.GetPointsAttr().Get(&points, time);
    mesh.GetNormalsAttr().Get(&normals, time);
    for (std::size_t v = 0; v < source.pointOf.size(); ++v) {
        const auto point = static_cast<std::size_t>(source.pointOf[v]);
        if (point < points.size()) {
            std::copy_n(points[point].data(), 3, out->positions.begin() + static_cast<std::ptrdiff_t>(v * 3));
        }
        const int normal = v < source.normalOf.size() ? source.normalOf[v] : -1;
        if (normal >= 0 && static_cast<std::size_t>(normal) < normals.size()) {
            std::copy_n(normals[static_cast<std::size_t>(normal)].data(), 3,
                        out->normals.begin() + static_cast<std::ptrdiff_t>(v * 3));
        }
    }
    if (source.normalOf.empty()) {
        out->computeNormals(180.0F); // the hard edges are split already
    }
    return out;
}

CameraOptics readCamera(const UsdGeomCamera& prim, const UsdTimeCode time, double metersPerUnit) {
    const GfCamera camera = prim.GetCamera(time);
    CameraOptics optics;
    // GfCamera apertures and focal length are in tenths of a scene unit, i.e.
    // millimetres for centimetre stages; USD treats them as millimetres by
    // convention.
    optics.focalLengthMm = camera.GetFocalLength();
    optics.filmbackWidthMm = camera.GetHorizontalAperture();
    optics.filmbackHeightMm = camera.GetVerticalAperture();
    const double unit = metersPerUnit > 0.0 ? metersPerUnit : 1.0;
    optics.nearClip = static_cast<float>(camera.GetClippingRange().GetMin() * unit);
    optics.farClip = static_cast<float>(camera.GetClippingRange().GetMax() * unit);
    return optics.sanitized();
}

Mat4 localMatrixOf(const UsdPrim& prim, const UsdTimeCode time, bool* resetsStack) {
    GfMatrix4d local(1.0);
    UsdGeomXformable(prim).GetLocalTransformation(&local, resetsStack, time);
    return toMat4(local);
}

bool cameraVaries(const UsdGeomCamera& camera) {
    for (const UsdAttribute& attribute : {camera.GetFocalLengthAttr(), camera.GetHorizontalApertureAttr(),
                                          camera.GetVerticalApertureAttr(), camera.GetClippingRangeAttr()}) {
        if (attribute.ValueMightBeTimeVarying()) {
            return true;
        }
    }
    return false;
}

// The stage stays open; only what has time samples is read again.
class UsdAnimation final : public SceneAnimation {
public:
    struct Moving {
        UsdPrim prim;
        std::size_t row = 0;
        bool transform = false;
        bool camera = false;
        MeshSource mesh; // set: it deforms
    };

    UsdAnimation(UsdStageRefPtr stage, CoordinateConvention source)
        : stage_(std::move(stage)), source_(source), toInternal_(conversionToInternal(source)),
          fromInternal_(inverted(toInternal_)) {}

    void add(Moving moving) {
        std::vector<double> times;
        const auto cover = [&] {
            if (!times.empty()) {
                first_ = moving_.empty() && !covered_ ? times.front() : std::min(first_, times.front());
                last_ = moving_.empty() && !covered_ ? times.back() : std::max(last_, times.back());
                covered_ = true;
            }
        };
        if (moving.transform && UsdGeomXformable(moving.prim).GetTimeSamples(&times)) {
            cover();
        }
        for (const UsdAttribute& attribute : moving.prim.GetAttributes()) {
            if ((moving.camera || moving.mesh.mesh) && attribute.ValueMightBeTimeVarying() &&
                attribute.GetTimeSamples(&times)) {
                cover();
            }
        }
        moving_.push_back(std::move(moving));
    }
    void setScene(Scene3D scene) { scene_ = std::move(scene); }
    bool moves() const noexcept { return covered_; }

    double first() const noexcept override { return first_; }
    double last() const noexcept override { return last_; }

    Scene3D sceneAt(double timeCode) const override {
        const std::shared_lock<std::shared_mutex> lock(stages());
        Scene3D scene = scene_;
        const UsdTimeCode time(timeCode);
        for (const Moving& moving : moving_) {
            if (!moving.prim.IsValid()) { // the file changed: whoever asks next reads it again
                continue;
            }
            const auto payload = static_cast<std::size_t>(std::max(scene.payload[moving.row], 0));
            if (moving.transform) {
                bool resets = false;
                scene.local[moving.row] = toInternal_ * localMatrixOf(moving.prim, time, &resets) * fromInternal_;
            }
            if (moving.camera) {
                scene.cameras[payload] = readCamera(UsdGeomCamera(moving.prim), time, source_.metersPerUnit);
            }
            if (moving.mesh.mesh) {
                std::shared_ptr<MeshData> mesh = deformed(UsdGeomMesh(moving.prim), moving.mesh, time);
                mesh->transform(toInternal_);
                scene.meshes[payload] = std::move(mesh);
            }
        }
        return scene;
    }

private:
    UsdStageRefPtr stage_;
    CoordinateConvention source_;
    Mat4 toInternal_;
    Mat4 fromInternal_;
    Scene3D scene_; // at the first time, internal convention
    std::vector<Moving> moving_;
    double first_ = 0.0;
    double last_ = 0.0;
    bool covered_ = false;
};


class UsdImporter final : public SceneImporter {
public:
    std::string name() const override { return "OpenUSD"; }
    std::vector<std::string> extensions() const override { return {"usd", "usda", "usdc", "usdz"}; }

    SceneImportResult import(const std::filesystem::path& path,
                             const SceneImportOptions& options) const override {
        SceneImportResult result;
        // UTF-8: USD opens it through the wide Windows API (any file name).
        const std::unique_lock<std::shared_mutex> lock(stages());
        const UsdStageRefPtr stage = UsdStage::Open(path.u8string());
        if (!stage) {
            result.error = "OpenUSD cannot open " + path.u8string();
            return result;
        }
        stage->Reload(); // layers another stage still holds are as they were then
        for (const SdfLayerHandle& layer : stage->GetUsedLayers()) { // sublayers, references, payloads, however deep
            if (!layer->IsAnonymous() && !layer->GetRealPath().empty()) {
                result.files.push_back(std::filesystem::u8path(layer->GetRealPath()));
            }
        }
        const ArResolverContextBinder resolving(stage->GetPathResolverContext());
        result.source.up = UsdGeomGetStageUpAxis(stage) == UsdGeomTokens->z ? UpAxis::Z : UpAxis::Y;
        result.source.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
        result.source.handedness = Handedness::Right; // USD is right-handed
        if (options.overrideFileConvention) {
            result.source = options.assumed;
        }
        // The first sample of what is animated, the value of the rest.
        const UsdTimeCode time = UsdTimeCode::EarliestTime();
        auto animation = std::make_shared<UsdAnimation>(stage, result.source);
        std::unordered_map<SdfPath, std::int32_t, SdfPath::Hash> rows;
        Scene3D& scene = result.scene;
        Materials materials(&scene, &result);
        for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies())) {
            if (!prim.IsA<UsdGeomXformable>()) {
                continue;
            }
            std::int32_t parent = -1;
            for (SdfPath p = prim.GetPath().GetParentPath(); !p.IsEmpty(); p = p.GetParentPath()) {
                const auto found = rows.find(p);
                if (found != rows.end()) {
                    parent = found->second;
                    break;
                }
            }
            bool resetsStack = false;
            const Mat4 local = localMatrixOf(prim, time, &resetsStack);
            UsdAnimation::Moving moving;
            moving.prim = prim;
            moving.transform = UsdGeomXformable(prim).TransformMightBeTimeVarying();
            const std::string primName = prim.GetName().GetString();
            if (resetsStack) {
                parent = -1;
            }
            std::int32_t row = -1;
            if (prim.IsA<UsdGeomMesh>()) {
                std::string warning;
                const UsdGeomMesh usdMesh(prim);
                const Dress dress = dressOf(usdMesh);
                TfToken uvSet;
                for (const UsdShadeMaterial& material : dress.materials) {
                    uvSet = uvSet.IsEmpty() && material ? materials.uvsOf(material) : uvSet;
                }
                MeshSource mesh = readMesh(usdMesh, dress, uvSet, time, &warning);
                if (!warning.empty()) {
                    result.warnings.push_back(primName + ": " + warning);
                }
                row = mesh.mesh ? scene.addMesh(primName, mesh.mesh, SurfaceMaterial{}, local, parent)
                                : scene.addGroup(primName, local, parent);
                if (mesh.mesh && std::any_of(dress.materials.begin(), dress.materials.end(), [](const UsdShadeMaterial& m) { return static_cast<bool>(m); })) {
                    std::vector<SurfaceMaterial>& parts = scene.parts.back();
                    for (const SubMesh& part : mesh.mesh->subMeshes) {
                        const UsdShadeMaterial& material = dress.materials[static_cast<std::size_t>(std::stoi(part.material))];
                        parts.push_back(material ? materials.of(material) : SurfaceMaterial());
                    }
                    scene.materials.back() = parts.front();
                }
                if (mesh.mesh && (usdMesh.GetPointsAttr().ValueMightBeTimeVarying() ||
                                  usdMesh.GetNormalsAttr().ValueMightBeTimeVarying())) {
                    moving.mesh = std::move(mesh);
                    if (usdMesh.GetFaceVertexIndicesAttr().ValueMightBeTimeVarying()) {
                        result.warnings.push_back(primName + ": changing topology is not supported, the first is kept");
                    }
                }
            } else if (prim.IsA<UsdGeomCamera>()) {
                // The camera keeps its world matrix (GfCamera's transform is
                // the prim's local-to-world; the hierarchy gives the same).
                const UsdGeomCamera camera(prim);
                const CameraOptics optics = readCamera(camera, time, result.source.metersPerUnit);
                moving.camera = cameraVaries(camera);
                row = scene.addCamera(primName, optics, local, parent);
            } else {
                row = scene.addGroup(primName, local, parent);
            }
            rows.emplace(prim.GetPath(), row);
            if (moving.transform || moving.camera || moving.mesh.mesh) {
                moving.row = static_cast<std::size_t>(row);
                animation->add(std::move(moving));
            }
        }
        if (scene.isEmpty()) {
            result.error = "the stage contains no transformable prims";
            return result;
        }
        normalizeScene(scene, result.source);
        scene.makeNamesUnique();
        if (animation->moves()) {
            animation->setScene(scene);
            result.animation = std::move(animation);
        }
        return result;
    }
};

} // namespace

#ifdef _WIN32
#define YOSU_ADDON extern "C" __declspec(dllexport)
#else
#define YOSU_ADDON extern "C" __attribute__((visibility("default")))
#endif

YOSU_ADDON const SceneImporter* yosuUsdImporter(int version) {
    static const UsdImporter importer;
    return version == UsdAddonVersion ? &importer : nullptr;
}
