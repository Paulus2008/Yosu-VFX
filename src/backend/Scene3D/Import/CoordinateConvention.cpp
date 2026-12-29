#include "CoordinateConvention.h"

#include "backend/Scene3D/Model/Scene3D.h"

#include <cmath>
#include <unordered_map>

std::string CoordinateConvention::upName(UpAxis axis) {
    return axis == UpAxis::Z ? "z" : "y";
}

UpAxis CoordinateConvention::upFromName(const std::string& name, UpAxis fallback) {
    if (name == "y" || name == "Y") {
        return UpAxis::Y;
    }
    if (name == "z" || name == "Z") {
        return UpAxis::Z;
    }
    return fallback;
}

std::string CoordinateConvention::handednessName(Handedness value) {
    return value == Handedness::Left ? "left" : "right";
}

Handedness CoordinateConvention::handednessFromName(const std::string& name, Handedness fallback) {
    if (name == "right") {
        return Handedness::Right;
    }
    if (name == "left") {
        return Handedness::Left;
    }
    return fallback;
}

Mat4 conversionToInternal(const CoordinateConvention& source) {
    const double unit = std::isfinite(source.metersPerUnit) && source.metersPerUnit > 0.0
                            ? source.metersPerUnit
                            : 1.0;
    Mat4 c = scaling({static_cast<float>(unit), static_cast<float>(unit), static_cast<float>(unit)});
    if (source.handedness == Handedness::Left) {
        // A left-handed system with the same up axis: mirror the depth axis.
        c = (source.up == UpAxis::Z ? scaling({1.0F, -1.0F, 1.0F}) : scaling({1.0F, 1.0F, -1.0F})) * c;
    }
    if (source.up == UpAxis::Z) {
        // (x, y, z) -> (x, z, -y): exact entries, no trigonometric rounding.
        Mat4 zToY;
        zToY.at(1, 1) = 0.0F;
        zToY.at(1, 2) = 1.0F;
        zToY.at(2, 1) = -1.0F;
        zToY.at(2, 2) = 0.0F;
        c = zToY * c;
    }
    return c;
}

void normalizeScene(Scene3D& scene, const CoordinateConvention& source) {
    if (source.isInternal()) {
        return;
    }
    const Mat4 c = conversionToInternal(source);
    const Mat4 cInverse = inverted(c);
    for (Mat4& local : scene.local) {
        local = c * local * cInverse;
    }
    // Bake the vertices once per distinct mesh.
    std::unordered_map<const MeshData*, MeshHandle> converted;
    for (MeshHandle& mesh : scene.meshes) {
        if (!mesh) {
            continue;
        }
        auto found = converted.find(mesh.get());
        if (found == converted.end()) {
            auto copy = std::make_shared<MeshData>(*mesh);
            copy->transform(c);
            found = converted.emplace(mesh.get(), std::move(copy)).first;
        }
        mesh = found->second;
    }
}
