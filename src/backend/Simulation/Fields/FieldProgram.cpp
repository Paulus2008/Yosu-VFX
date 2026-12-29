#include "FieldProgram.h"

#include "FlowNoise.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>

namespace {

using Op = FieldProgram::Op;
using Name = FieldProgram::Name;

constexpr bool takesTwo(Op op) { return op >= Op::Add && op <= Op::Curl; }
constexpr bool takesThree(Op op) { return op >= Op::Choose; }

// What an operation gives: as wide as what it gets, or always one of the two.
bool isVectorOf(Op op, bool any) {
    switch (op) {
    case Op::Dot:
    case Op::Noise:
    case Op::Length:
    case Op::X:
    case Op::Y:
    case Op::Z: return false;
    case Op::Cross:
    case Op::Curl:
    case Op::Vector: return true;
    default: return any;
    }
}

struct Function {
    std::string_view name;
    int least; // arguments; one less than `most`: the last one is 0
    int most;
    std::array<int, 3> after; // Op after each of them, -1: none yet
};
constexpr int at(Op op) { return static_cast<int>(op); }
constexpr Function Functions[] = {
    {"vec", 3, 3, {-1, -1, at(Op::Vector)}},       {"vec3", 3, 3, {-1, -1, at(Op::Vector)}},
    {"dot", 2, 2, {-1, at(Op::Dot), -1}},          {"cross", 2, 2, {-1, at(Op::Cross), -1}},
    {"length", 1, 1, {at(Op::Length), -1, -1}},    {"normalize", 1, 1, {at(Op::Unit), -1, -1}},
    {"min", 2, 2, {-1, at(Op::Least), -1}},        {"max", 2, 2, {-1, at(Op::Most), -1}},
    {"clamp", 3, 3, {-1, at(Op::Most), at(Op::Least)}}, {"mix", 3, 3, {-1, -1, at(Op::Mix)}},
    {"smoothstep", 3, 3, {-1, -1, at(Op::Smooth)}}, {"step", 2, 2, {-1, at(Op::LessEqual), -1}},
    {"abs", 1, 1, {at(Op::Absolute), -1, -1}},     {"sign", 1, 1, {at(Op::Sign), -1, -1}},
    {"floor", 1, 1, {at(Op::Floor), -1, -1}},      {"fract", 1, 1, {at(Op::Fraction), -1, -1}},
    {"sqrt", 1, 1, {at(Op::Root), -1, -1}},        {"exp", 1, 1, {at(Op::Exponential), -1, -1}},
    {"log", 1, 1, {at(Op::Logarithm), -1, -1}},    {"sin", 1, 1, {at(Op::Sine), -1, -1}},
    {"cos", 1, 1, {at(Op::Cosine), -1, -1}},       {"tan", 1, 1, {at(Op::Tangent), -1, -1}},
    {"atan2", 2, 2, {-1, at(Op::Arc), -1}},        {"pow", 2, 2, {-1, at(Op::Power), -1}},
    {"noise", 1, 2, {-1, at(Op::Noise), -1}},      {"curl", 1, 2, {-1, at(Op::Curl), -1}},
};
struct Known {
    std::string_view name;
    Name what;
    bool vector;
    int part; // Op X, Y or Z after it, -1: all
};
constexpr Known Names[] = {
    {"pos", Name::Position, true, -1}, {"vel", Name::Velocity, true, -1}, {"x", Name::Position, false, at(Op::X)}, {"y", Name::Position, false, at(Op::Y)},
    {"z", Name::Position, false, at(Op::Z)}, {"density", Name::Density, false, -1}, {"temperature", Name::Temperature, false, -1}, {"fuel", Name::Fuel, false, -1},
    {"time", Name::Time, false, -1}, {"a", Name::A, false, -1}, {"b", Name::B, false, -1}, {"c", Name::C, false, -1},
};

// Recursive descent; writes the program as it reads.
class Reader final {
public:
    Reader(std::string_view text, std::vector<float>& code) : text_(text), code_(code) {}

