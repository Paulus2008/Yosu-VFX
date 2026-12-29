// FBX importer behind the same SceneImporter interface, on ufbx (single-file
// MIT library, https://github.com/ufbx/ufbx; FX_WITH_UFBX). ufbx converts
// axes and units while loading, so the scene arrives in the internal
// convention; nodes keep their hierarchy and local matrices, meshes are
// triangulated per face and sorted by material, cameras keep focal length,
// film size and clipping planes. Materials come with their pictures, also
// embedded ones. A take (animation stack) moves nodes, cameras, skins and
// blend shapes; its time codes are frames at the rate of the file.
//
// Without ufbx the format is listed but reports that it is not built in.

#include "SceneImporter.h"

#ifdef FX_WITH_UFBX

#include <ufbx.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace {

using FileHandle = std::shared_ptr<const ufbx_scene>;

Mat4 toMat4(const ufbx_matrix& matrix) {
    Mat4 result;
    for (int column = 0; column < 4; ++column) {
        result.at(0, column) = static_cast<float>(matrix.cols[column].x);
        result.at(1, column) = static_cast<float>(matrix.cols[column].y);
        result.at(2, column) = static_cast<float>(matrix.cols[column].z);
        result.at(3, column) = column == 3 ? 1.0F : 0.0F;
    }
    return result;
}

std::string textOf(const ufbx_string& text) { return std::string(text.data, text.length); }

void put(std::vector<float>& out, const ufbx_vec3& v) {
    out.insert(out.end(), {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)});
}

// A mesh and the corner of the file each of its vertices is.
struct MeshSource {
    std::shared_ptr<MeshData> mesh; // null: no triangles
    std::vector<std::uint32_t> corners;
};

MeshSource readMesh(const ufbx_mesh& mesh, const SceneImportOptions& options) {
    MeshSource source;
    auto out = std::make_shared<MeshData>();
    struct Corner {
        std::uint32_t position, normal, uv;
        bool operator==(const Corner& o) const { return position == o.position && normal == o.normal && uv == o.uv; }
    };
    struct HashOf {
        std::size_t operator()(const Corner& c) const {
            return static_cast<std::size_t>((c.position * 0x9E3779B97F4A7C15ULL) ^ (c.normal * 0xC2B2AE3D27D4EB4FULL) ^ (c.uv * 0x165667B19E3779F9ULL));
        }
    };
    std::unordered_map<Corner, std::uint32_t, HashOf> known;
    std::vector<std::uint32_t> triangles(mesh.max_face_triangles * 3);
    for (std::size_t p = 0; p < mesh.material_parts.count; ++p) {
        const ufbx_mesh_part& part = mesh.material_parts.data[p];
        const auto first = static_cast<std::uint32_t>(out->indices.size());
        for (std::size_t f = 0; f < part.num_faces; ++f) {
            const std::uint32_t count = ufbx_triangulate_face(triangles.data(), triangles.size(), &mesh, mesh.faces.data[part.face_indices.data[f]]);
            for (std::uint32_t i = 0; i < count * 3; ++i) {
                const std::uint32_t c = triangles[i];
                const Corner corner{mesh.vertex_position.indices.data[c], mesh.vertex_normal.exists ? mesh.vertex_normal.indices.data[c] : 0,
                                    mesh.vertex_uv.exists ? mesh.vertex_uv.indices.data[c] : 0};
                const auto [at, fresh] = known.emplace(corner, static_cast<std::uint32_t>(source.corners.size()));
                if (fresh) {
                    source.corners.push_back(c);
                    put(out->positions, ufbx_get_vertex_vec3(&mesh.vertex_position, c));
                    if (mesh.vertex_normal.exists) {
                        put(out->normals, ufbx_get_vertex_vec3(&mesh.vertex_normal, c));
                    }
                    if (mesh.vertex_uv.exists) {
                        const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh.vertex_uv, c);
                        out->uvs.insert(out->uvs.end(), {static_cast<float>(uv.x), static_cast<float>(uv.y)});
                    }
                }
                out->indices.push_back(at->second);
            }
        }
        const auto count = static_cast<std::uint32_t>(out->indices.size()) - first;
        if (count > 0) {
            out->subMeshes.push_back({first, count, std::to_string(part.index)});
        }
    }
    if (out->indices.empty()) {
        return source;
    }
    if (!out->hasNormals() && options.computeMissingNormals) {
        const std::vector<std::uint32_t> before = out->indices;
        out->computeNormals(options.normalCreaseDegrees); // hard edges get vertices of their own
        source.corners.resize(out->vertexCount(), 0);
        for (std::size_t i = 0; i < before.size(); ++i) {
            source.corners[out->indices[i]] = source.corners[before[i]];
        }
    }
    out->finalize();
    source.mesh = std::move(out);
    return source;
}

