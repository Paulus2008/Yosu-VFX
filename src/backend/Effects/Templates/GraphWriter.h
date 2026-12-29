#pragma once

#include "backend/Effects/Roto/BezierPath.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Simulation/SimulationParameters.h"

#include <QSize>
#include <QString>

#include <array>
#include <initializer_list>
#include <utility>
#include <vector>

// Writes the graph of a template: nodes by catalog id, values by name. Lengths
// are pixels of a picture with 1080 lines, positions count from its middle, y
// down; they come out as the node wants them for the real size.
class GraphWriter final {
public:
    using Values = std::initializer_list<std::pair<const char*, float>>;
    using Rgb = std::array<float, 3>;
    struct Box {
        float x = 0.0F; // of the middle
        float y = 0.0F;
        float width = 0.0F;
        float height = 0.0F;
    };

    // `start`: the frame of the source at which the clip begins. Times count from it.
    GraphWriter(const QSize& size, const FrameRate& rate, qint64 start = 0);

    float width() const noexcept { return width_; } // 1080 lines high
    double framesPerSecond() const { return rate_.framesPerSecond(); }
    float start() const noexcept { return static_cast<float>(start_); }
    float pixels(float length) const noexcept { return length * pixel_; }
    float shareX(float x) const noexcept { return 0.5F + x / width_; }
    static float shareY(float y) noexcept { return 0.5F + y / 1080.0F; }

    // Nodes; each returns its id.
    int node(const char* effectId, Values values = {});
    int after(int source, const char* effectId, Values values = {}); // wired into Main
    int words(const QString& text, float size, float x, float y, Values values = {}); // over what is wired into Main
    int solid(const Rgb& colour, float opacity = 1.0F);
    int rectangle(const Box& box, Values values = {});
    int ellipse(const Box& box, Values values = {});
    // One mask of several shapes; see roundedBox() and round().
    int shapes(std::vector<BezierShape> shapes, Values values = {});
    // A Simulation Subnet; the nodes until leave() lie in it, its Sim Input and Sim
    // Output among them. output() is one of its outputs, as a source for wire().
    int enter(Values values = {});
    void leave() { container_ = 0; }
    static int output(int container, SimulationOutput output) { return EffectStack::endpointOf(container, static_cast<int>(output)); }
    // `above` over `below`, only inside `mask` if there is one.
    int over(int below, int above, int mask = EffectStack::Unconnected, Values values = {});

    BezierShape roundedBox(const Box& box, float radius, ShapeCombine combine = ShapeCombine::Add) const;
    BezierShape round(const Box& box, ShapeCombine combine = ShapeCombine::Add) const { return roundedBox(box, 1e6F, combine); }

    void wire(int source, int target, int port = EffectPorts::Main);
    void say(int node, const QString& text) { at(node).text = text; }
    void font(int node, const QString& family) { at(node).font = family; }
    void set(int node, const char* value, float to);
    void colour(int node, const char* value, const Rgb& to);
    void key(int node, const char* value, double seconds, float to, KeyframeInterpolation interpolation = KeyframeInterpolation::EaseInOut);
    // `value` in the expression is what the inspector shows (ParameterLinks.h), `time`
    // counts from the start of the clip.
    void drive(int node, const char* value, const QString& expression);
    // Fill, outline and shadow of a text at once.
    void fadeIn(int text, double from, double to);

    // The graph, `output` into Media Out.
    EffectStack take(int output);

private:
    int indexOf(int node, const char* value) const;
    EffectInstance& at(int node);

    float width_;
    float pixel_;
    FrameRate rate_;
    qint64 start_ = 0;
    int container_ = 0;
    std::vector<EffectInstance> nodes_; // node id - 1
};