    bool read(bool* vector) {
        while (isAssignment()) {
            const std::string name = word();
            const bool taken = name == "pi" || std::any_of(std::begin(Names), std::end(Names), [&](const Known& k) { return k.name == name; }) ||
                               std::any_of(locals_.begin(), locals_.end(), [&](const auto& local) { return local.first == name; });
            if (taken) {
                return fail("\"" + name + "\" is a name already");
            }
            take('=');
            bool wide = false;
            if (!choice(&wide)) {
                return false;
            }
            locals_.emplace_back(name, wide);
            if (!take(';')) {
                return fail("a ; is missing");
            }
        }
        if (!choice(vector)) {
            return false;
        }
        take(';');
        space();
        return at_ == text_.size() || fail("\"" + std::string(text_.substr(at_, 12)) + "\" does not belong here");
    }
    const std::string& error() const { return error_; }

private:
    bool fail(std::string what) {
        if (error_.empty()) {
            error_ = std::move(what);
        }
        return false;
    }
    void space() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) {
            ++at_;
        }
    }
    bool take(std::string_view sign) {
        space();
        if (text_.substr(at_, sign.size()) != sign) {
            return false;
        }
        at_ += sign.size();
        return true;
    }
    bool take(char sign) { return take(std::string_view(&sign, 1)); }
    static bool isLetter(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
    std::string word() {
        space();
        std::string name;
        while (at_ < text_.size() && (isLetter(text_[at_]) || (!name.empty() && std::isdigit(static_cast<unsigned char>(text_[at_]))))) {
            name += static_cast<char>(std::tolower(static_cast<unsigned char>(text_[at_++])));
        }
        return name;
    }
    bool isAssignment() {
        const std::size_t from = at_;
        const bool named = !word().empty();
        space();
        const bool set = named && at_ < text_.size() && text_[at_] == '=' && text_.substr(at_, 2) != "==";
        at_ = from;
        return set;
    }

    bool put(Op op, float value = 0.0F) {
        code_.push_back(static_cast<float>(op));
        if (op <= Op::Pick) {
            code_.push_back(value);
            ++depth_;
        } else {
            depth_ -= takesThree(op) ? 2 : takesTwo(op) ? 1 : 0;
        }
        if (depth_ > FieldProgram::MostStack || code_.size() > static_cast<std::size_t>(FieldProgram::MostNumbers)) {
            return fail("the expression is too long");
        }
        return true;
    }
    using Part = bool (Reader::*)(bool*);
    // left, then as many right ones as there are signs.
    bool chain(bool* wide, Part part, std::initializer_list<std::pair<std::string_view, Op>> signs) {
        if (!(this->*part)(wide)) {
            return false;
        }
        for (;;) {
            const auto sign = std::find_if(signs.begin(), signs.end(), [this](const auto& s) { return take(s.first); });
            if (sign == signs.end()) {
                return true;
            }
            bool right = false;
            if (!(this->*part)(&right) || !put(sign->second)) {
                return false;
            }
            *wide = *wide || right;
        }
    }

    bool choice(bool* wide) {
        // Brackets and ? go deeper by themselves; no text may go deeper than the stack of the CPU.
        if (++nested_ > 64) {
            return fail("the expression is too deep");
        }
        const bool read = either(wide) && chosen(wide);
        --nested_;
        return read;
    }
    bool chosen(bool* wide) {
        if (!take('?')) {
            return true;
        }
        bool yes = false;
        bool no = false;
        if (!choice(&yes)) {
            return false;
        }
        if (!take(':')) {
            return fail("a : is missing");
        }
        if (!choice(&no)) {
            return false;
        }
        *wide = *wide || yes || no;
        return put(Op::Choose);
    }
    bool either(bool* wide) { return chain(wide, &Reader::both, {{"||", Op::Either}}); }
    bool both(bool* wide) { return chain(wide, &Reader::compared, {{"&&", Op::Both}}); }
    bool compared(bool* wide) {
        if (!sum(wide)) {
            return false;
        }
        struct Sign {
            std::string_view text;
            Op op;
            bool turned;
        };
        for (const Sign& sign : {Sign{"<=", Op::LessEqual, false}, Sign{">=", Op::Less, true}, Sign{"==", Op::Equal, false}, Sign{"!=", Op::Equal, true}, Sign{"<", Op::Less, false},
                                 Sign{">", Op::LessEqual, true}}) {
            if (take(sign.text)) {
                bool right = false;
                if (!sum(&right) || !put(sign.op)) {
                    return false;
                }
                *wide = *wide || right;
                return !sign.turned || put(Op::Not);
            }
        }
        return true;
    }
    bool sum(bool* wide) { return chain(wide, &Reader::product, {{"+", Op::Add}, {"-", Op::Subtract}}); }
    bool product(bool* wide) { return chain(wide, &Reader::signedOne, {{"*", Op::Multiply}, {"/", Op::Divide}, {"%", Op::Modulo}}); }
    bool signedOne(bool* wide) {
        if (++nested_ > 64) {
            return fail("the expression is too deep");
        }
        bool read = false;
        if (take('-')) {
            read = signedOne(wide) && put(Op::Negate);
        } else if (take('+')) {
            read = signedOne(wide);
        } else if (take('!')) {
            read = signedOne(wide) && put(Op::Not);
        } else {
            read = power(wide);
        }
        --nested_;
        return read;
    }
    bool power(bool* wide) { // -x^2 is -(x^2), 2^3^2 is 2^(3^2)
        if (!withParts(wide)) {
            return false;
        }
        if (!take('^')) {
            return true;
        }
        bool right = false;
        const bool read = signedOne(&right) && put(Op::Power);
        *wide = *wide || right;
        return read;
    }
    bool withParts(bool* wide) {
        if (!one(wide)) {
            return false;
        }
        while (take('.')) {
            const std::string part = word();
            if (part != "x" && part != "y" && part != "z") {
                return fail("after a . comes x, y or z");
            }
            if (!put(static_cast<Op>(at(Op::X) + (part[0] - 'x')))) {
                return false;
            }
            *wide = false;
        }
        return true;
    }
    bool one(bool* wide) {
        *wide = false;
        if (take('(')) {
            return choice(wide) && (take(')') || fail("a ) is missing"));
        }
        space();
        const char next = at_ < text_.size() ? text_[at_] : '\0';
        if (std::isdigit(static_cast<unsigned char>(next)) || next == '.') {
            float number = 0.0F;
            const auto [end, state] = std::from_chars(text_.data() + at_, text_.data() + text_.size(), number);
            if (state != std::errc()) {
                return fail("a number cannot be read");
            }
            at_ = static_cast<std::size_t>(end - text_.data());
            return put(Op::Constant, number);
        }
        const std::string name = word();
        if (name.empty()) {
            return fail(next == '\0' ? std::string("something is missing at the end") : "\"" + std::string(1, next) + "\" does not belong here");
        }
        if (take('(')) {
            return called(name, wide);
        }
        if (name == "pi") {
            return put(Op::Constant, 3.14159265358979F);
        }
        for (std::size_t i = 0; i < locals_.size(); ++i) {
            if (locals_[i].first == name) {
                *wide = locals_[i].second;
                return put(Op::Pick, static_cast<float>(i));
            }
        }
        for (const Known& known : Names) {
            if (known.name == name) {
                *wide = known.vector;
                return put(Op::Load, static_cast<float>(known.what)) && (known.part < 0 || put(static_cast<Op>(known.part)));
            }
        }
        return fail("\"" + name + "\" is not known");
    }
    // Of a number, which is there three times, not of the vector that would be.
    static Op ofNumbers(Op op) { return op == Op::Length ? Op::Absolute : op == Op::Unit ? Op::Sign : op == Op::Dot ? Op::Multiply : op; }
    bool called(const std::string& name, bool* wide) {
        const auto function = std::find_if(std::begin(Functions), std::end(Functions), [&](const Function& f) { return f.name == name; });
        if (function == std::end(Functions)) {
            return fail("there is no function \"" + name + "\"");
        }
        bool any = false;
        Op last = Op::Constant;
        for (int argument = 0; argument < function->most; ++argument) {
            bool own = false;
            if (argument > 0 && !take(',')) {
                if (argument < function->least) {
                    return fail(name + "() needs " + std::to_string(function->least) + " values");
                }
                put(Op::Constant, 0.0F);
            } else if (!choice(&own)) {
                return false;
            }
            any = any || own;
            if (const int after = function->after[static_cast<std::size_t>(argument)]; after >= 0) {
                last = any ? static_cast<Op>(after) : ofNumbers(static_cast<Op>(after));
                if (!put(last)) {
                    return false;
                }
            }
        }
        *wide = isVectorOf(last, any);
        return take(')') || fail("a ) is missing after " + name + "(");
    }

    std::string_view text_;
    std::vector<float>& code_;
    std::size_t at_ = 0;
    int depth_ = 0;
    int nested_ = 0;
    std::vector<std::pair<std::string, bool>> locals_; // one place of the stack each, from the bottom on
    std::string error_;
};

