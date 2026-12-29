#pragma once

#include "backend/Time/ClipRetime.h"

#include <memory>
#include <vector>

struct ClipMarker;
struct ColorGrade;
struct EffectInstance;
class EffectStack;

// What a clip was before its speed was changed. Another speed is always made
// out of this, never out of the last one: frames are whole numbers, and a
// slider that passes a hundred speeds on its way would round a hundred times
// (and two keys that met on one frame would stay one). So 100 % -> any ->
// 100 % brings back every number.
//
// Each part remembers what was made of it. Where the clip has something else by
// now - it was trimmed, a key was set - that part starts from there. Lives in
// memory only; a project keeps the result.
struct ClipRetimeOrigin {
    // The frames a part counts in.
    struct Base {
        ClipRetime retime;
        int start = 0; // sourceStartFrame
        int frames = 0;
    };
    template<typename T>
    struct Part {
        Base base;
        T was;
        T made;
    };
    struct Place {
        int start = 0;
        int frames = 0;
        bool operator==(const Place& other) const noexcept { return start == other.start && frames == other.frames; }
    };

    Part<Place> place;
    Part<std::shared_ptr<const EffectInstance>> look;
    Part<std::shared_ptr<const EffectStack>> effects;
    Part<std::shared_ptr<const ColorGrade>> grade;
    Part<std::vector<ClipMarker>> markers;
};
