#include "MathCurve.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace {

constexpr float Limit = 1e30F;
constexpr float Pi = 3.14159265358979F;
constexpr float E = 2.71828182845905F;

float finite(float value) {
    if (std::isnan(value)) {
        return 0.0F;
    }
    return std::clamp(value, -Limit, Limit);
}

// The op semantics; working_effects.comp (curveOp) mirrors them.
float power(float a, float b) {
    if (a > 0.0F) {
        return std::pow(a, b);
    }
    if (a == 0.0F) {
        return b > 0.0F ? 0.0F : (b == 0.0F ? 1.0F : Limit);
    }
    if (std::floor(b) != b) {
        return 0.0F; // negative base, fractional power: undefined
    }
    const float magnitude = std::pow(-a, b);
    return std::fmod(std::abs(b), 2.0F) == 1.0F ? -magnitude : magnitude;
}

float divide(float a, float b) {
    if (b == 0.0F) {
        return a == 0.0F ? 0.0F : (a > 0.0F ? Limit : -Limit);
    }
    return a / b;
}

QString number(float value) {
    return QString::number(static_cast<double>(value), 'g', 4);
}

QString tr(const char* text) {
    return QCoreApplication::translate("MathCurve", text);
}

// Emits ops while it parses (recursive descent, postfix output) and tracks
// the stack depth the program needs.
class Builder {
public:
    void constant(float value) {
        ops_.push_back(static_cast<float>(MathOp::Constant));
        ops_.push_back(value);
        grow(1);
    }
    void x() {
        ops_.push_back(static_cast<float>(MathOp::X));
        grow(1);
    }
    void variable(int slot) {
        ops_.push_back(static_cast<float>(MathOp::Variable));
        ops_.push_back(static_cast<float>(slot));
        grow(1);
    }
    // Binary ops pop two and push one; unary ops keep the depth.
    void op(MathOp op) {
        ops_.push_back(static_cast<float>(op));
        switch (op) {
        case MathOp::Add:
        case MathOp::Subtract:
        case MathOp::Multiply:
        case MathOp::Divide:
        case MathOp::Power:
        case MathOp::Min:
        case MathOp::Max:
            grow(-1);
            break;
        default:
            break;
        }
    }
    bool fits() const {
        return depth_ == 1 && maximum_ <= MathCurve::MaximumStack &&
               static_cast<int>(ops_.size()) <= MathCurve::MaximumProgramFloats;
    }
    const std::vector<float>& ops() const noexcept { return ops_; }

private:
    void grow(int delta) {
        depth_ += delta;
        maximum_ = std::max(maximum_, depth_);
    }
    std::vector<float> ops_;
    int depth_ = 0;
    int maximum_ = 0;
};

class Parser {
public:
    Parser(const QString& text, const MathSymbols& symbols, Builder* out)
        : text_(text), symbols_(symbols), out_(out) {}

    bool parse(QString* error) {
        skip();
        if (atEnd()) {
            return fail(tr("The expression is empty."), error);
        }
        if (!expression() || (skip(), !atEnd())) {
            if (error_.isEmpty()) {
                error_ = tr("Unexpected \"%1\" at %2.").arg(text_.mid(position_, 1)).arg(position_ + 1);
            }
            return fail(error_, error);
        }
        return true;
    }

private:
    bool fail(const QString& message, QString* error) {
        if (error) {
            *error = message;
        }
        return false;
    }
    bool atEnd() const { return position_ >= text_.size(); }
    QChar peek() const { return atEnd() ? QChar() : text_[position_]; }
    void skip() {
        while (!atEnd() && text_[position_].isSpace()) {
            ++position_;
        }
    }
    bool take(QChar c) {
        skip();
        if (peek() == c) {
            ++position_;
            return true;
        }
        return false;
    }
    bool startsPrimary() {
        skip();
        const QChar c = peek();
        return c.isDigit() || c == QLatin1Char('.') || c.isLetter() || c == QLatin1Char('(');
    }