float dividedBy(float a, float b) { return b == 0.0F ? 0.0F : a / b; }
float powerOf(float a, float b) {
    return a < 0.0F && b != std::floor(b) ? 0.0F : a == 0.0F ? (b == 0.0F ? 1.0F : 0.0F) : std::pow(a, b);
}
template <typename Each>
Vec3 each(const Vec3& a, Each&& f) { return {f(a.x), f(a.y), f(a.z)}; }
template <typename Each>
Vec3 each(const Vec3& a, const Vec3& b, Each&& f) { return {f(a.x, b.x), f(a.y, b.y), f(a.z, b.z)}; }
Vec3 wide(float value) { return {value, value, value}; }

Vec3 ofTwo(Op op, const Vec3& a, const Vec3& b) {
    switch (op) {
    case Op::Add: return a + b;
    case Op::Subtract: return a - b;
    case Op::Multiply: return each(a, b, [](float x, float y) { return x * y; });
    case Op::Divide: return each(a, b, dividedBy);
    case Op::Modulo: return each(a, b, [](float x, float y) { return x - y * std::floor(dividedBy(x, y)); });
    case Op::Power: return each(a, b, powerOf);
    case Op::Least: return each(a, b, [](float x, float y) { return std::min(x, y); });
    case Op::Most: return each(a, b, [](float x, float y) { return std::max(x, y); });
    case Op::Less: return each(a, b, [](float x, float y) { return x < y ? 1.0F : 0.0F; });
    case Op::LessEqual: return each(a, b, [](float x, float y) { return x <= y ? 1.0F : 0.0F; });
    case Op::Equal: return each(a, b, [](float x, float y) { return x == y ? 1.0F : 0.0F; });
    case Op::Both: return each(a, b, [](float x, float y) { return x != 0.0F && y != 0.0F ? 1.0F : 0.0F; });
    case Op::Either: return each(a, b, [](float x, float y) { return x != 0.0F || y != 0.0F ? 1.0F : 0.0F; });
    case Op::Arc: return each(a, b, [](float x, float y) { return x == 0.0F && y == 0.0F ? 0.0F : std::atan2(x, y); });
    case Op::Dot: return wide(dot(a, b));
    case Op::Cross: return cross(a, b);
    case Op::Noise: return wide(turningNoise(a, b.x, 0U));
    default: return curlNoise(a, b.x);
    }
}
Vec3 ofOne(Op op, const Vec3& a) {
    switch (op) {
    case Op::Negate: return a * -1.0F;
    case Op::Not: return each(a, [](float x) { return x == 0.0F ? 1.0F : 0.0F; });
    case Op::Absolute: return each(a, [](float x) { return std::abs(x); });
    case Op::Sign: return each(a, [](float x) { return x > 0.0F ? 1.0F : x < 0.0F ? -1.0F : 0.0F; });
    case Op::Floor: return each(a, [](float x) { return std::floor(x); });
    case Op::Fraction: return each(a, [](float x) { return x - std::floor(x); });
    case Op::Root: return each(a, [](float x) { return std::sqrt(std::max(x, 0.0F)); });
    case Op::Exponential: return each(a, [](float x) { return std::exp(std::min(x, 60.0F)); });
    case Op::Logarithm: return each(a, [](float x) { return x > 0.0F ? std::log(x) : 0.0F; });
    case Op::Sine: return each(a, [](float x) { return std::sin(x); });
    case Op::Cosine: return each(a, [](float x) { return std::cos(x); });
    case Op::Tangent: return each(a, [](float x) { return std::tan(x); });
    case Op::Length: return wide(length(a));
    case Op::Unit: return length(a) > 1e-12F ? a * (1.0F / length(a)) : Vec3{};
    case Op::X: return wide(a.x);
    case Op::Y: return wide(a.y);
    default: return wide(a.z);
    }
}
Vec3 ofThree(Op op, const Vec3& a, const Vec3& b, const Vec3& c) {
    switch (op) {
    case Op::Choose: return {a.x != 0.0F ? b.x : c.x, a.y != 0.0F ? b.y : c.y, a.z != 0.0F ? b.z : c.z};
    case Op::Vector: return {a.x, b.x, c.x};
    case Op::Mix: return a + each(b - a, c, [](float x, float y) { return x * y; });
    default:
        return each(each(c - a, b - a, dividedBy), [](float x) {
            const float t = std::clamp(x, 0.0F, 1.0F);
            return t * t * (3.0F - 2.0F * t);
        });
    }
}

} // namespace

