#pragma once

#include <array>
#include <string_view>

// How two clips meet at a cut (TimelineClip::transition). All kinds run in
// the composition's mix pass (kernel Mix in working_effects.comp, CPU:
// FrameComposition::mixReference), so viewer and export share them; the
// progress comes from the timeline frame, i.e. from the master clock.
enum class TransitionKind {
    CrossDissolve = 0, // weighted blend of both clips
    DipToBlack = 1,    // outgoing fades to black, incoming fades up from it
    DipToWhite = 2,    // the same through white
    Wipe = 3,          // an edge sweeps over the picture (left to right), incoming behind it
    Slide = 4,         // incoming slides in (from the right) over the outgoing
    Push = 5,          // incoming pushes the outgoing out (to the left)
    DipToColor = 6,    // through TransitionShape::colour
    Iris = 7,          // a circle opens from the middle
    Clock = 8,         // a hand sweeps around the middle, clockwise from the top
    Zoom = 9,          // the camera moves through one picture into the other
    WhipPan = 10,      // one fast turn of the camera
    MorphCut = 11,     // the picture moves from one to the other (optical flow): hides a jump cut
    LensBlur = 12,     // out of focus, the pictures change, back into focus
    LightLeak = 13,    // light falls on the film while it dissolves
    FilmBurn = 14,     // the film melts away
    Glitch = 15,       // torn rows, colours apart
    Split = 16,        // the picture is cut along a slanted line, its halves part
    CameraPush = 17    // both pictures stand in space, the camera flies past one to the other
};

inline constexpr std::array<TransitionKind, 18> transitionKinds{
    TransitionKind::CrossDissolve, TransitionKind::DipToBlack, TransitionKind::DipToWhite, TransitionKind::DipToColor,
    TransitionKind::Wipe,          TransitionKind::Iris,       TransitionKind::Clock,      TransitionKind::Slide,
    TransitionKind::Push,          TransitionKind::Zoom,       TransitionKind::WhipPan,    TransitionKind::MorphCut,
    TransitionKind::LensBlur,      TransitionKind::LightLeak,  TransitionKind::FilmBurn,   TransitionKind::Glitch,
    TransitionKind::Split,         TransitionKind::CameraPush};

// Those that need a second clip: a fade over what lies below has none that
// could be moved into it, and dips have a fade of their own.
constexpr bool isFadeKind(TransitionKind kind) noexcept {
    return kind != TransitionKind::DipToWhite && kind != TransitionKind::DipToColor && kind != TransitionKind::MorphCut;
}

// Stable id (project files, drag and drop).
constexpr std::string_view transitionKindId(TransitionKind kind) noexcept {
    switch (kind) {
    case TransitionKind::CrossDissolve: return "crossDissolve";
    case TransitionKind::DipToBlack: return "dipToBlack";
    case TransitionKind::DipToWhite: return "dipToWhite";
    case TransitionKind::Wipe: return "wipe";
    case TransitionKind::Slide: return "slide";
    case TransitionKind::Push: return "push";
    case TransitionKind::DipToColor: return "dipToColor";
    case TransitionKind::Iris: return "iris";
    case TransitionKind::Clock: return "clockWipe";
    case TransitionKind::Zoom: return "smoothZoom";
    case TransitionKind::WhipPan: return "whipPan";
    case TransitionKind::MorphCut: return "morphCut";
    case TransitionKind::LensBlur: return "lensBlur";
    case TransitionKind::LightLeak: return "lightLeak";
    case TransitionKind::FilmBurn: return "filmBurn";
    case TransitionKind::Glitch: return "rgbGlitch";
    case TransitionKind::Split: return "splitDiagonal";
    case TransitionKind::CameraPush: return "cameraPush";
    }
    return "crossDissolve";
}

// Unknown ids (newer projects) fall back to a cross dissolve.
constexpr TransitionKind transitionKindFromId(std::string_view id) noexcept {
    for (const TransitionKind kind : transitionKinds) {
        if (transitionKindId(kind) == id) {
            return kind;
        }
    }
    return TransitionKind::CrossDissolve;
}

// Direction the edge or the picture moves in without TransitionShape::turn,
// degrees: 0 = to the right, 90 = down.
constexpr float transitionDirection(TransitionKind kind) noexcept {
    switch (kind) {
    case TransitionKind::Slide:
    case TransitionKind::Push: return 180.0F;
    case TransitionKind::Clock: return 270.0F;
    case TransitionKind::Split: return 30.0F;
    default: return 0.0F;
    }
}

