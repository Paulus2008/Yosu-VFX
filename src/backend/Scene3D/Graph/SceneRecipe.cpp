#include "SceneRecipe.h"

#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Simulation/SimulationRecipe.h"

#include <algorithm>
#include <cmath>

namespace {

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return index >= 0 && static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)]
                                                                         : fallback;
}

int choiceAt(const std::vector<float>& values, int index, int fallback, int count) {
    const int value = static_cast<int>(std::lround(valueAt(values, index, static_cast<float>(fallback))));
    return std::clamp(value, 0, count - 1);
}

} // namespace

Render3DOptions Render3DOptions::fromValues(const std::vector<float>& values) {
    using namespace SceneValues;
    Render3DOptions options;
    const int precision = choiceAt(values, RenderPrecision, 0, 3);
    options.useDefaultPrecision = precision == 0;
    options.precision = precision == 2 ? Precision::Float : Precision::Half;
    options.resolutionScale = std::clamp(valueAt(values, RenderScale, 1.0F), 0.1F, 4.0F);
    options.background = {valueAt(values, RenderBackground, 0.0F), valueAt(values, RenderBackground + 1, 0.0F),
                          valueAt(values, RenderBackground + 2, 0.0F),
                          std::clamp(valueAt(values, RenderBackgroundAlpha, 0.0F), 0.0F, 1.0F)};
    options.ambient = std::max(0.0F, valueAt(values, RenderAmbient, 0.1F));
    options.headlight = choiceAt(values, RenderHeadlight, 1, 2) == 1;
    options.depthOutput = static_cast<DepthOutput>(choiceAt(values, RenderDepthOutput, 0, 2));
    options.motionSamples = std::max(1, choiceAt(values, RenderMotionSamples, 8, 65));
    options.motionBlur = static_cast<Render3DOptions::MotionBlur>(choiceAt(values, RenderMotionBlur, 0, 3));
    options.shutterAngle = std::clamp(valueAt(values, RenderShutterAngle, 180.0F), 0.0F, 720.0F);
    options.shutterPhase = std::clamp(valueAt(values, RenderShutterPhase, -90.0F), -360.0F, 360.0F);
    options.reflections = static_cast<Render3DOptions::Reflections>(choiceAt(values, RenderReflections, 0, 2));
    constexpr int Taps[] = {1, 4, 8};
    options.deepTaps = Taps[choiceAt(values, RenderDeepTaps, 1, 3)];
    options.holdout = choiceAt(values, RenderHoldout, 0, 2) == 1;
    options.engine = static_cast<Render3DOptions::Engine>(choiceAt(values, RenderEngine, 0, 2));
    options.paths.particles = choiceAt(values, RenderPathParticles, 1, 2) == 1;
    options.paths.samples = std::max(1, choiceAt(values, RenderPathSamples, 128, 16385));
    options.paths.bounces = choiceAt(values, RenderPathBounces, 6, 33);
    options.paths.denoise = choiceAt(values, RenderPathDenoise, 1, 2) == 1;
    options.paths.clamp = std::max(0.0F, valueAt(values, RenderPathClamp, 10.0F));
    return options;
}

std::int32_t SceneRecipe::add(SceneRecipeNode node) {
    nodes.push_back(std::move(node));
    return static_cast<std::int32_t>(nodes.size() - 1);
}

void SceneRecipe::finalize() {
    Hasher64 hasher(0x3D3D3D3D5CE7E5ULL);
    Hasher64 times;
    bool timed = false;
    hasher.add(static_cast<std::uint64_t>(nodes.size()));
    for (const SceneRecipeNode& node : nodes) {
        hasher.add(node.op);
        hasher.add(node.enabled);
        hasher.add(node.inputs);
        hasher.addArray(node.values);
        hasher.addString(node.text);
        hasher.add(node.pictures);
        if (node.shape) {
            hasher.add(node.shape->hash);
        }
        hasher.add(node.projector ? node.projector->hash : std::uint64_t(0));
        if (node.simulation) {
            hasher.add(node.simulation->hash());
            hasher.add(node.particles);
            hasher.add(node.volume);
            hasher.add(node.rigid);
            hasher.add(node.liquid);
            hasher.add(node.deformable);
        }
        if (!node.text.empty() && node.op == SceneOp::Mesh) {
            timed = true;
            times.add(node.time);
        }
        if (node.projector && node.projector->moment != 0) {
            timed = true;
            times.add(node.projector->moment);
        }
        if (node.lens != std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F}) {
            hasher.add(node.lens); // only when set: old recipes keep their hash
        }
    }
    hasher.add(render.precision);
    hasher.add(render.useDefaultPrecision);
    hasher.add(render.resolutionScale);
    hasher.add(render.background);
    hasher.add(render.ambient);
    hasher.add(render.headlight);
    hasher.add(render.shading);
    hasher.add(render.display);
    hasher.add(render.depthOutput);
    hasher.add(render.motionBlur);
    if (render.motionBlur != Render3DOptions::MotionBlur::Off) { // else no reason for another picture
        hasher.add(render.motionSamples);
        hasher.add(render.shutterAngle);
        hasher.add(render.shutterPhase);
    }
    hasher.add(render.reflections);
    hasher.add(render.deepTaps);
    hasher.add(render.holdout);
    if (render.tracesPaths()) {
        hasher.add(render.paths.samples);
        hasher.add(render.paths.bounces);
        hasher.add(render.paths.denoise);
        hasher.add(render.paths.clamp);
        hasher.add(render.paths.particles);
    }
    hasher.add(cardAspect);
    for (const Moment& lock : locks) {
        hasher.add(lock.frame);
        hasher.add(lock.recipe ? lock.recipe->hash : std::uint64_t(0));
    }
    for (const ScenePictureSource& picture : pictures) {
        hasher.add(picture.identity);
        hasher.add(picture.data);
    }
    if (overscan != 1.0F) {
        hasher.add(overscan);
    }
    hash = hasher.value();
    moment = timed ? times.value() : 0;
}

bool SceneRecipe::validate(std::string* error) const {
    for (std::size_t row = 0; row < nodes.size(); ++row) {
        const SceneRecipeNode& node = nodes[row];
        for (const std::int32_t input : node.inputs) {
            if (input >= static_cast<std::int32_t>(row) || input < -1) {
                if (error) {
                    *error = "recipe node " + std::to_string(row) + " reads a later node";
                }
                return false;
            }
        }
        if (node.values.size() < defaultValues(sceneParameters(node.op)).size()) {
            if (error) {
                *error = "recipe node " + std::to_string(row) + " has too few values";
            }
            return false;
        }
    }
    return true;
}

Mat4 transformFromValues(const std::vector<float>& values, int offset) {
    using namespace SceneValues;
    const auto at = [&](int index, float fallback) { return valueAt(values, offset + index, fallback); };
    const float uniform = at(UniformScale, 1.0F);
    const Vec3 translate{at(TranslateX, 0.0F), at(TranslateY, 0.0F), at(TranslateZ, 0.0F)};
    const Vec3 rotate{at(RotateX, 0.0F), at(RotateY, 0.0F), at(RotateZ, 0.0F)};
    const Vec3 scale{at(ScaleX, 1.0F) * uniform, at(ScaleY, 1.0F) * uniform, at(ScaleZ, 1.0F) * uniform};
    const Vec3 pivot{at(PivotX, 0.0F), at(PivotY, 0.0F), at(PivotZ, 0.0F)};
    const auto order = static_cast<RotationOrder>(choiceAt(values, offset + RotationOrderChoice, 0, RotationOrderCount));
    return composeTrs(translate, rotate, scale, order, pivot);
}
