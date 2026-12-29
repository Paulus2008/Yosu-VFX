#include "WorkingEffectOps.h"

#include <algorithm>

namespace {

// Powers are kept positive: pow(0, p <= 0) is undefined on the GPU.
constexpr float MinimumPower = 0.01F;

} // namespace

WorkingEffectOp WorkingEffectOps::exposure(float stops) {
    WorkingEffectOp op;
    op.type = WorkingEffectOp::Type::Exposure;
    op.parameters[0] = stops;
    return op;
}

WorkingEffectOp WorkingEffectOps::contrast(float contrast, float pivot) {
    WorkingEffectOp op;
    op.type = WorkingEffectOp::Type::Contrast;
    op.parameters[0] = std::max(contrast, MinimumPower);
    op.parameters[1] = std::max(pivot, 1e-6F);
    return op;
}

WorkingEffectOp WorkingEffectOps::saturation(float saturation,
                                             const std::array<float, 3>& lumaWeights) {
    WorkingEffectOp op;
    op.type = WorkingEffectOp::Type::Saturation;
    op.parameters[0] = std::max(saturation, 0.0F);
    op.parameters[1] = lumaWeights[0];
    op.parameters[2] = lumaWeights[1];
    op.parameters[3] = lumaWeights[2];
    return op;
}

WorkingEffectOp WorkingEffectOps::cdl(const std::array<float, 3>& slope,
                                      const std::array<float, 3>& offset,
                                      const std::array<float, 3>& power) {
    WorkingEffectOp op;
    op.type = WorkingEffectOp::Type::Cdl;
    for (int channel = 0; channel < 3; ++channel) {
        const auto index = static_cast<std::size_t>(channel);
        op.parameters[index] = slope[index];
        op.parameters[3 + index] = offset[index];
        op.parameters[6 + index] = std::max(power[index], MinimumPower);
    }
    return op;
}

WorkingEffectOp WorkingEffectOps::softClip(float amount, float ceiling) {
    WorkingEffectOp op;
    op.type = WorkingEffectOp::Type::SoftClip;
    const float top = std::max(ceiling, 1e-3F);
    const float share = std::clamp(amount, 0.0F, 1.0F);
    op.parameters[0] = top * (1.0F - share);
    op.parameters[1] = top;
    return op;
}

bool WorkingEffectOps::append(const WorkingEffectOp& op) {
    if (size() >= MaximumOps) {
        return false;
    }
    ops_.push_back(op);
    return true;
}

WorkingEffectOps::Buffer WorkingEffectOps::packed() const {
    Buffer buffer{};
    buffer[0] = static_cast<float>(ops_.size());
    for (std::size_t index = 0; index < ops_.size(); ++index) {
        const std::size_t base = 1 + index * FloatsPerOp;
        buffer[base] = static_cast<float>(static_cast<int>(ops_[index].type));
        std::copy(ops_[index].parameters.begin(), ops_[index].parameters.end(),
                  buffer.begin() + static_cast<std::ptrdiff_t>(base + 1));
    }
    return buffer;
}