// The look of a transition; which kind uses what is in has(). Lengths in pixels
// of the timeline format.
struct TransitionShape {
    static constexpr float MaximumSoftness = 500.0F;
    static constexpr float MaximumBorder = 500.0F;

    float turn = 0.0F;        // degrees added to transitionDirection(), clockwise
    float softness = 0.0F;    // width of the soft edge
    float borderWidth = 0.0F; // a line along the edge
    // Of that line, of the dip, of the light; working space, may exceed 1 (HDR).
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F};
    float motionBlur = 0.0F;  // open shutter, 0..1 frames (0.5 = 180 degrees)
    float amount = 0.5F;      // 0..1: depth of the zoom and of space, blur of the lens, light, damage

    enum class Part { Direction, Edge, Colour, MotionBlur, Amount }; // Edge: softness and border
    static constexpr bool has(TransitionKind kind, Part part) noexcept {
        using K = TransitionKind;
        const bool wipe = kind == K::Wipe || kind == K::Iris || kind == K::Clock || kind == K::Split;
        const bool light = kind == K::LightLeak || kind == K::FilmBurn;
        switch (part) {
        case Part::Direction:
            return kind == K::Wipe || kind == K::Clock || kind == K::Split || kind == K::Slide || kind == K::Push || kind == K::WhipPan || kind == K::LightLeak || kind == K::CameraPush;
        case Part::Edge: return wipe;
        case Part::Colour: return wipe || light || kind == K::DipToColor;
        case Part::MotionBlur: return kind == K::Slide || kind == K::Push || kind == K::Zoom || kind == K::WhipPan || kind == K::CameraPush;
        case Part::Amount: return light || kind == K::Zoom || kind == K::WhipPan || kind == K::LensBlur || kind == K::Glitch || kind == K::CameraPush;
        }
        return false;
    }
    // As a kind begins.
    static constexpr TransitionShape of(TransitionKind kind) noexcept {
        TransitionShape shape;
        if (kind == TransitionKind::Zoom || kind == TransitionKind::WhipPan || kind == TransitionKind::CameraPush) {
            shape.motionBlur = 0.5F;
        } else if (kind == TransitionKind::Split) {
            shape.borderWidth = 6.0F;
        } else if (kind == TransitionKind::LightLeak || kind == TransitionKind::FilmBurn) {
            shape.colour = {1.0F, 0.42F, 0.1F};
        } else if (kind == TransitionKind::DipToColor) {
            shape.colour = {0.1F, 0.2F, 0.6F};
        }
        return shape;
    }

    bool operator==(const TransitionShape& other) const noexcept {
        return turn == other.turn && softness == other.softness && borderWidth == other.borderWidth &&
               colour == other.colour && motionBlur == other.motionBlur && amount == other.amount;
    }
    bool operator!=(const TransitionShape& other) const noexcept { return !(*this == other); }
};

// Where a transition lies: half on each side of the cut, all behind it (the
// outgoing clip runs on), or all before it (the incoming one starts early).
enum class TransitionAlignment { Center = 0, StartAtCut = 1, EndAtCut = 2 };

// What a clip stores per cut and per fade.
struct TransitionStyle {
    TransitionKind kind = TransitionKind::CrossDissolve;
    TransitionShape shape;
    TransitionAlignment alignment = TransitionAlignment::Center; // not of a fade

    // Of `frames` frames, those before the cut.
    constexpr int framesBefore(int frames) const noexcept {
        return alignment == TransitionAlignment::Center ? frames / 2 : alignment == TransitionAlignment::EndAtCut ? frames : 0;
    }

    constexpr TransitionStyle() noexcept = default;
    constexpr TransitionStyle(TransitionKind which) noexcept : kind(which), shape(TransitionShape::of(which)) {} // NOLINT: a kind is its plain style
    constexpr TransitionStyle(TransitionKind which, const TransitionShape& look,
                              TransitionAlignment where = TransitionAlignment::Center) noexcept
        : kind(which), shape(look), alignment(where) {}
    bool operator==(const TransitionStyle& other) const noexcept {
        return kind == other.kind && shape == other.shape && alignment == other.alignment;
    }
    bool operator!=(const TransitionStyle& other) const noexcept { return !(*this == other); }
};
