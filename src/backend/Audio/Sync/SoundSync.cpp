#include "SoundSync.h"

#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Dsp/Fft.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace SoundSync {

namespace {

constexpr int SampleRate = 8000; // speech and claps lie below 4 kHz
constexpr int Window = SampleRate / Rate;
constexpr int SlowChanges = Rate / 2; // half a second to either side
constexpr int Block = 2048;
constexpr int Bins = Block + 1;
constexpr int ShortestOverlap = Rate; // one second
constexpr int Neighbours = Rate / 4;  // around the best distance, part of the same peak

using Transform = Fft<2 * Block>;

// Half a spectrum of real values: the other half mirrors it.
struct Spectra {
    std::vector<float> re;
    std::vector<float> im;
    int count = 0;
};

// Blocks of `values`, `length` long each and `Block` apart, from `first` on.
Spectra spectraOf(const SoundCourse& values, int first, int count, int length) {
    Spectra all;
    all.count = count;
    all.re.resize(static_cast<std::size_t>(count) * Bins);
    all.im.resize(all.re.size());
    const auto data = std::make_unique<Transform::Spectrum>();
    const auto room = std::make_unique<Transform::Spectrum>();
    const long long size = static_cast<long long>(values.size());
    for (int block = 0; block < count; ++block) {
        data->fill(0.0F);
        const long long start = static_cast<long long>(first + block) * Block;
        for (long long index = std::max(0LL, -start); index < length && start + index < size; ++index) {
            (*data)[static_cast<std::size_t>(index)] = values[static_cast<std::size_t>(start + index)];
        }
        Transform::forward(*data, *room);
        std::copy_n(data->begin(), Bins, all.re.begin() + static_cast<std::ptrdiff_t>(block) * Bins);
        std::copy_n(data->begin() + 2 * Block, Bins, all.im.begin() + static_cast<std::ptrdiff_t>(block) * Bins);
    }
    return all;
}

std::vector<double> energyUpTo(const SoundCourse& values) {
    std::vector<double> sums(values.size() + 1, 0.0);
    for (std::size_t index = 0; index < values.size(); ++index) {
        sums[index + 1] = sums[index] + static_cast<double>(values[index]) * values[index];
    }
    return sums;
}

} // namespace

SoundCourse courseOf(const AudioSourceRef& source, const std::atomic<bool>& cancelled) {
    AudioSourceReader reader;
    if (!reader.open(source, SampleRate)) {
        return {};
    }
    SoundCourse course;
    std::vector<float> samples(static_cast<std::size_t>(Window) * 200 * 2);
    while (!cancelled) {
        const int frames = reader.read(samples.data(), Window * 200);
        for (int start = 0; start + Window <= frames; start += Window) {
            float sum = 0.0F;
            for (int index = 2 * start; index < 2 * (start + Window); ++index) {
                sum += samples[static_cast<std::size_t>(index)] * samples[static_cast<std::size_t>(index)];
            }
            // Loudness as it is heard: a soft and a loud recording look alike.
            course.push_back(std::log10(sum / (2 * Window) + 1.0e-7F));
        }
        if (frames < Window * 200) {
            break;
        }
    }
    if (cancelled) {
        return {};
    }
    // Without what changes slowly: room, distance, automatic gain.
    std::vector<double> sums(course.size() + 1, 0.0);
    for (std::size_t index = 0; index < course.size(); ++index) {
        sums[index + 1] = sums[index] + static_cast<double>(course[index]);
    }
    const int size = static_cast<int>(course.size());
    for (int index = 0; index < size; ++index) {
        const int from = std::max(0, index - SlowChanges);
        const int to = std::min(size, index + SlowChanges + 1);
        course[static_cast<std::size_t>(index)] -=
            static_cast<float>((sums[static_cast<std::size_t>(to)] - sums[static_cast<std::size_t>(from)]) / (to - from));
    }
    return course;
}

