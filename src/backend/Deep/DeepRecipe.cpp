#include "DeepRecipe.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <utility>

DeepRecipeNode DeepRecipeNode::conversion(std::int32_t input, std::string from, std::string to) {
    DeepRecipeNode node;
    node.op = DeepOp::Grade;
    node.inputs[0] = input;
    for (std::size_t c = 0; c < 3; ++c) {
        node.values[DeepGradeValues::Gain + c] = 1.0F;
        node.values[DeepGradeValues::Power + c] = 1.0F;
        node.values[DeepGradeValues::Matrix + 4 * c] = 1.0F;
    }
    node.from = std::move(from);
    node.to = std::move(to);
    return node;
}

void DeepRecipe::finalize() {
    Hasher64 hasher(0xDEE9ULL);
    for (const DeepRecipeNode& node : nodes) {
        hasher.add(node.op);
        hasher.add(node.inputs);
        hasher.add(node.sources);
        hasher.add(node.values);
        hasher.addString(node.from);
        hasher.addString(node.to);
    }
    for (const ScenePictureSource& picture : pictures) {
        hasher.add(picture.identity);
        hasher.add(picture.data);
    }
    hash = hasher.value();
}
