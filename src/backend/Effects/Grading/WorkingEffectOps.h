#pragma once

#include <array>
#include <vector>

// Per-pixel colour operations of the grade (exposure, contrast, saturation,
// CDL, soft clip). packed() is the parameter block of one ColorOps compute pass
// (EffectKernel::ColorOps in Shaders/working_effects.comp), which the GPU
// runs in the viewer and the export, between the input -> working and the
// working -> output transform.
//
// The CPU reference of the same math is the ColorOps kernel of
// EffectChain::applyReference() (CPU paths, tests). All operations work
// on unclamped scene-referred values: nothing clips above 1.0 (only the
// soft clip bends highlights on request), negative values keep their sign.
struct WorkingEffectOp {
    enum class Type : int {
        // p0: stops; rgb * 2^stops.
        Exposure = 1,
        // p0: contrast, p1: pivot (e.g. 0.18 mid grey); a power curve through
        // the pivot: pivot * (rgb / pivot)^contrast, so exposure and contrast
        // commute as in a log grade.
        Contrast = 2,
        // p0: saturation, p1..p3: luminance weights of the working space.
        Saturation = 3,
        // ASC CDL: p0..p2 slope, p3..p5 offset, p6..p8 power per channel;
        // (rgb * slope + offset)^power, sign-preserving.
        Cdl = 4,
        // p0: knee, p1: ceiling (knee < ceiling); per channel above the knee
        // k + r * (1 - exp(-(x - k) / r)) with r = ceiling - k: the slope
        // stays 1 at the knee and the curve never passes the ceiling.
        SoftClip = 5
    };
    static constexpr int ParameterCount = 11;

    Type type = Type::Exposure;
    std::array<float, ParameterCount> parameters{};

    bool operator==(const WorkingEffectOp& other) const {
        return type == other.type && parameters == other.parameters;
    }
};

class WorkingEffectOps final {
public:
    static constexpr int MaximumOps = 16;
    // Storage-buffer layout read by working_effects.comp (ColorOps): [0] = op count, op i
    // at 1 + i * FloatsPerOp: type, then the parameters (all float).
    static constexpr int FloatsPerOp = 1 + WorkingEffectOp::ParameterCount;
    static constexpr int BufferFloats = 1 + MaximumOps * FloatsPerOp;
    using Buffer = std::array<float, BufferFloats>;

    static WorkingEffectOp exposure(float stops);
    static WorkingEffectOp contrast(float contrast, float pivot);
    static WorkingEffectOp saturation(float saturation, const std::array<float, 3>& lumaWeights);
    static WorkingEffectOp cdl(const std::array<float, 3>& slope,
                               const std::array<float, 3>& offset,
                               const std::array<float, 3>& power);
    // Highlight roll-off: `amount` 0..1 of the range below `ceiling` that
    // bends (knee = ceiling * (1 - amount)).
    static WorkingEffectOp softClip(float amount, float ceiling);

    // False when MaximumOps are reached (the op is not added).
    bool append(const WorkingEffectOp& op);
    bool isEmpty() const noexcept { return ops_.empty(); }
    int size() const noexcept { return static_cast<int>(ops_.size()); }
    const std::vector<WorkingEffectOp>& ops() const noexcept { return ops_; }

    Buffer packed() const;

    bool operator==(const WorkingEffectOps& other) const { return ops_ == other.ops_; }
    bool operator!=(const WorkingEffectOps& other) const { return !(*this == other); }

private:
    std::vector<WorkingEffectOp> ops_;
};
