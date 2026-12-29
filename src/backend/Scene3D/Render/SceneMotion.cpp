#include "SceneMotion.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

float mix(float a, float b, float share) { return a + (b - a) * share; }
template <std::size_t N>
std::array<float, N> mix(const std::array<float, N>& a, const std::array<float, N>& b, float share) {
    std::array<float, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = std::max(mix(a[i], b[i], share), 0.0F);
    }
    return out;
}

Vec3 column(const Mat4& m, int c) { return {m.at(0, c), m.at(1, c), m.at(2, c)}; }
void setColumn(Mat4& m, int c, const Vec3& v) {
    m.at(0, c) = v.x;
    m.at(1, c) = v.y;
    m.at(2, c) = v.z;
}

// The rotation of a matrix (its first axis stays, Gram-Schmidt); false: it has none.
bool rotationOf(const Mat4& m, Mat4* out) {
    const Vec3 x = normalized(column(m, 0));
    const Vec3 y = normalized(column(m, 1) - x * dot(x, column(m, 1)));
    if (length(x) < 0.5F || length(y) < 0.5F) {
        return false;
    }
    *out = Mat4::identity();
    setColumn(*out, 0, x);
    setColumn(*out, 1, y);
    setColumn(*out, 2, cross(x, y)); // a mirror stays in the scale
    return true;
}

Mat4 turned(const Vec3& axis, float angle) { // Rodrigues
    const float s = std::sin(angle);
    const float c = 1.0F - std::cos(angle);
    Mat4 out;
    const std::array<Vec3, 3> units{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
    for (int i = 0; i < 3; ++i) {
        const Vec3& unit = units[static_cast<std::size_t>(i)];
        setColumn(out, i, unit + cross(axis, unit) * s + cross(axis, cross(axis, unit)) * c);
    }
    return out;
}

// `share` of a rotation.
Mat4 partOf(const Mat4& rotation, float share) {
    const Vec3 twice{rotation.at(2, 1) - rotation.at(1, 2), rotation.at(0, 2) - rotation.at(2, 0), rotation.at(1, 0) - rotation.at(0, 1)};
    const float sine = 0.5F * length(twice);
    const float cosine = 0.5F * (rotation.at(0, 0) + rotation.at(1, 1) + rotation.at(2, 2) - 1.0F);
    const float angle = std::atan2(sine, cosine);
    if (sine > 1e-5F) {
        return turned(normalized(twice), angle * share);
    }
    if (cosine > 0.0F) {
        return Mat4::identity();
    }
    Vec3 axis; // half a turn: a column of R + 1
    for (int c = 0; c < 3; ++c) {
        Vec3 candidate = column(rotation, c);
        (c == 0 ? candidate.x : c == 1 ? candidate.y : candidate.z) += 1.0F;
        axis = length(candidate) > length(axis) ? candidate : axis;
    }
    return turned(normalized(axis), angle * share);
}

} // namespace

SceneMotion::Shutter SceneMotion::shutterOf(const Render3DOptions& options) {
    if (options.motionBlur == Render3DOptions::MotionBlur::Off || options.shutterAngle <= 0.0F) {
        return {};
    }
    return {options.shutterPhase / 360.0F, (options.shutterPhase + options.shutterAngle) / 360.0F};
}

Mat4 SceneMotion::between(const Mat4& now, const Mat4& next, float share) {
    if (now == next || share == 0.0F) {
        return now;
    }
    Mat4 first;
    Mat4 last;
    Mat4 out;
    if (!rotationOf(now, &first) || !rotationOf(next, &last)) { // flat: nothing to turn
        for (std::size_t i = 0; i < out.m.size(); ++i) {
            out.m[i] = mix(now.m[i], next.m[i], share);
        }
        return out;
    }
    const Mat4 shapeNow = transposed(first) * now;
    const Mat4 shapeNext = transposed(last) * next;
    Mat4 shape;
    for (int c = 0; c < 3; ++c) {
        setColumn(shape, c, column(shapeNow, c) + (column(shapeNext, c) - column(shapeNow, c)) * share);
    }
    out = partOf(last * transposed(first), share) * first * shape;
    setColumn(out, 3, column(now, 3) + (column(next, 3) - column(now, 3)) * share);
    return out;
}

Scene3D SceneMotion::sceneAt(const Scene3D& scene, const Scene3D& next, float share) {
    Scene3D out = scene;
    for (std::size_t i = 0; i < out.local.size() && i < next.local.size(); ++i) {
        out.local[i] = between(scene.local[i], next.local[i], share);
    }
    const auto material = [share](SurfaceMaterial& m, const SurfaceMaterial& n) {
        m.baseColor = mix(m.baseColor, n.baseColor, share);
        m.emission = mix(m.emission, n.emission, share);
        m.metallic = std::clamp(mix(m.metallic, n.metallic, share), 0.0F, 1.0F);
        m.roughness = std::clamp(mix(m.roughness, n.roughness, share), 0.0F, 1.0F);
        m.opacity = std::clamp(mix(m.opacity, n.opacity, share), 0.0F, 1.0F);
    };
    for (std::size_t i = 0; i < out.materials.size() && i < next.materials.size(); ++i) {
        material(out.materials[i], next.materials[i]);
    }
    for (std::size_t i = 0; i < out.cards.size() && i < next.cards.size(); ++i) {
        material(out.cards[i].material, next.cards[i].material);
        out.cards[i].displacement = mix(out.cards[i].displacement, next.cards[i].displacement, share);
    }
    for (std::size_t i = 0; i < out.lights.size() && i < next.lights.size(); ++i) {
        SceneLight& light = out.lights[i];
        light.color = mix(light.color, next.lights[i].color, share);
        light.intensity = std::max(mix(light.intensity, next.lights[i].intensity, share), 0.0F);
        light.coneAngle = std::max(mix(light.coneAngle, next.lights[i].coneAngle, share), 0.0F);
        light.penumbra = std::max(mix(light.penumbra, next.lights[i].penumbra, share), 0.0F);
    }
    if (out.fog && next.fog) {
        out.fog->color = mix(out.fog->color, next.fog->color, share);
        out.fog->density = std::max(mix(out.fog->density, next.fog->density, share), 0.0F);
        out.fog->ground = mix(out.fog->ground, next.fog->ground, share);
        out.fog->falloff = std::max(mix(out.fog->falloff, next.fog->falloff, share), 0.01F);
        out.fog->distance = std::max(mix(out.fog->distance, next.fog->distance, share), 0.1F);
    }
    for (std::size_t i = 0; i < out.cameras.size() && i < next.cameras.size(); ++i) {
        out.cameras[i].focalLengthMm = mix(out.cameras[i].focalLengthMm, next.cameras[i].focalLengthMm, share);
        out.cameras[i] = out.cameras[i].sanitized();
    }
    for (std::size_t i = 0; i < out.projectors.size() && i < next.projectors.size(); ++i) {
        out.projectors[i].world = between(scene.projectors[i].world, next.projectors[i].world, share);
    }
    return out;
}