// The mesh of `node` bent by its skin and blend shapes, as `source` lists its vertices.
MeshHandle deformed(const ufbx_node& node, const MeshSource& source) {
    const ufbx_mesh& mesh = *node.mesh;
    auto out = std::make_shared<MeshData>(*source.mesh);
    const bool listed = mesh.vertex_normal.exists;
    out->positions.clear();
    out->normals.clear();
    const ufbx_matrix back = ufbx_matrix_invert(&node.node_to_world); // skins are in the world
    const ufbx_matrix turned = ufbx_matrix_for_normals(&back);
    for (const std::uint32_t corner : source.corners) {
        const ufbx_vec3 position = ufbx_get_vertex_vec3(&mesh.skinned_position, corner);
        put(out->positions, mesh.skinned_is_local ? position : ufbx_transform_position(&back, position));
        if (listed) {
            ufbx_vec3 normal = ufbx_get_vertex_vec3(&mesh.skinned_normal, corner);
            normal = ufbx_vec3_normalize(mesh.skinned_is_local ? normal : ufbx_transform_direction(&turned, normal));
            put(out->normals, normal);
        }
    }
    if (!listed && source.mesh->hasNormals()) {
        out->computeNormals(180.0F); // the hard edges are split already
    }
    out->finalize();
    return out;
}

CameraOptics readCamera(const ufbx_camera& camera) {
    CameraOptics optics;
    optics.focalLengthMm = static_cast<float>(camera.focal_length_mm);
    optics.filmbackWidthMm = static_cast<float>(camera.film_size_inch.x * 25.4);
    optics.filmbackHeightMm = static_cast<float>(camera.film_size_inch.y * 25.4);
    optics.nearClip = static_cast<float>(camera.near_plane);
    optics.farClip = static_cast<float>(camera.far_plane);
    return optics.sanitized();
}

class Materials final {
public:
    Materials(std::filesystem::path folder, SceneImportResult* result) : folder_(std::move(folder)), result_(result) {}