std::optional<Match> match(const SoundCourse& a, const SoundCourse& b, const std::atomic<bool>& cancelled) {
    const int sizeA = static_cast<int>(a.size());
    const int sizeB = static_cast<int>(b.size());
    if (std::min(sizeA, sizeB) < ShortestOverlap) {
        return std::nullopt;
    }
    const std::vector<double> energyA = energyUpTo(a);
    const std::vector<double> energyB = energyUpTo(b);
    if (energyA.back() < 1.0e-3 || energyB.back() < 1.0e-3) {
        return std::nullopt;
    }
    const int blocksA = (sizeA + Block - 1) / Block;
    const int blocksB = (sizeB + Block - 1) / Block;
    const Spectra of = spectraOf(a, 0, blocksA, Block);
    const Spectra with = spectraOf(b, -1, blocksB + 1, 2 * Block); // the first begins one block early

    // Sum over n of a[n] * b[n + lag], for every lag at which enough of them
    // overlap. By chance the likeness of a short overlap is higher, so it is
    // weighed by the root of the length.
    const int firstLag = -sizeA + ShortestOverlap;
    const int lastLag = sizeB - ShortestOverlap;
    std::vector<float> weighed(static_cast<std::size_t>(lastLag - firstLag + 1), 0.0F);
    const auto likenessAt = [&](int lag, double sum) {
        const int from = std::max(0, -lag);
        const int to = std::min(sizeA, sizeB - lag);
        const double energy = (energyA[static_cast<std::size_t>(to)] - energyA[static_cast<std::size_t>(from)]) *
                              (energyB[static_cast<std::size_t>(to + lag)] - energyB[static_cast<std::size_t>(from + lag)]);
        return std::pair(energy > 1.0e-9 ? sum / std::sqrt(energy) : 0.0, to - from);
    };
    const auto data = std::make_unique<Transform::Spectrum>();
    const auto room = std::make_unique<Transform::Spectrum>();
    for (int distance = -blocksA; distance < blocksB; ++distance) {
        if (cancelled) {
            return std::nullopt;
        }
        data->fill(0.0F);
        float* re = data->data();
        float* im = re + 2 * Block;
        for (int block = std::max(0, -1 - distance); block < blocksA && block + distance < blocksB; ++block) {
            const float* ar = of.re.data() + static_cast<std::ptrdiff_t>(block) * Bins;
            const float* ai = of.im.data() + static_cast<std::ptrdiff_t>(block) * Bins;
            const float* br = with.re.data() + static_cast<std::ptrdiff_t>(block + distance + 1) * Bins;
            const float* bi = with.im.data() + static_cast<std::ptrdiff_t>(block + distance + 1) * Bins;
            for (int bin = 0; bin < Bins; ++bin) {
                re[bin] += ar[bin] * br[bin] + ai[bin] * bi[bin];
                im[bin] += ar[bin] * bi[bin] - ai[bin] * br[bin];
            }
        }
        for (int bin = 1; bin < Block; ++bin) {
            re[2 * Block - bin] = re[bin];
            im[2 * Block - bin] = -im[bin];
        }
        Transform::inverse(*data, *room);
        for (int index = 0; index < Block; ++index) {
            const int lag = distance * Block + index;
            if (lag >= firstLag && lag <= lastLag) {
                const auto [likeness, overlap] = likenessAt(lag, static_cast<double>(re[index]) / (2 * Block));
                weighed[static_cast<std::size_t>(lag - firstLag)] = static_cast<float>(likeness * std::sqrt(static_cast<double>(overlap)));
            }
        }
    }
    const auto best = std::max_element(weighed.begin(), weighed.end());
    const int place = static_cast<int>(best - weighed.begin());
    float second = 0.0F;
    for (int index = 0; index < static_cast<int>(weighed.size()); ++index) {
        if (std::abs(index - place) > Neighbours) {
            second = std::max(second, weighed[static_cast<std::size_t>(index)]);
        }
    }
    // Between two values: the top of the parabola through three.
    double fine = 0.0;
    if (place > 0 && place + 1 < static_cast<int>(weighed.size())) {
        const double left = best[-1];
        const double right = best[1];
        const double bend = left - 2.0 * *best + right;
        fine = bend < 0.0 ? std::clamp(0.5 * (left - right) / bend, -0.5, 0.5) : 0.0;
    }
    const int lag = firstLag + place;
    Match found;
    // What is at n in `a` is at n + lag in `b`: `b` began earlier by the lag.
    found.seconds = -(lag + fine) / Rate;
    const int overlap = std::min(sizeA, sizeB - lag) - std::max(0, -lag);
    found.likeness = std::max(0.0, static_cast<double>(*best) / std::sqrt(static_cast<double>(overlap)));
    found.distinction = second > 0.0F ? static_cast<double>(*best) / second : 100.0;
    return found;
}

