#pragma once

#include <QJsonArray>
#include <QString>

#include <vector>

struct MathFrame;

// Expressions that drive parameters of a node (expression linking). A link
// replaces the value shown at a frame:
//
//   v = expression(value, frame, time, width, height)
//   v = f(v)   with `node`: f is the function of that Math node
//
// `value` is the parameter's own (keyframed) value, so an expression can
// scale or offset an animation. Pure data; EffectStack::valuesOf() evaluates.
struct ParameterLink {
    int valueIndex = -1; // EffectInstance::values
    QString expression;  // empty = "value"
    int node = 0;        // id of a Math node; 0 = none

    bool operator==(const ParameterLink& other) const {
        return valueIndex == other.valueIndex && expression == other.expression && node == other.node;
    }
};

class ParameterLinks final {
public:
    bool isEmpty() const noexcept { return links_.empty(); }
    const std::vector<ParameterLink>& all() const noexcept { return links_; }
    const ParameterLink* find(int valueIndex) const;
    // Adds or replaces the link of its value; one without expression and
    // node removes it.
    void set(ParameterLink link);
    bool remove(int valueIndex);
    // Drops the links to Math node `node` (it was deleted).
    void removeNode(int node);

    // The value of `link` before the Math node; `value` if the expression is
    // invalid (*error says why).
    static float evaluate(const ParameterLink& link, float value, const MathFrame& frame,
                          QString* error = nullptr);

    // [{"value", "expression", "node"}, ...]
    QJsonArray toJson() const;
    static ParameterLinks fromJson(const QJsonArray& array);

    bool operator==(const ParameterLinks& other) const { return links_ == other.links_; }

private:
    std::vector<ParameterLink> links_; // sorted by valueIndex
};
