#pragma once

#include "backend/OpenFx/OfxPlugin.h"

#include <QString>

#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

struct OfxFrameInput;
struct OfxRecipe;

// RGBA, 32-bit float, straight alpha, the top row first.
struct OfxPixels {
    float* data = nullptr; // null: nothing is connected
    int width = 0;
    int height = 0;
    std::size_t floats() const noexcept { return static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4; }
};

// A running plugin: one instance of it, for one thread.
class OfxInstance final {
public:
    // Null with `error`.
    static std::unique_ptr<OfxInstance> create(std::shared_ptr<const OfxPluginInfo> plugin, QString* error);
    ~OfxInstance();
    OfxInstance(const OfxInstance&) = delete;
    OfxInstance& operator=(const OfxInstance&) = delete;

    // `inputs` by the clips of the plugin, `others` by OfxRecipe::others, `output` in
    // the size of the first one that is there. `cancelled` ends it early.
    bool render(const OfxRecipe& recipe, const std::vector<OfxPixels>& inputs, const std::vector<OfxPixels>& others, const OfxPixels& output,
                const std::atomic<bool>& cancelled, QString* error);

    // Which other frames it wants for `recipe` (its rows in `clips` say what is
    // connected), the nearest first, `most` at most. Without rows.
    std::vector<OfxFrameInput> framesNeeded(const OfxRecipe& recipe, std::size_t most);

private:
    struct State;
    explicit OfxInstance(std::unique_ptr<State> state);

    std::unique_ptr<State> state_;
};

// Every plugin of `file` as it describes itself. Loads it: only for a process that may
// die of it (OfxLibrary).
std::vector<OfxPluginInfo> describeOfxBinary(const QString& file, QString* error);
