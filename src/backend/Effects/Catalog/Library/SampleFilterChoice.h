#pragma once

#include "EffectLibrary.h"
#include "backend/Effects/Kernels/SamplingKernels.h"

#include <QCoreApplication>

// The choice of a resampling filter on the nodes that bend a picture.
namespace EffectLibrary {

inline EffectParameter sampleFilterChoice(QString id, int defaultIndex = 1) {
    const auto tr = [](const char* text) { return QCoreApplication::translate("Effects", text); };
    return choice(std::move(id), tr("Filter"), {tr("Bilinear"), tr("Catmull-Rom"), tr("Lanczos3")}, defaultIndex);
}

inline float sampleFilterOf(float choice) {
    return choice > 1.5F ? EffectKernels::SampleFilter::Lanczos3
           : choice > 0.5F ? EffectKernels::SampleFilter::CatmullRom
                           : EffectKernels::SampleFilter::Bilinear;
}

} // namespace EffectLibrary
