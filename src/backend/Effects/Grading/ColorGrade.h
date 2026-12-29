#pragma once

#include "ColorCorrection.h"
#include "GradeCurves.h"
#include "GradeFrame.h"
#include "GradeKeys.h"
#include "GradeQualifier.h"
#include "GradeWindow.h"
#include "backend/Color/CubeLut.h"
#include "backend/Effects/Kernels/GradeKernels.h"
#include "backend/Effects/Stack/EffectChain.h"

#include <QJsonObject>
#include <QString>

#include <vector>

// A table in a stage: which values it expects and how much of it counts.
struct GradeLut {
    CubeLut::Handle table;
    LutCode code = LutCode::Working;
    float amount = 1.0F;

    bool isActive() const { return table && amount > 0.0F; }
    void append(EffectChain* chain) const;
    // The code a table asks for in its comment, else what suits the working space.
    static LutCode codeFor(const CubeLut& table, bool linear);

    bool operator==(const GradeLut& o) const {
        return code == o.code && amount == o.amount &&
               (table == o.table || (table && o.table && table->identity() == o.table->identity() && table->name() == o.table->name()));
    }
};

// One stage ("node") of a grade: primaries -> curves -> table, only where its window
// and its qualifier say so.
struct GradeStage {
    QString name;
    bool enabled = true;
    // Gets what the stage before it gets; the changes of all such neighbours add up.
    bool parallel = false;
    ColorCorrection correction;
    GradeCurves curves;
    GradeLut lut;
    GradeWindow window;
    GradeQualifier qualifier;
    // By GradePart. While a tool has keys they count instead of its numbers above
    // (of a table its amount, of the qualifier not the switches).
    std::array<GradeKeys, GradeKeyedParts> keys;

    bool hasKeys() const;
    // As it is at a frame, without keys but those of the window.
    GradeStage at(std::int64_t frame) const;
    // `next` is what at(frame) became by an edit: a tool with keys gets one there.
    void edit(const GradeStage& next, std::int64_t frame);
    std::vector<std::int64_t> keyFrames(GradePart part) const;
    bool hasKey(GradePart part, std::int64_t frame) const;
    // The first key of a tool animates it, without the last it stays as it is there.
    void toggleKey(GradePart part, std::int64_t frame);
    // Not past its neighbours.
    void moveKey(GradePart part, std::int64_t from, std::int64_t to);
    KeyframeInterpolation interpolationAt(GradePart part, std::int64_t frame) const;
    void setInterpolation(GradePart part, std::int64_t frame, KeyframeInterpolation interpolation);

    // False when it changes nothing: no pass.
    bool isActive() const { return enabled && (hasKeys() || !correction.isIdentity() || !curves.isIdentity() || lut.isActive()); }
    bool isKeyed() const { return window.isActive() || qualifier.isActive(); }
    // The stage on the current picture.
    void append(EffectChain* chain, const GradeFrame& frame) const;

    QJsonObject toJson() const;
    static GradeStage fromJson(const QJsonObject& object);

    bool operator==(const GradeStage& o) const {
        return name == o.name && enabled == o.enabled && parallel == o.parallel && correction == o.correction && curves == o.curves &&
               lut == o.lut && window == o.window && qualifier == o.qualifier && keys == o.keys;
    }
    bool operator!=(const GradeStage& o) const { return !(*this == o); }

private:
    void appendChange(EffectChain* chain, bool linear) const;
    void appendKey(EffectChain* chain, const GradeFrame& frame) const;
    std::vector<float> numbers(GradePart part) const;
    void setNumbers(GradePart part, const std::vector<float>& numbers);
    void moveKeys(const std::function<void(KeyframeTrack&)>& change);
    friend struct ColorGrade;
};

// The grade of the Color page for one clip: its own steps "on top" of the
// clip's VFX (the effect graph), not nodes in it. It works in the working
// colour space of the timeline settings (scene-linear, ACEScct, LogC, ...),
// before the output transform. Everything runs as kernels of an EffectChain, so
// viewer, export and CPU reference are the same.
//
// The stages run one after another. A run of parallel stages gets one input, and
// the sum of what each of them changes goes on to the next one.
struct ColorGrade {
    static constexpr int MaximumStages = 24;

    std::vector<GradeStage> stages{GradeStage()}; // never empty
    bool enabled = true;

    // False when off or neutral: the stage is skipped (no pass).
    bool isActive() const;
    bool isTimeDependent() const;
    // Something has keys.
    bool isAnimated() const;
    // As it is at a frame (source frames), without keys but those of the windows.
    ColorGrade at(std::int64_t frame) const;
    // The passes for one frame; empty when !isActive().
    EffectChain chain(const GradeFrame& frame = {}) const;
    // What makes the picture stage `stage` gets (the first of its parallel ones).
    ColorGrade before(int stage) const;
    // The grade as a table over 0..1, in ACEScct for a linear working space (its
    // comment says so). Without the windows: a table knows no place.
    CubeLut::Handle baked(const QString& name, int points, bool linear) const;

    // The keys on another timeline rate, or where `place` puts them (a retimed clip).
    ColorGrade rescaled(const FrameRate& from, const FrameRate& to) const;
    ColorGrade withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const;

    QJsonObject toJson() const;
    // Also the single stage of projects before there were several.
    static ColorGrade fromJson(const QJsonObject& object);
    static bool isGrade(const QJsonObject& object);

    bool operator==(const ColorGrade& other) const { return enabled == other.enabled && stages == other.stages; }
    bool operator!=(const ColorGrade& other) const { return !(*this == other); }
};