    bool expression() {
        if (!term()) {
            return false;
        }
        for (;;) {
            if (take(QLatin1Char('+'))) {
                if (!term()) return false;
                out_->op(MathOp::Add);
            } else if (take(QLatin1Char('-'))) {
                if (!term()) return false;
                out_->op(MathOp::Subtract);
            } else {
                return true;
            }
        }
    }
    bool term() {
        if (!unary()) {
            return false;
        }
        for (;;) {
            if (take(QLatin1Char('*'))) {
                if (!unary()) return false;
                out_->op(MathOp::Multiply);
            } else if (take(QLatin1Char('/'))) {
                if (!unary()) return false;
                out_->op(MathOp::Divide);
            } else if (startsPrimary()) { // implicit product: 2x, 3(x + 1)
                if (!power()) return false;
                out_->op(MathOp::Multiply);
            } else {
                return true;
            }
        }
    }
    bool unary() {
        if (take(QLatin1Char('-'))) {
            if (!unary()) return false;
            out_->op(MathOp::Negate);
            return true;
        }
        if (take(QLatin1Char('+'))) {
            return unary();
        }
        return power();
    }
    bool power() {
        if (!primary()) {
            return false;
        }
        if (take(QLatin1Char('^'))) { // right-associative, binds tighter than unary minus
            if (!unary()) return false;
            out_->op(MathOp::Power);
        }
        return true;
    }
    bool primary() {
        skip();
        const QChar c = peek();
        if (c.isDigit() || c == QLatin1Char('.')) {
            return numberLiteral();
        }
        if (c.isLetter()) {
            return name();
        }
        if (take(QLatin1Char('('))) {
            if (!expression()) return false;
            if (!take(QLatin1Char(')'))) {
                error_ = tr("Missing \")\".");
                return false;
            }
            return true;
        }
        error_ = atEnd() ? tr("The expression ends too early.")
                         : tr("Unexpected \"%1\" at %2.").arg(c).arg(position_ + 1);
        return false;
    }
    bool numberLiteral() {
        const int start = position_;
        while (!atEnd() && (peek().isDigit() || peek() == QLatin1Char('.'))) {
            ++position_;
        }
        // Exponent: 1e3, 2.5E-2 (an "e" without digits is Euler's number).
        if (!atEnd() && (peek() == QLatin1Char('e') || peek() == QLatin1Char('E'))) {
            int look = position_ + 1;
            if (look < text_.size() && (text_[look] == QLatin1Char('+') || text_[look] == QLatin1Char('-'))) {
                ++look;
            }
            if (look < text_.size() && text_[look].isDigit()) {
                position_ = look;
                while (!atEnd() && peek().isDigit()) {
                    ++position_;
                }
            }
        }
        bool ok = false;
        const float value = text_.mid(start, position_ - start).toFloat(&ok);
        if (!ok) {
            error_ = tr("\"%1\" is not a number.").arg(text_.mid(start, position_ - start));
            return false;
        }
        out_->constant(value);
        return true;
    }
    bool name() {
        const int start = position_;
        while (!atEnd() && (peek().isLetterOrNumber() || peek() == QLatin1Char('_'))) {
            ++position_;
        }
        const QString word = text_.mid(start, position_ - start).toLower();
        for (const MathSymbol& symbol : symbols_) {
            if (word == symbol.name) {
                if (symbol.slot < 0) {
                    out_->constant(symbol.value);
                } else {
                    out_->variable(symbol.slot);
                }
                return true;
            }
        }
        if (word == QLatin1String("x")) { out_->x(); return true; }
        if (word == QLatin1String("pi")) { out_->constant(Pi); return true; }
        if (word == QLatin1String("e")) { out_->constant(E); return true; }
        if (word == QLatin1String("clamp")) {
            return clampCall();
        }
        struct Function {
            const char* name;
            MathOp op;
            int arguments;
        };
        static const Function functions[] = {
            {"exp", MathOp::Exp, 1},   {"ln", MathOp::Log, 1},    {"log", MathOp::Log, 1},
            {"sqrt", MathOp::Sqrt, 1}, {"abs", MathOp::Abs, 1},   {"sin", MathOp::Sin, 1},
            {"cos", MathOp::Cos, 1},   {"tan", MathOp::Tan, 1},   {"floor", MathOp::Floor, 1},
            {"min", MathOp::Min, 2},   {"max", MathOp::Max, 2},   {"pow", MathOp::Power, 2}};
        for (const Function& function : functions) {
            if (word != QLatin1String(function.name)) {
                continue;
            }
            if (!take(QLatin1Char('('))) {
                error_ = tr("\"%1\" needs \"(\".").arg(word);
                return false;
            }
            for (int argument = 0; argument < function.arguments; ++argument) {
                if (argument > 0 && !take(QLatin1Char(','))) {
                    error_ = tr("\"%1\" takes %2 arguments.").arg(word).arg(function.arguments);
                    return false;
                }
                if (!expression()) return false;
            }
            if (!take(QLatin1Char(')'))) {
                error_ = tr("Missing \")\" after the arguments of \"%1\".").arg(word);
                return false;
            }
            out_->op(function.op);
            return true;
        }
        QStringList names{QStringLiteral("x")};
        for (const MathSymbol& symbol : symbols_) {
            names << symbol.name;
        }
        error_ = tr("Unknown name \"%1\" (use %2, pi, e and exp, ln, sqrt, abs, sin, cos, tan, "
                    "floor, min, max, pow, clamp).")
                     .arg(word, names.join(QStringLiteral(", ")));
        return false;
    }
    // clamp(v, low, high) = min(max(v, low), high): no op of its own.
    bool clampCall() {
        if (!take(QLatin1Char('(')) || !expression()) {
            return clampError();
        }
        for (const MathOp op : {MathOp::Max, MathOp::Min}) {
            if (!take(QLatin1Char(',')) || !expression()) {
                return clampError();
            }
            out_->op(op);
        }
        return take(QLatin1Char(')')) || clampError();
    }
    bool clampError() {
        if (error_.isEmpty()) {
            error_ = tr("\"clamp\" is used as clamp(value, low, high).");
        }
        return false;
    }

