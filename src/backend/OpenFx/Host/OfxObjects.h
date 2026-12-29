#pragma once

#include "OfxProperties.h"

#include "third_party/openfx/ofxImageEffect.h"

#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// What the handles of the effect and the parameter suite point at.

struct OfxParameter {
    std::string name;
    std::string type;
    OfxProperties properties;
    std::array<double, 4> value{};
    std::string text;

    // Values of a type; 0: none (a group, a button).
    static int dimensionOf(std::string_view type) noexcept;
    static bool isWhole(std::string_view type) noexcept;
    static bool isText(std::string_view type) noexcept;
};

// A picture as a plugin sees it: from the bottom row up, whole.
struct OfxPicture {
    void* bottom = nullptr;
    int rowBytes = 0;
    int width = 0;
    int height = 0;
    std::string depth;
    std::string components;
    bool premultiplied = false;
    std::string identity;
};

struct OfxClip {
    std::string name;
    OfxProperties properties;
    OfxPicture picture; // of the render under way; no `bottom`: not connected
    std::vector<std::pair<long, OfxPicture>> others; // at other frames, by their distance

    const OfxPicture& at(long offset) const;
};

// A plugin as it describes itself, or one instance of it. The handles of the effect
// and of its parameters are both this.
struct OfxEffect {
    OfxProperties properties;
    OfxProperties parameterProperties;
    std::deque<OfxParameter> parameters; // handles stay where they are
    std::deque<OfxClip> clips;
    double time = 0.0;
    double first = 0.0; // the frames of the clip it is on
    double frames = 1.0;
    double scale = 1.0; // pixels of the picture per pixel of the timeline
    std::atomic<bool> aborted{false};
    std::string message; // the last a plugin gave out

    // Pictures plugins hold, dropped with them if they forget.
    std::mutex mutex;
    std::map<OfxPropertySetHandle, std::unique_ptr<OfxProperties>> held;

    OfxImageEffectHandle handle() noexcept { return reinterpret_cast<OfxImageEffectHandle>(this); }
    static OfxEffect* of(OfxImageEffectHandle handle) noexcept { return reinterpret_cast<OfxEffect*>(handle); }
    static OfxEffect* of(OfxParamSetHandle handle) noexcept { return reinterpret_cast<OfxEffect*>(handle); }

    OfxParameter* parameter(std::string_view name);
    OfxClip* clip(std::string_view name);
    // Properties and parameters as `other` has them, in their default state.
    void inherit(const OfxEffect& other);
};
