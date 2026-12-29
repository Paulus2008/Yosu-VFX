#pragma once

#include <QString>

// The values of a Text node (`text.2d`, Library/TextEffects.cpp) by index.
namespace TextValues {

inline constexpr char EffectId[] = "text.2d";
inline constexpr char Credits[] = "text.credits"; // Scrolling Title: CreditValues
// Nodes with the words, font and look of a title: these and Text 3D.
inline bool isTitle(const QString& effectId) {
    return effectId == QLatin1String(EffectId) || effectId == QLatin1String(Credits) || effectId == QLatin1String("scene3d.text");
}

enum Index : int {
    Bold,
    Italic,
    Size,
    Alignment,
    Tracking,
    LineSpacing,
    PositionX,
    PositionY,
    Rotation,
    Scale,
    Reveal,
    Fill, // r g b
    FillOpacity = Fill + 3,
    UvScale,
    UvX,
    UvY,
    UvRotation,
    OutlineWidth,
    Outline, // r g b
    OutlineOpacity = Outline + 3,
    OutlineSoftness,
    ShadowOpacity,
    ShadowX,
    ShadowY,
    ShadowBlur,
    Shadow, // r g b
    AnchorX = Shadow + 3, // of the Transform section; projects before it have none
    AnchorY,
    TrackMode, // projects before it have no Track port
    TrackX,
    TrackY,
    RevealStyle, // TextProgram::RevealStyle
    RevealOverlap,
    Number, // {number} in the words (Text/TextFields.h)
    Count
};

} // namespace TextValues

// The values of a Scrolling Title (`text.credits`, Library/CreditEffects.cpp).
namespace CreditValues {

enum Index : int {
    Bold,
    Size,
    Heading,
    Alignment,
    Tracking,
    LineSpacing,
    Columns,
    RoleOpacity,
    Timing, // 0 speed, 1 as long as the clip
    Speed,
    Start, // the frame of the source where the roll begins at a speed
    WholePixels,
    PositionX,
    Lean,
    FadeTop,
    FadeBottom,
    LogoHeight,
    Fill, // r g b
    Opacity = Fill + 3,
    Count
};

} // namespace CreditValues
