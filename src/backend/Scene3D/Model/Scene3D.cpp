#include "Scene3D.h"

#include <algorithm>
#include <unordered_set>

namespace {

std::int32_t appendNode(Scene3D& scene, std::string nodeName, SceneNodeKind kind,
                        std::int32_t payload, const Mat4& localMatrix, std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(scene.nodeCount());
    scene.parent.push_back(parentNode >= 0 && parentNode < row ? parentNode : -1);
    scene.kind.push_back(kind);
    scene.payload.push_back(payload);
    scene.local.push_back(localMatrix);
    scene.name.push_back(nodeName.empty() ? std::string("node") : std::move(nodeName));
    return row;
}

} // namespace

std::int32_t Scene3D::addGroup(std::string nodeName, const Mat4& localMatrix, std::int32_t parentNode) {
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Group, -1, localMatrix, parentNode);
}

std::int32_t Scene3D::addSolid(std::string nodeName, const Mat4& localMatrix, std::int32_t parentNode) {
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Solid, -1, localMatrix, parentNode);
}

std::int32_t Scene3D::addMesh(std::string nodeName, MeshHandle mesh, const SurfaceMaterial& material,
                              const Mat4& localMatrix, std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(meshes.size());
    meshes.push_back(std::move(mesh));
    materials.push_back(material);
    parts.emplace_back();
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Mesh, row, localMatrix, parentNode);
}

std::int32_t Scene3D::addCamera(std::string nodeName, const CameraOptics& optics,
                                const Mat4& localMatrix, std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(cameras.size());
    cameras.push_back(optics.sanitized());
    const std::int32_t node =
        appendNode(*this, std::move(nodeName), SceneNodeKind::Camera, row, localMatrix, parentNode);
    if (activeCamera < 0) {
        activeCamera = node;
    }
    return node;
}

std::int32_t Scene3D::addLight(std::string nodeName, const SceneLight& light,
                               const Mat4& localMatrix, std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(lights.size());
    lights.push_back(light);
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Light, row, localMatrix, parentNode);
}

std::int32_t Scene3D::addCard(std::string nodeName, const SceneCard& card, const Mat4& localMatrix,
                              std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(cards.size());
    cards.push_back(card);
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Card, row, localMatrix, parentNode);
}

std::int32_t Scene3D::addSimulation(std::string nodeName, SceneSimulation simulation, const Mat4& localMatrix,
                                    std::int32_t parentNode) {
    const auto row = static_cast<std::int32_t>(simulations.size());
    simulations.push_back(std::move(simulation));
    return appendNode(*this, std::move(nodeName), SceneNodeKind::Simulation, row, localMatrix, parentNode);
}

std::int32_t Scene3D::find(const std::string& nodeName) const {
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name[i] == nodeName) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::string Scene3D::uniqueName(const std::string& base) const {
    if (find(base) < 0) {
        return base;
    }
    for (int suffix = 1;; ++suffix) {
        std::string candidate = base + "_" + std::to_string(suffix);
        if (find(candidate) < 0) {
            return candidate;
        }
    }
}

void Scene3D::makeNamesUnique() {
    // One pass with a hash set (O(n)); the first occurrence keeps its name.
    std::unordered_set<std::string> used(name.begin(), name.end());
    std::unordered_set<std::string> seen;
    seen.reserve(name.size());
    for (std::string& nodeName : name) {
        if (seen.insert(nodeName).second) {
            continue;
        }
        for (int suffix = 1;; ++suffix) {
            std::string candidate = nodeName + "_" + std::to_string(suffix);
            if (used.insert(candidate).second) {
                nodeName = std::move(candidate);
                seen.insert(nodeName);
                break;
            }
        }
    }
}

void Scene3D::transformRoots(const Mat4& matrix) {
    for (std::size_t i = 0; i < parent.size(); ++i) {
        if (parent[i] < 0) {
            local[i] = matrix * local[i];
        }
    }
    for (ScenePlacement& placement : placements) {
        placement.parent = matrix * placement.parent;
    }
}

