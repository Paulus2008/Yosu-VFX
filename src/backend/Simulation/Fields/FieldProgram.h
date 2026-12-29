#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Where and when a field is read, and what is there.
struct FieldPlace {
    Vec3 position;
    Vec3 velocity;
    float density = 0.0F; // of smoke; of a liquid and of grains 1
    float temperature = 0.0F;
    float fuel = 0.0F;
    float seconds = 0.0F; // since the start of the simulation
};

// A field written as an expression: "curl(pos * 2, time) * density + vec(0, 1, 0)".
//
//   names      pos vel x y z density temperature fuel time a b c pi
//   operators  + - * / % ^  < <= > >= == !=  && || !  ? :  .x .y .z
//   functions  vec(x, y, z) dot cross length normalize min max clamp mix smoothstep step
//              abs sign floor fract sqrt exp log sin cos tan atan2 pow
//              noise(p[, t]) curl(p[, t])
//   lines      name = expression;  before the last one
//
// Everything is three numbers wide, a scalar has the same one three times: one kind of
// value, one stack, the same few lines here and in Shaders/Simulation/fields.glsl. What has
// no value (1 / 0, the root of -1) is 0, what comes out lies within 1e6.
class FieldProgram final {
public:
    enum class Op : std::uint8_t {
        Constant, Load, Pick, // what follows: a number, a Name, a place on the stack
        // of two
        Add, Subtract, Multiply, Divide, Modulo, Power, Least, Most, Less, LessEqual, Equal, Both, Either, Arc, Dot, Cross, Noise, Curl,
        // of one
        Negate, Not, Absolute, Sign, Floor, Fraction, Root, Exponential, Logarithm, Sine, Cosine, Tangent, Length, Unit, X, Y, Z,
        // of three
        Choose, Vector, Mix, Smooth
    };
    enum class Name : std::uint8_t { Position, Velocity, Density, Temperature, Fuel, Time, A, B, C };
    static constexpr int MostNumbers = 256;
    static constexpr int MostStack = 16;

    // Empty with `error` set if it cannot be read.
    static std::optional<FieldProgram> compile(std::string_view text, std::string* error = nullptr);

    bool isVector() const noexcept { return vector_; } // else a scalar
    const std::vector<float>& code() const noexcept { return code_; }

    // `abc`: the values of the names a, b and c.
    static Vec3 run(const float* code, std::size_t numbers, const FieldPlace& place, const Vec3& abc);
    Vec3 at(const FieldPlace& place, const Vec3& abc = {}) const { return run(code_.data(), code_.size(), place, abc); }

private:
    std::vector<float> code_;
    bool vector_ = false;
};
