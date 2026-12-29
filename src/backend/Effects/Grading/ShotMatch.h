#pragma once

#include "ColorGrade.h"

#include <QImage>

// Matches the colours of one shot to those of another: what share of the picture
// is how dark, per channel, decides three curves; what is left between them in
// chroma goes into the saturation. The result is a stage like any other and can be
// changed by hand.
namespace ShotMatch {

// `source` and `reference`: pictures in the working space, before the new stage.
// Transparent pixels do not count. Nothing for an empty picture.
std::optional<GradeStage> match(const QImage& source, const QImage& reference, bool linear);

// How far the distributions of the channels and the chroma lie apart (mean step, code values): 0 =
// the same.
float difference(const QImage& a, const QImage& b, bool linear);

} // namespace ShotMatch