    const QString& text_;
    const MathSymbols& symbols_;
    Builder* out_;
    int position_ = 0;
    QString error_;
};

} // namespace

MathSymbols frameSymbols(const MathFrame& frame) {
    return {{QStringLiteral("frame"), frame.frame},
            {QStringLiteral("time"), frame.time},
            {QStringLiteral("width"), frame.width},
            {QStringLiteral("height"), frame.height}};
}

float MathCurve::evaluate(const float* program, const float* variables, int count) {
    const int length = static_cast<int>(program[0]);
    const float* ops = program + HeaderFloats;
    float stack[MaximumStack];
    int top = 0;
    for (int i = 0; i < length; ++i) {
        const auto op = static_cast<MathOp>(static_cast<int>(ops[i]));
        float value = 0.0F;
        switch (op) {
        case MathOp::Constant: stack[top++] = ops[++i]; continue;
        case MathOp::X: stack[top++] = variables[0]; continue;
        case MathOp::Variable: {
            const int slot = static_cast<int>(ops[++i]);
            stack[top++] = slot >= 0 && slot < count ? variables[slot] : 0.0F;
            continue;
        }
        case MathOp::Add: value = stack[top - 2] + stack[top - 1]; --top; break;
        case MathOp::Subtract: value = stack[top - 2] - stack[top - 1]; --top; break;
        case MathOp::Multiply: value = stack[top - 2] * stack[top - 1]; --top; break;
        case MathOp::Divide: value = divide(stack[top - 2], stack[top - 1]); --top; break;
        case MathOp::Power: value = power(stack[top - 2], stack[top - 1]); --top; break;
        case MathOp::Min: value = std::min(stack[top - 2], stack[top - 1]); --top; break;
        case MathOp::Max: value = std::max(stack[top - 2], stack[top - 1]); --top; break;
        case MathOp::Negate: value = -stack[top - 1]; break;
        case MathOp::Exp: value = std::exp(std::min(stack[top - 1], 69.0F)); break;
        case MathOp::Log: value = stack[top - 1] > 0.0F ? std::log(stack[top - 1]) : 0.0F; break;
        case MathOp::Sqrt: value = stack[top - 1] >= 0.0F ? std::sqrt(stack[top - 1]) : 0.0F; break;
        case MathOp::Abs: value = std::abs(stack[top - 1]); break;
        case MathOp::Sin: value = std::sin(stack[top - 1]); break;
        case MathOp::Cos: value = std::cos(stack[top - 1]); break;
        case MathOp::Tan: value = std::tan(stack[top - 1]); break;
        case MathOp::Floor: value = std::floor(stack[top - 1]); break;
        }
        stack[top - 1] = finite(value);
    }
    return top > 0 ? finite(stack[top - 1] * program[1] + program[2]) : 0.0F;
}