    const SurfaceMaterial& of(const ufbx_material* material) {
        const auto known = known_.find(material);
        if (known != known_.end()) {
            return known->second;
        }
        SurfaceMaterial made;
        if (material) {
            const ufbx_material_pbr_maps& pbr = material->pbr;
            made.baseColor = color(pbr.base_color, pbr.base_factor, made.baseColor);
            made.emission = color(pbr.emission_color, pbr.emission_factor, made.emission);
            made.roughness = pbr.roughness.has_value ? unit(pbr.roughness.value_real) : made.roughness;
            made.metallic = pbr.metalness.has_value ? unit(pbr.metalness.value_real) : made.metallic;
            made.opacity = pbr.opacity.has_value ? unit(pbr.opacity.value_real) : 1.0F;
            if (wear(pbr.base_color, TextureSlot::BaseColor, 0.0F, &made)) {
                made.baseColor = factor(pbr.base_factor);
            }
            if (wear(pbr.emission_color, TextureSlot::Emission, 0.0F, &made)) {
                made.emission = factor(pbr.emission_factor);
            }
            made.roughness = wear(pbr.roughness, TextureSlot::Roughness, 0.0F, &made) ? 1.0F : made.roughness;
            made.metallic = wear(pbr.metalness, TextureSlot::Metallic, 0.0F, &made) ? 1.0F : made.metallic;
            if (!wear(pbr.normal_map, TextureSlot::Normal, 0.0F, &made)) {
                const ufbx_material_map& strength = material->fbx.bump_factor;
                wear(material->fbx.bump, TextureSlot::Normal, strength.has_value ? static_cast<float>(strength.value_real) : 1.0F, &made);
            }
            made.alpha = made.opacity < 1.0F || pbr.opacity.texture ? SurfaceAlpha::Blend : SurfaceAlpha::Opaque;
        }
        return known_.emplace(material, made).first->second;
    }

private:
    static float unit(ufbx_real value) { return std::clamp(static_cast<float>(value), 0.0F, 1.0F); }
    static std::array<float, 3> factor(const ufbx_material_map& map) {
        const float value = map.has_value ? static_cast<float>(map.value_real) : 1.0F;
        return {value, value, value};
    }
    static std::array<float, 3> color(const ufbx_material_map& map, const ufbx_material_map& by, const std::array<float, 3>& otherwise) {
        if (!map.has_value) {
            return otherwise;
        }
        const float scale = factor(by)[0];
        return {static_cast<float>(map.value_vec3.x) * scale, static_cast<float>(map.value_vec3.y) * scale, static_cast<float>(map.value_vec3.z) * scale};
    }

    // Files move with the project more often than they stay where they were made.
    std::filesystem::path pathOf(const ufbx_texture& texture) const {
        std::error_code error;
        const std::filesystem::path beside = std::filesystem::u8path(textOf(texture.filename));
        const std::filesystem::path there = std::filesystem::u8path(textOf(texture.absolute_filename));
        for (const std::filesystem::path& path : {beside, there, folder_ / beside.filename()}) {
            if (!path.empty() && std::filesystem::is_regular_file(path, error)) {
                return path;
            }
        }
        return beside;
    }

    bool wear(const ufbx_material_map& map, TextureSlot slot, float relief, SurfaceMaterial* material) {
        const ufbx_texture* texture = map.texture_enabled ? map.texture : nullptr;
        if (texture && texture->type != UFBX_TEXTURE_FILE) { // layers, shader graphs: their first picture
            texture = texture->file_textures.count > 0 ? texture->file_textures.data[0] : nullptr;
        }
        if (!texture) {
            return false;
        }
        SceneFile file;
        const std::filesystem::path path = pathOf(*texture);
        file.path = path.u8string();
        file.data = slot != TextureSlot::BaseColor && slot != TextureSlot::Emission;
        file.normals = slot == TextureSlot::Normal;
        file.relief = relief;
        if (texture->content.size > 0) {
            const auto* bytes = static_cast<const unsigned char*>(texture->content.data);
            file.bytes = std::make_shared<const std::vector<unsigned char>>(bytes, bytes + texture->content.size);
        } else {
            result_->files.push_back(path);
        }
        if (file.path.empty() && !file.bytes) {
            return false;
        }
        for (const SceneFile& known : result_->scene.files) { // equal bytes are one
            if (file.bytes && known.bytes && known.path == file.path && *known.bytes == *file.bytes) {
                file.bytes = known.bytes;
            }
        }
        material->texture(slot) = result_->scene.addFile(std::move(file));
        return true;
    }

    std::filesystem::path folder_;
    SceneImportResult* result_;
    std::map<const ufbx_material*, SurfaceMaterial> known_;
};

// One take of a file.
class FbxAnimation final : public SceneAnimation {
public:
    struct Moving {
        std::uint32_t node = 0; // ufbx_scene::nodes
        std::size_t row = 0;    // of the scene
        std::int32_t camera = -1;
        MeshSource mesh; // set: it deforms
    };

