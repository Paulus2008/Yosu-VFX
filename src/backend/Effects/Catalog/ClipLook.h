#pragma once

#include "backend/Animation/LevelAutomation.h"
#include "backend/Effects/Composition/LayerLook.h"

#include <QJsonObject>
#include <QSize>
#include <QString>

#include <cstdint>

class EffectDefinition;
struct EffectInstance;

// What every clip has without a node graph: where its picture lies, how it is
// cut and how it goes over what lies below; for a clip with sound, how loud it
// is. It is stored as one node (EffectInstance), so it has the keyframes,
// the parameter editor, the curve editor and the project format of all nodes;
// find() of the catalog knows it, its lists do not.
namespace ClipLook {

inline constexpr const char* PictureId = "clip.picture";
inline constexpr const char* SoundId = "clip.sound";

// Indices into the values of a picture.
enum PictureValue : int {
    PositionX, PositionY, // px of the timeline format, y down
    ScaleLink,            // on: both follow ScaleX
    ScaleX, ScaleY,       // %
    Rotation,             // degrees, clockwise
    AnchorX, AnchorY,     // px from the middle of the picture
    FlipX, FlipY,
    CropLeft, CropRight, CropTop, CropBottom, // % of the picture
    CropSoftness,                             // px
    Opacity,                                  // %
    Blend,                                    // MergeMode
    Scaling                                   // MediaFit
};
enum SoundValue : int { Volume }; // dB

const EffectDefinition* find(const QString& id);
// A node with the values of a clip nobody touched.
EffectInstance blank(bool picture);
// As the project keeps it: values by id, keys. False: not a look.
QJsonObject toJson(const EffectInstance& look);
bool fromJson(const QJsonObject& object, EffectInstance* look);
// Nothing a clip would have to keep.
bool isBlank(const EffectInstance& look);

// The picture at `frame` (EffectContext::sourceFrame). `timeline`: the format
// its lengths are given in. What depends on the file (LayerLook::pixelAspect,
// unit, picture) is the caller's.
LayerLook pictureAt(const EffectInstance& look, std::int64_t frame, const QSize& timeline);
// Nothing of the whole `picture` can be seen at `frame` (LayerLook::isHidden).
bool isHidden(const EffectInstance& look, std::int64_t frame, const PictureShape& picture, const QSize& timeline);
// True if something below may show through it at any time.
bool showsBelow(const EffectInstance& look);
// The volume, its keys moved by `distance` frames.
LevelAutomation volumeOf(const EffectInstance& look, std::int64_t distance);

} // namespace ClipLook