std::optional<MathCurve> MathCurve::make(MathFunction function, const std::array<float, 3>& p,
                                         const QString& expression, bool normalize,
                                         QString* error, const MathFrame& frame) {
    Builder out;
    MathCurve curve;
    switch (function) {
    case MathFunction::Linear: // p0·x + p1
        out.constant(p[0]); out.x(); out.op(MathOp::Multiply);
        out.constant(p[1]); out.op(MathOp::Add);
        curve.formula_ = QStringLiteral("f(x) = %1·x + %2").arg(number(p[0]), number(p[1]));
        break;
    case MathFunction::Quadratic: // p0·x·x + p1·x + p2
        out.constant(p[0]); out.x(); out.x(); out.op(MathOp::Multiply); out.op(MathOp::Multiply);
        out.constant(p[1]); out.x(); out.op(MathOp::Multiply); out.op(MathOp::Add);
        out.constant(p[2]); out.op(MathOp::Add);
        curve.formula_ = QStringLiteral("f(x) = %1·x² + %2·x + %3")
                             .arg(number(p[0]), number(p[1]), number(p[2]));
        break;
    case MathFunction::Exponential: // p0·e^(p1·x)
        out.constant(p[0]); out.constant(p[1]); out.x(); out.op(MathOp::Multiply);
        out.op(MathOp::Exp); out.op(MathOp::Multiply);
        curve.formula_ = QStringLiteral("f(x) = %1·e^(%2·x)").arg(number(p[0]), number(p[1]));
        break;
    case MathFunction::Logistic: // p0 / (1 + e^(−p1·(x − p2)))
        out.constant(p[0]); out.constant(1.0F);
        out.constant(-p[1]); out.x(); out.constant(p[2]); out.op(MathOp::Subtract);
        out.op(MathOp::Multiply); out.op(MathOp::Exp); out.op(MathOp::Add);
        out.op(MathOp::Divide);
        curve.formula_ = QStringLiteral("f(x) = %1 / (1 + e^(−%2·(x − %3)))")
                             .arg(number(p[0]), number(p[1]), number(p[2]));
        break;
    case MathFunction::Custom: {
        MathSymbols symbols = frameSymbols(frame);
        symbols.push_back({QStringLiteral("a"), p[0]});
        symbols.push_back({QStringLiteral("b"), p[1]});
        symbols.push_back({QStringLiteral("c"), p[2]});
        Parser parser(expression, symbols, &out);
        if (!parser.parse(error)) {
            return std::nullopt;
        }
        curve.formula_ = QStringLiteral("f(x) = %1   (a = %2, b = %3, c = %4)")
                             .arg(expression.simplified(), number(p[0]), number(p[1]),
                                  number(p[2]));
        break;
    }
    }
    if (!out.fits()) {
        if (error) {
            *error = tr("The expression is too long (at most %1 values, %2 nested terms).")
                         .arg(MaximumProgramFloats)
                         .arg(MaximumStack);
        }
        return std::nullopt;
    }
    curve.program_ = {static_cast<float>(out.ops().size()), 1.0F, 0.0F};
    curve.program_.insert(curve.program_.end(), out.ops().begin(), out.ops().end());
    if (normalize) {
        const float f0 = curve(0.0F);
        const float f1 = curve(1.0F);
        if (f1 != f0) {
            curve.program_[1] = 1.0F / (f1 - f0);
            curve.program_[2] = -f0 / (f1 - f0);
            curve.formula_ += QStringLiteral(", normalized: (f(x) − f(0)) / (f(1) − f(0))");
        }
    }
    if (error) {
        error->clear();
    }
    return curve;
}

std::optional<MathCurve> MathCurve::compile(const QString& expression, const MathSymbols& symbols,
                                            QString* error) {
    Builder out;
    Parser parser(expression, symbols, &out);
    if (!parser.parse(error)) {
        return std::nullopt;
    }
    if (!out.fits()) {
        if (error) {
            *error = tr("The expression is too long (at most %1 values, %2 nested terms).")
                         .arg(MaximumProgramFloats)
                         .arg(MaximumStack);
        }
        return std::nullopt;
    }
    MathCurve curve;
    curve.formula_ = expression.simplified();
    curve.program_ = {static_cast<float>(out.ops().size()), 1.0F, 0.0F};
    curve.program_.insert(curve.program_.end(), out.ops().begin(), out.ops().end());
    if (error) {
        error->clear();
    }
    return curve;
}

bool MathCurve::usesTime(const QString& expression) {
    static const QRegularExpression names(QStringLiteral("\\b(frame|time)\\b"),
                                          QRegularExpression::CaseInsensitiveOption);
    return names.match(expression).hasMatch();
}