std::optional<FieldProgram> FieldProgram::compile(std::string_view text, std::string* error) {
    FieldProgram made;
    Reader reader(text, made.code_);
    if (reader.read(&made.vector_)) {
        return made;
    }
    if (error) {
        *error = reader.error();
    }
    return std::nullopt;
}

Vec3 FieldProgram::run(const float* code, std::size_t numbers, const FieldPlace& place, const Vec3& abc) {
    std::array<Vec3, MostStack> stack{};
    std::size_t used = 0;
    for (std::size_t i = 0; i < numbers; ++i) {
        const auto op = static_cast<Op>(static_cast<int>(code[i]));
        if (op == Op::Constant) {
            stack[used++] = wide(code[++i]);
        } else if (op == Op::Pick) {
            const Vec3 picked = stack[static_cast<std::size_t>(code[++i])];
            stack[used++] = picked;
        } else if (op == Op::Load) {
            const float values[] = {place.density, place.temperature, place.fuel, place.seconds, abc.x, abc.y, abc.z};
            const auto name = static_cast<std::size_t>(code[++i]);
            stack[used++] = name == 0 ? place.position : name == 1 ? place.velocity : wide(values[name - 2]);
        } else if (takesThree(op)) {
            used -= 2;
            stack[used - 1] = ofThree(op, stack[used - 1], stack[used], stack[used + 1]);
        } else if (takesTwo(op)) {
            --used;
            stack[used - 1] = ofTwo(op, stack[used - 1], stack[used]);
        } else {
            stack[used - 1] = ofOne(op, stack[used - 1]);
        }
    }
    const Vec3 value = used > 0 ? stack[used - 1] : Vec3{};
    return each(value, [](float x) { return std::isnan(x) ? 0.0F : std::clamp(x, -1.0e6F, 1.0e6F); });
}