namespace {

// Two seconds: longer than a room rings, so its echo is one of many phases.
constexpr int FineRate = 16000;
constexpr int FinePoints = 32768;
constexpr int FineReach = FineRate / 16; // 60 ms to either side of the match
constexpr int FinePlaces = 9;
using FineTransform = Fft<FinePoints>;
using FineSpectrum = FineTransform::Spectrum;

// Where both are loud, one place in each part of what they share; in values
// of the course of `a`.
std::vector<int> loudPlaces(const SoundCourse& a, const SoundCourse& b, int lag) {
    constexpr int Length = FinePoints * Rate / FineRate;
    const int from = std::max(0, -lag);
    const int to = std::min(static_cast<int>(a.size()), static_cast<int>(b.size()) - lag) - Length;
    std::vector<int> places;
    if (to < from) {
        return places;
    }
    const std::vector<double> loudA = energyUpTo(a);
    const std::vector<double> loudB = energyUpTo(b);
    const int parts = std::min(FinePlaces, (to - from) / Length + 1);
    for (int part = 0; part < parts; ++part) {
        const int first = from + static_cast<int>(static_cast<long long>(to - from) * part / parts);
        const int last = from + static_cast<int>(static_cast<long long>(to - from) * (part + 1) / parts);
        double best = -1.0;
        int place = first;
        for (int at = first; at <= last; at += Rate / 10) {
            const auto sum = [at](const std::vector<double>& sums, int shift) {
                return sums[static_cast<std::size_t>(at + shift + Length)] - sums[static_cast<std::size_t>(at + shift)];
            };
            const double both = std::min(sum(loudA, 0), sum(loudB, lag));
            if (both > best) {
                best = both;
                place = at;
            }
        }
        places.push_back(place);
    }
    return places;
}

// Two seconds from `frame` on, faded at both ends.
bool listen(AudioSourceReader& reader, qint64 frame, std::vector<float>& stereo, FineSpectrum& data) {
    data.fill(0.0F);
    if (!reader.seek(std::max<qint64>(0, frame))) {
        return false;
    }
    const int skipped = static_cast<int>(std::max<qint64>(0, -frame));
    const int frames = reader.read(stereo.data(), std::max(0, FinePoints - skipped));
    for (int index = 0; index < frames; ++index) {
        const int at = index + skipped;
        const float fade = 0.5F - 0.5F * std::cos(6.2831853F * static_cast<float>(at) / static_cast<float>(FinePoints));
        data[static_cast<std::size_t>(at)] = fade * (stereo[static_cast<std::size_t>(2 * index)] + stereo[static_cast<std::size_t>(2 * index + 1)]);
    }
    return frames > FinePoints / 2;
}

} // namespace

