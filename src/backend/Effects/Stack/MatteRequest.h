#pragma once

#include <QString>

#include <memory>

class EffectChain;

// What an AI Core Matte node asks the host for (EffectMediaRequest::matte):
// the alpha a matting network finds in the footage. Pure data; the host runs
// it on a worker (backend/FrameAnalysis, backend/Matting).
struct MatteRequest {
    // How the network wants its input colours.
    enum class Range : int { Unit = 0, Signed = 1, ImageNet = 2 }; // 0..1, -1..1, mean / deviation

    QString footage; // Media Bin path; empty = the clip's own picture
    QString model;   // ncnn .param file, the weights (.bin) beside it; empty = the bundled model
    int size = 512;  // long side of the network input, px
    Range range = Range::Unit;
};

// The mask inputs of the node for networks that want a trimap: passes over
// the footage in the working space whose alpha is the mask, compiled for a
// picture of MatteGuideSize px (long side); null = not wired.
inline constexpr int MatteGuideSize = 512;
struct MatteGuides {
    std::shared_ptr<const EffectChain> trimap; // 1 foreground, 0 background, between = unknown
    std::shared_ptr<const EffectChain> core;    // foreground
    std::shared_ptr<const EffectChain> garbage; // background

    bool isEmpty() const noexcept { return !trimap && !core && !garbage; }
};