    FbxAnimation(FileHandle file, const ufbx_anim* anim, double first, double last)
        : file_(std::move(file)), anim_(anim), rate_(file_->settings.frames_per_second > 0.0 ? file_->settings.frames_per_second : 30.0),
          first_(first * rate_), last_(last * rate_) {}

    void add(Moving moving) {
        bends_ = bends_ || moving.mesh.mesh;
        moving_.push_back(std::move(moving));
    }
    void setScene(Scene3D scene) { scene_ = std::move(scene); }

    double first() const noexcept override { return first_; }
    double last() const noexcept override { return last_; }

    Scene3D sceneAt(double timeCode) const override {
        Scene3D scene = scene_;
        ufbx_evaluate_opts options{};
        options.evaluate_skinning = bends_;
        const FileHandle there(ufbx_evaluate_scene(file_.get(), anim_, timeCode / rate_, &options, nullptr),
                               [](const ufbx_scene* made) { ufbx_free_scene(const_cast<ufbx_scene*>(made)); });
        if (!there) { // no memory: it stands still
            return scene;
        }
        for (const Moving& moving : moving_) {
            const ufbx_node& node = *there->nodes.data[moving.node];
            scene.local[moving.row] = toMat4(node.node_to_parent);
            if (moving.camera >= 0 && node.camera) {
                scene.cameras[static_cast<std::size_t>(moving.camera)] = readCamera(*node.camera);
            }
            if (moving.mesh.mesh && node.mesh) {
                scene.meshes[static_cast<std::size_t>(scene.payload[moving.row])] = deformed(node, moving.mesh);
            }
        }
        return scene;
    }

private:
    FileHandle file_;
    const ufbx_anim* anim_;
    double rate_;
    double first_;
    double last_;
    bool bends_ = false;
    Scene3D scene_;
    std::vector<Moving> moving_;
};

class FbxImporter final : public SceneImporter {
public:
    std::string name() const override { return "FBX"; }
    std::vector<std::string> extensions() const override { return {"fbx"}; }