std::optional<double> refine(const Recording& a, const Recording& b, const Match& match, const std::atomic<bool>& cancelled) {
    AudioSourceReader readA;
    AudioSourceReader readB;
    if (!readA.open(a.source, FineRate) || !readB.open(b.source, FineRate)) {
        return std::nullopt;
    }
    // What is at n in `a` is at n + shift in `b`.
    const qint64 shift = -std::llround(match.seconds * FineRate);
    std::vector<float> stereo(static_cast<std::size_t>(2 * FinePoints));
    const auto of = std::make_unique<FineSpectrum>();
    const auto with = std::make_unique<FineSpectrum>();
    const auto room = std::make_unique<FineSpectrum>();
    std::vector<double> found; // samples beside the match
    int heard = 0;
    for (const int place : loudPlaces(a.course, b.course, -static_cast<int>(std::lround(match.seconds * Rate)))) {
        const qint64 frame = static_cast<qint64>(place) * FineRate / Rate;
        if (cancelled) {
            return std::nullopt;
        }
        if (!listen(readA, frame, stereo, *of) || !listen(readB, frame + shift, stereo, *with)) {
            continue;
        }
        ++heard;
        FineTransform::forward(*of, *room);
        FineTransform::forward(*with, *room);
        float* ar = of->data();
        float* ai = ar + FinePoints;
        const float* br = with->data();
        const float* bi = br + FinePoints;
        // Only the phase between them. Where there is next to nothing (hum
        // filters, codecs) noise would decide it: such frequencies count less.
        constexpr int Low = static_cast<int>(90LL * FinePoints / FineRate);
        constexpr int High = static_cast<int>(7000LL * FinePoints / FineRate);
        double mean = 0.0;
        for (int bin = Low; bin < High; ++bin) {
            const float re = ar[bin] * br[bin] + ai[bin] * bi[bin];
            const float im = ar[bin] * bi[bin] - ai[bin] * br[bin];
            ar[bin] = re;
            ai[bin] = im;
            mean += std::sqrt(static_cast<double>(re) * re + static_cast<double>(im) * im);
        }
        const auto floor = static_cast<float>(1.0e-3 * mean / (High - Low) + 1.0e-20);
        double power = 0.0;
        for (int bin = 0; bin <= FinePoints / 2; ++bin) {
            if (bin < Low || bin >= High) {
                ar[bin] = ai[bin] = 0.0F;
            } else {
                const float weight = 1.0F / (std::sqrt(ar[bin] * ar[bin] + ai[bin] * ai[bin]) + floor);
                ar[bin] *= weight;
                ai[bin] *= weight;
                power += static_cast<double>(ar[bin]) * ar[bin] + static_cast<double>(ai[bin]) * ai[bin];
            }
            if (bin > 0 && bin < FinePoints / 2) {
                ar[FinePoints - bin] = ar[bin];
                ai[FinePoints - bin] = -ai[bin];
            }
        }
        FineTransform::inverse(*of, *room);
        const auto at = [ar](int lag) { return static_cast<double>(ar[lag < 0 ? lag + FinePoints : lag]); };
        int best = 0;
        for (int lag = -FineReach; lag <= FineReach; ++lag) {
            best = at(lag) > at(best) ? lag : best;
        }
        // By chance no lag gets far above what random phases add up to.
        const double chance = std::sqrt(2.0 * power);
        if (at(best) < 5.5 * chance) {
            continue;
        }
        const double bend = at(best - 1) - 2.0 * at(best) + at(best + 1);
        found.push_back(best + (bend < 0.0 ? std::clamp(0.5 * (at(best - 1) - at(best + 1)) / bend, -0.5, 0.5) : 0.0));
    }
    if (found.empty() || (heard > 1 && found.size() < 2)) { // one alone may be chance
        return std::nullopt;
    }
    // Two clocks drift apart over hours: the middle one, if most lie near it.
    std::sort(found.begin(), found.end());
    const double middle = found[found.size() / 2];
    const auto near = std::count_if(found.begin(), found.end(), [middle](double each) { return std::abs(each - middle) < FineRate * 0.004; });
    if (2 * near <= static_cast<std::ptrdiff_t>(found.size())) {
        return std::nullopt;
    }
    return -(static_cast<double>(shift) + middle) / FineRate;
}

} // namespace SoundSync
