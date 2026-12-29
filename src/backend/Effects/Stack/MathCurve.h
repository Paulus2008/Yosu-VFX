#pragma once

#include <QString>

#include <array>
#include <optional>
#include <vector>

// A function f(x) as a small program of floats: the one form the CPU
// reference, the GPU kernels (working_effects.comp, evalCurve) and the plot
// of the Effects page evaluate, so all three show the same value.
//
// Program layout (EffectPass parameters):
//   [length, scale, offset, op, (constant), op, ...]
//   length = number of floats after the header; result = run(x)·scale + offset
//   (scale/offset normalize f to f(0) = 0, f(1) = 1, or are 1 / 0).
// Ops are stack operations on floats (MathOp). Undefined values (log of
// x ≤ 0, sqrt of x < 0, a negative base with a fractional power, 0/0) are 0;
// results are limited to ±1e30 so no NaN or infinity leaves the program.
enum class MathFunction { Linear, Quadratic, Exponential, Logistic, Custom };
inline constexpr int MathFunctionCount = 5;

enum class MathOp {
    Constant = 0, // followed by the constant
    X,
    Add,
    Subtract,
    Multiply,
    Divide,
    Power,
    Negate,
    Exp,
    Log,
    Sqrt,
    Abs,
    Sin,
    Cos,
    Tan,
    Min,
    Max,
    Floor,
    Variable // followed by the slot (pixel programs, MathSymbol::slot)
};

// The frame an expression is evaluated for: the names frame, time (seconds),
// width and height (pixels of the picture). Constant within a program.
struct MathFrame {
    float frame = 0.0F;
    float time = 0.0F;
    float width = 1920.0F;
    float height = 1080.0F;
};

// A name an expression may use (lower case). `slot` < 0: the constant
// `value`; else read at run time from variable `slot` (0 = x).
struct MathSymbol {
    QString name;
    float value = 0.0F;
    int slot = -1;
};
using MathSymbols = std::vector<MathSymbol>;

MathSymbols frameSymbols(const MathFrame& frame);

class MathCurve final {
public:
    static constexpr int HeaderFloats = 3;
    static constexpr int MaximumProgramFloats = 128; // without the header
    static constexpr int MaximumStack = 16;
    static constexpr int MaximumVariables = 16; // slots of a pixel program

    // The functions with their own parameters:
    //   Linear       f = p0·x + p1
    //   Quadratic    f = p0·x² + p1·x + p2
    //   Exponential  f = p0·e^(p1·x)                    (start, rate)
    //   Logistic     f = p0 / (1 + e^(−p1·(x − p2)))     (maximum, steepness, midpoint)
    //   Custom       `expression` in x, with p0..p2 as a, b, c and the
    //                names of `frame`
    // `normalize` maps f(0) → 0 and f(1) → 1 (affine, if f(0) ≠ f(1)).
    // Empty with `error` set if the expression does not parse.
    static std::optional<MathCurve> make(MathFunction function, const std::array<float, 3>& p,
                                         const QString& expression, bool normalize,
                                         QString* error = nullptr, const MathFrame& frame = {});
    // Any expression over `symbols` (Pixel Math, parameter expressions).
    static std::optional<MathCurve> compile(const QString& expression, const MathSymbols& symbols,
                                            QString* error = nullptr);
    // True if the expression names frame or time (it changes over time).
    static bool usesTime(const QString& expression);
    float operator()(float x) const { return evaluate(program_.data(), x); }
    // Runs a program in pass-parameter form (header first): the reference of
    // the GPU's evalCurve.
    static float evaluate(const float* program, float x) { return evaluate(program, &x, 1); }
    // The same with `count` variables (slot 0 = x); unknown slots are 0.
    static float evaluate(const float* program, const float* variables, int count);
    const std::vector<float>& program() const noexcept { return program_; }
    // Readable formula with the current numbers ("f(x) = 2·x + 0.5").
    const QString& formula() const noexcept { return formula_; }

private:
    std::vector<float> program_;
    QString formula_;
};