bool Scene3D::validate(std::string* error) const {
    const auto fail = [error](const std::string& reason) {
        if (error) {
            *error = reason;
        }
        return false;
    };
    const std::size_t n = parent.size();
    if (kind.size() != n || payload.size() != n || local.size() != n || name.size() != n) {
        return fail("node tables differ in length");
    }
    for (const ScenePlacement& placement : placements) {
        if (placement.first < 0 || placement.count < 0 || static_cast<std::size_t>(placement.first) + static_cast<std::size_t>(placement.count) > n) {
            return fail("placement out of range");
        }
    }
    if (materials.size() != meshes.size() || parts.size() != meshes.size()) {
        return fail("materials differ from meshes in length");
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (!parts[i].empty() && (!meshes[i] || parts[i].size() != meshes[i]->subMeshes.size())) {
            return fail("materials differ from the parts of a mesh in number");
        }
    }
    std::unordered_set<std::string> names;
    for (std::size_t i = 0; i < n; ++i) {
        if (parent[i] >= static_cast<std::int32_t>(i)) {
            return fail("node " + name[i] + " comes before its parent");
        }
        if (!names.insert(name[i]).second) {
            return fail("duplicate node name " + name[i]);
        }
        const std::int32_t row = payload[i];
        std::size_t rows = 0;
        switch (kind[i]) {
        case SceneNodeKind::Group:
        case SceneNodeKind::Solid:
            if (row != -1) {
                return fail("group node with a payload");
            }
            continue;
        case SceneNodeKind::Mesh: rows = meshes.size(); break;
        case SceneNodeKind::Camera: rows = cameras.size(); break;
        case SceneNodeKind::Light: rows = lights.size(); break;
        case SceneNodeKind::Card: rows = cards.size(); break;
        case SceneNodeKind::Simulation: rows = simulations.size(); break;
        }
        if (row < 0 || static_cast<std::size_t>(row) >= rows) {
            return fail("payload out of range at node " + name[i]);
        }
        if (kind[i] == SceneNodeKind::Mesh && !meshes[static_cast<std::size_t>(row)]) {
            return fail("mesh node without mesh: " + name[i]);
        }
    }
    const auto projects = [this](const SurfaceMaterial& material) {
        return material.projection.projector < static_cast<std::int32_t>(projectors.size());
    };
    if (!std::all_of(materials.begin(), materials.end(), projects) ||
        !std::all_of(cards.begin(), cards.end(), [&](const SceneCard& card) { return projects(card.material); })) {
        return fail("projector out of range");
    }
    if (activeCamera >= 0 &&
        (static_cast<std::size_t>(activeCamera) >= n ||
         kind[static_cast<std::size_t>(activeCamera)] != SceneNodeKind::Camera)) {
        return fail("active camera is not a camera node");
    }
    return true;
}

std::size_t Scene3D::triangleCount() const {
    std::size_t total = 0;
    for (std::size_t i = 0; i < kind.size(); ++i) {
        if (kind[i] == SceneNodeKind::Mesh) {
            total += meshes[static_cast<std::size_t>(payload[i])]->triangleCount();
        }
    }
    return total;
}

std::int32_t Scene3D::addFile(SceneFile file) {
    const auto known = std::find(files.begin(), files.end(), file);
    const auto row = static_cast<std::int32_t>(known - files.begin());
    if (known == files.end()) {
        files.push_back(std::move(file));
    }
    return fileTexture(row);
}

void Scene3D::moveFiles(std::int32_t first) {
    changeMaterials([first](SurfaceMaterial& material) {
        for (std::int32_t& texture : material.textures) {
            texture = rowOfFile(texture) >= 0 ? fileTexture(first + rowOfFile(texture)) : texture;
        }
    });
}

void evaluateWorld(const Scene3D& scene, std::vector<Mat4>* world) {
    const std::size_t n = scene.nodeCount();
    world->resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::int32_t p = scene.parent[i];
        (*world)[i] = p >= 0 ? (*world)[static_cast<std::size_t>(p)] * scene.local[i] : scene.local[i];
    }
}

std::vector<ScenePart> scenePartsOf(const Scene3D& scene) {
    std::vector<ScenePart> parts;
    const std::vector<Mat4> world = evaluateWorld(scene);
    std::vector<std::int32_t> solid(scene.nodeCount(), -1); // the outermost one each node lies in
    for (std::size_t node = 0; node < scene.nodeCount(); ++node) {
        const std::int32_t parent = scene.parent[node];
        solid[node] = parent >= 0 ? solid[static_cast<std::size_t>(parent)] : -1;
        if (solid[node] < 0 && scene.kind[node] == SceneNodeKind::Solid) {
            solid[node] = static_cast<std::int32_t>(node);
        }
        const std::int32_t body = solid[node] >= 0 ? solid[node] : static_cast<std::int32_t>(node);
        const auto payload = static_cast<std::size_t>(std::max(scene.payload[node], 0));
        if (scene.kind[node] == SceneNodeKind::Mesh && scene.meshes[payload] && !scene.meshes[payload]->indices.empty()) {
            const std::vector<SurfaceMaterial>& own = scene.parts[payload];
            parts.push_back({scene.meshes[payload], world[node], own.empty() ? &scene.materials[payload] : own.data(), std::max<std::size_t>(own.size(), 1), nullptr, body});
        } else if (scene.kind[node] == SceneNodeKind::Card) {
            const SceneCard& card = scene.cards[payload];
            parts.push_back({MeshPrimitives::grid(1, 1), world[node] * scaling({card.aspect, 1.0F, 1.0F}), &card.material, 1, &card, body});
        }
    }
    return parts;
}

std::vector<Mat4> evaluateWorld(const Scene3D& scene) {
    std::vector<Mat4> world;
    evaluateWorld(scene, &world);
    return world;
}