    SceneImportResult import(const std::filesystem::path& path,
                             const SceneImportOptions& options) const override {
        SceneImportResult result;
        ufbx_load_opts load{};
        load.target_axes = ufbx_axes_right_handed_y_up;
        load.target_unit_meters = 1.0F;
        // The root stays as it is: its children are the roots of the scene.
        load.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
        load.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
        ufbx_error error{};
        const FileHandle fbx(ufbx_load_file(path.u8string().c_str(), &load, &error),
                             [](const ufbx_scene* made) { ufbx_free_scene(const_cast<ufbx_scene*>(made)); });
        if (!fbx) {
            result.error = std::string("FBX: ") + error.description.data;
            return result;
        }
        const ufbx_anim_stack* take = takeOf(*fbx, options.take, &result);
        std::shared_ptr<FbxAnimation> animation;
        if (take && take->time_end > take->time_begin) {
            animation = std::make_shared<FbxAnimation>(fbx, take->anim, take->time_begin, take->time_end);
        }
        result.source = CoordinateConvention::internal(); // ufbx converted already
        Scene3D& scene = result.scene;
        Materials materials(path.parent_path(), &result);
        std::unordered_map<const ufbx_node*, std::int32_t> rows;
        // Depth-first from the root keeps parents before children.
        std::vector<const ufbx_node*> pending;
        for (std::size_t i = fbx->root_node->children.count; i-- > 0;) {
            pending.push_back(fbx->root_node->children.data[i]);
        }
        while (!pending.empty()) {
            const ufbx_node* node = pending.back();
            pending.pop_back();
            const auto parentRow = rows.find(node->parent);
            const std::int32_t parent = parentRow != rows.end() ? parentRow->second : -1;
            const Mat4 local = toMat4(node->node_to_parent);
            const std::string nodeName = textOf(node->name);
            FbxAnimation::Moving moving;
            moving.node = node->typed_id;
            std::int32_t row = -1;
            MeshSource mesh = node->mesh ? readMesh(*node->mesh, options) : MeshSource();
            if (mesh.mesh) {
                row = scene.addMesh(nodeName, mesh.mesh, SurfaceMaterial{}, local, parent);
                dress(*node, *mesh.mesh, &materials, &scene);
                if (node->mesh->all_deformers.count > 0) {
                    moving.mesh = std::move(mesh);
                }
            } else {
                row = scene.addGroup(nodeName, local, parent);
                if (node->camera) {
                    // FBX cameras look along +X (up +Y); internal cameras look along
                    // -Z. The node stays a group (its children do not inherit the
                    // correction); the camera sits below it.
                    moving.camera = static_cast<std::int32_t>(scene.cameras.size());
                    scene.addCamera(nodeName + "_camera", readCamera(*node->camera), axisRotation(1, -90.0F), row);
                }
            }
            moving.row = static_cast<std::size_t>(row);
            if (animation) {
                animation->add(std::move(moving));
            }
            rows.emplace(node, row);
            for (std::size_t i = node->children.count; i-- > 0;) {
                pending.push_back(node->children.data[i]);
            }
        }
        if (scene.isEmpty()) {
            result.error = "the FBX file contains no nodes";
            return result;
        }
        scene.makeNamesUnique();
        if (animation) {
            animation->setScene(scene);
            result.scene = animation->sceneAt(animation->first());
            result.animation = std::move(animation);
        }
        return result;
    }

private:
    // Null: the file has none.
    static const ufbx_anim_stack* takeOf(const ufbx_scene& fbx, int number, SceneImportResult* result) {
        const ufbx_anim_stack_list& takes = fbx.anim_stacks;
        if (number > 0 && static_cast<std::size_t>(number) > takes.count) {
            std::string names;
            for (std::size_t i = 0; i < takes.count; ++i) {
                names += (i > 0 ? ", " : "") + std::to_string(i + 1) + " " + textOf(takes.data[i]->name);
            }
            result->warnings.push_back("there is no take " + std::to_string(number) + (names.empty() ? "" : " (" + names + ")"));
            number = 0;
        }
        if (number > 0) {
            return takes.data[number - 1];
        }
        for (std::size_t i = 0; i < takes.count; ++i) { // the one that is active in the file
            if (takes.data[i]->anim == fbx.anim) {
                return takes.data[i];
            }
        }
        return takes.count > 0 ? takes.data[0] : nullptr;
    }

    static void dress(const ufbx_node& node, const MeshData& mesh, Materials* materials, Scene3D* scene) {
        const ufbx_material_list& worn = node.materials;
        if (worn.count == 0) {
            return;
        }
        std::vector<SurfaceMaterial> parts;
        for (const SubMesh& part : mesh.subMeshes) {
            const auto index = static_cast<std::size_t>(std::stoul(part.material));
            parts.push_back(index < worn.count ? materials->of(worn.data[index]) : SurfaceMaterial());
        }
        scene->materials.back() = parts.front();
        scene->parts.back() = std::move(parts);
    }
};

} // namespace

std::unique_ptr<const SceneImporter> createFbxImporter() {
    return std::make_unique<FbxImporter>();
}

#else // !FX_WITH_UFBX

namespace {

class UnavailableFbxImporter final : public SceneImporter {
public:
    std::string name() const override { return "FBX"; }
    std::vector<std::string> extensions() const override { return {"fbx"}; }
    bool available() const override { return false; }
    SceneImportResult import(const std::filesystem::path&, const SceneImportOptions&) const override {
        SceneImportResult result;
        result.error = "FBX is not built in (add ufbx and configure with FX_WITH_UFBX)";
        return result;
    }
};

} // namespace

std::unique_ptr<const SceneImporter> createFbxImporter() {
    return std::make_unique<UnavailableFbxImporter>();
}

#endif
