#pragma once

#include "CaptionTrack.h"
#include "backend/Effects/Stack/EffectStack.h"

// Captions as nodes over the picture: the same letters, in the viewer and in an
// export, as those of a Text node.
namespace CaptionPicture {

// Lines longer than CaptionStyle::lineLength broken between words.
QString broken(const QString& text, int lineLength);
// `size`: of the timeline; the graph takes the picture and hands it on with the text.
EffectStack graph(const QString& text, const CaptionStyle& style, const QSize& size, const FrameRate& rate);

} // namespace CaptionPicture
