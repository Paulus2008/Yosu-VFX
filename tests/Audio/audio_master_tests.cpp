// Master stage of the mix without files or device: LFE filter and the phase
// of the mains against it, true peak,
// limiter (against a finer, independent measurement), loudness against the
// test signals of EBU Tech 3341, no allocation while it runs, and its cost.

#include "Support/TestCheck.h"

#include "backend/Audio/Master/BandLimiter.h"
#include "backend/Audio/Master/BusDelay.h"
#include "backend/Audio/Master/LfeCrossover.h"
#include "backend/Audio/Master/LoudnessMeter.h"
#include "backend/Audio/Master/MasterLimiter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <future>
#include <cstdlib>
#include <new>
#include <random>
#include <vector>

using fxtest::check;

static std::atomic<long long> allocations{0};

void* operator new(std::size_t size) {
    ++allocations;
    if (void* memory = std::malloc(size > 0 ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

constexpr double Pi = 3.14159265358979323846;

double decibels(double value) {
    return 20.0 * std::log10(std::max(value, 1e-12));
}

// Planar bus with its memory.
struct Bus {
    Bus(int channels, int frames)
        : samples(static_cast<std::size_t>(channels) * static_cast<std::size_t>(frames)),
          view{samples.data(), channels, frames} {}
    std::vector<float> samples;
    AudioBusView view;
    AudioBusView from(int frame) const { return {view.data + frame, view.channels, view.stride}; }
};

// --- 1. LFE filter -----------------------------------------------------------------

double responseDb(float cutoff, int rate, double hertz) {
    LfeCrossover filter;
    filter.configure(cutoff, rate);
    std::vector<float> samples(static_cast<std::size_t>(rate * 2));
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
        samples[frame] = static_cast<float>(std::sin(2.0 * Pi * hertz * static_cast<double>(frame) / rate));
    }
    const int frames = static_cast<int>(samples.size());
    filter.process({samples.data(), 1, frames}, 0, frames);
    double sum = 0.0;
    for (std::size_t frame = samples.size() / 2; frame < samples.size(); ++frame) {
        sum += static_cast<double>(samples[frame]) * samples[frame];
    }
    return 10.0 * std::log10(2.0 * sum / static_cast<double>(samples.size() / 2));
}

// What the filter does to a channel at `hertz`, from its impulse response.
std::complex<double> responseAt(const float* impulse, int frames, double hertz, int rate) {
    std::complex<double> sum;
    for (int frame = 0; frame < frames; ++frame) {
        sum += static_cast<double>(impulse[frame]) * std::polar(1.0, -2.0 * Pi * hertz * frame / rate);
    }
    return sum;
}

// LFE and mains: one phase at every frequency, so a sound on both adds up.
void testCrossoverPhase() {
    std::printf("== phase of the mains against the LFE\n");
    for (const int rate : {44100, 48000, 96000}) {
        for (const float cutoff : {80.0F, 120.0F}) {
            Bus bus(3, rate / 2);
            for (int channel = 0; channel < 3; ++channel) {
                bus.view.channel(channel)[0] = 1.0F;
            }
            LfeCrossover filter;
            filter.configure(cutoff, rate);
            for (int frame = 0; frame < rate / 2; frame += 700) { // state across blocks
                filter.process(bus.from(frame), 1, std::min(700, rate / 2 - frame));
            }
            double angle = 0.0;
            double level = 0.0;
            for (double hertz = 15.0; hertz < 700.0; hertz *= 1.2) {
                const auto low = responseAt(bus.view.channel(1), rate / 2, hertz, rate);
                for (const int channel : {0, 2}) {
                    const auto main = responseAt(bus.view.channel(channel), rate / 2, hertz, rate);
                    angle = std::max(angle, std::abs(std::arg(low / main)));
                    level = std::max(level, std::abs(decibels(std::abs(main))));
                }
            }
            std::printf("%d Hz at %d: %.3f degrees apart, mains within %.4f dB\n",
                        static_cast<int>(cutoff), rate, angle * 180.0 / Pi, level);
            check(angle < 0.01 && level < 0.01, QStringLiteral("The LFE is out of phase with the mains."));
        }
    }
}

void testCrossover() {
    std::printf("== LFE low-pass\n");
    for (const int rate : {44100, 48000, 96000}) {
        for (const float cutoff : {80.0F, 120.0F}) {
            const double low = responseDb(cutoff, rate, cutoff / 4.0);
            const double at = responseDb(cutoff, rate, cutoff);
            const double octave = responseDb(cutoff, rate, cutoff * 4.0) - responseDb(cutoff, rate, cutoff * 8.0);
            const double voice = responseDb(cutoff, rate, 1000.0);
            std::printf("%d Hz at %d: pass %.2f dB, cutoff %.2f dB, %.1f dB per octave, 1 kHz %.0f dB\n",
                        static_cast<int>(cutoff), rate, low, at, octave, voice);
            check(std::abs(low) < 0.1 && std::abs(at + 6.02) < 0.05 && std::abs(octave - 24.0) < 0.4 &&
                      voice < -70.0,
                  QStringLiteral("Not a Linkwitz-Riley low-pass of 4th order."));
        }
    }
    LfeCrossover off;
    off.configure(0.0F, 48000);
    std::vector<float> samples{0.1F, -0.7F, 0.3F};
    const std::vector<float> before = samples;
    off.process({samples.data(), 3, 1}, 1, 1);
    check(samples == before, QStringLiteral("Switched off, the filter changes samples."));
}

// --- 2. True peak and limiter ----------------------------------------------------------

// Peak between the samples from a sinc much longer than the one of the
// detector, with another window and 32 points each.
double finePeak(const float* samples, int frames) {
    constexpr int Reach = 64;
    constexpr int Points = 32;
    static const auto table = [] {
        std::vector<double> weights(static_cast<std::size_t>(Points * 2 * Reach));
        for (int point = 0; point < Points; ++point) {
            for (int tap = 0; tap < 2 * Reach; ++tap) {
                const double t = tap - (Reach - 1) - static_cast<double>(point) / Points;
                const double sinc = std::abs(t) < 1e-9 ? 1.0 : std::sin(Pi * t) / (Pi * t);
                const double window = std::abs(t) < Reach ? std::pow(std::cos(Pi * t / (2.0 * Reach)), 2) : 0.0;
                weights[static_cast<std::size_t>(point * 2 * Reach + tap)] = sinc * window;
            }
        }
        return weights;
    }();
    double peak = 0.0;
    for (int frame = Reach; frame + Reach < frames; ++frame) {
        // Only where it can matter.
        if (std::max({std::abs(samples[frame - 1]), std::abs(samples[frame]), std::abs(samples[frame + 1]),
                      std::abs(samples[frame + 2])}) < 0.4F * static_cast<float>(peak)) {
            continue;
        }
        for (int point = 0; point < Points; ++point) {
            double sum = 0.0;
            for (int tap = 0; tap < 2 * Reach; ++tap) {
                sum += table[static_cast<std::size_t>(point * 2 * Reach + tap)] *
                       samples[frame - (Reach - 1) + tap];
            }
            peak = std::max(peak, std::abs(sum));
        }
    }
    return peak;
}

// The peak as the standard defines it: the interpolation filter printed in
// ITU-R BS.1770-4, Annex 2, four points per sample.
double standardPeak(const float* samples, int frames) {
    constexpr double Quarter[2][12] = {
        {0.0017089843750, 0.0109863281250, -0.0196533203125, 0.0332031250000, -0.0594482421875,
         0.1373291015625, 0.9721679687500, -0.1022949218750, 0.0476074218750, -0.0266113281250,
         0.0148925781250, -0.0083007812500},
        {-0.0291748046875, 0.0292968750000, -0.0517578125000, 0.0891113281250, -0.1665039062500,
         0.4650878906250, 0.7797851562500, -0.2003173828125, 0.1015625000000, -0.0582275390625,
         0.0330810546875, -0.0189208984375}};
    double peak = 0.0;
    for (int frame = 0; frame + 12 <= frames; ++frame) {
        for (const auto& phase : Quarter) {
            double forward = 0.0;
            double backward = 0.0; // the other two phases are mirrored
            for (int tap = 0; tap < 12; ++tap) {
                forward += phase[tap] * samples[frame + tap];
                backward += phase[11 - tap] * samples[frame + tap];
            }
            peak = std::max({peak, std::abs(forward), std::abs(backward)});
        }
    }
    return peak;
}

void testTruePeak() {
    std::printf("== true peak\n");
    // EBU Tech 3341, 15 to 19: a sine at a quarter of the rate, sampled 45
    // degrees off its peaks, reads 3 dB low in the samples.
    for (const auto& [divisor, phase] : {std::pair(4.0, 0.0), std::pair(4.0, 45.0), std::pair(6.0, 60.0),
                                         std::pair(8.0, 67.5)}) {
        std::vector<float> samples(1000);
        for (std::size_t frame = 0; frame < samples.size(); ++frame) {
            const double fade = std::min(1.0, static_cast<double>(frame) / 300.0);
            samples[frame] = static_cast<float>(
                0.5 * fade * std::sin(2.0 * Pi * static_cast<double>(frame) / divisor + phase * Pi / 180.0));
        }
        TruePeakDetector detector;
        std::vector<float> peaks(samples.size());
        detector.process(0, samples.data(), static_cast<int>(samples.size()), peaks.data());
        const double read = decibels(*std::max_element(peaks.begin(), peaks.end()));
        std::printf("rate / %.0f, %.1f degrees: %.2f dBTP\n", divisor, phase, read);
        check(std::abs(read + 6.02) < 0.05, QStringLiteral("The true peak reads wrong."));
    }
}

// White: up to half the rate. Hot: nothing but full-scale steps of random
// length and tones around the edge of the band limit.
enum class Noise { Dull, White, Hot };

// The band limit of the master in blocks of `block`, in place.
void bandLimit(const Bus& bus, int rate, int block, bool on = true) {
    BandLimiter filter;
    filter.configure(on, rate);
    for (int done = 0; done < bus.view.stride; done += block) {
        filter.process(bus.from(done), std::min(block, bus.view.stride - done));
    }
}

void testBandLimit() {
    std::printf("== band limit\n");
    for (const int rate : {44100, 48000, 96000}) {
        Bus impulse(1, 512);
        impulse.samples[0] = 1.0F;
        bandLimit(impulse, rate, 100);
        const auto level = [&](double hertz) {
            return decibels(std::abs(responseAt(impulse.samples.data(), 512, hertz, rate)));
        };
        const double edge = rate == 44100 ? 20000.0 : 20500.0 * rate / 48000.0;
        double ripple = 0.0;
        for (double hertz = 20.0; hertz < edge - 0.019 * rate; hertz += 50.0) {
            ripple = std::max(ripple, std::abs(level(hertz)));
        }
        double left = -200.0;
        for (double hertz = edge + 0.019 * rate; hertz < rate / 2.0; hertz += 50.0) {
            left = std::max(left, level(hertz));
        }
        std::printf("%d Hz: %.4f dB of ripple up to %.0f Hz, %.2f dB at %.0f Hz, %.1f dB above %.0f Hz\n", rate, ripple,
                    edge - 0.019 * rate, level(edge), edge, left, edge + 0.019 * rate);
        check(ripple < 0.01 && std::abs(level(edge) + 6.02) < 0.1 && left < -60.0,
              QStringLiteral("The band limit is wrong."));
        bool symmetric = true;
        for (int tap = 0; tap <= BandLimiter::Latency; ++tap) {
            symmetric = symmetric && impulse.samples[static_cast<std::size_t>(tap)] ==
                                         impulse.samples[static_cast<std::size_t>(BandLimiter::Taps - 1 - tap)];
        }
        check(symmetric, QStringLiteral("The band limit has no linear phase."));
    }
}

// Bursts, noise and tones, each channel another mixture, well over full scale.
Bus loudBus(int channels, int frames, int rate, Noise kind = Noise::White) {
    Bus bus(channels, frames);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> noise(-1.0F, 1.0F);
    for (int channel = 0; channel < channels; ++channel) {
        float* samples = bus.view.channel(channel);
        const double hertz = 90.0 * std::pow(2.1, channel);
        for (int frame = 0; frame < frames; ++frame) {
            const double seconds = static_cast<double>(frame) / rate;
            const bool burst = static_cast<int>(seconds * 7.0 + channel * 0.3) % 5 == 0;
            samples[frame] = static_cast<float>(0.5 * std::sin(2.0 * Pi * hertz * seconds)) +
                             (burst ? 2.0F * noise(random) : 0.02F * noise(random));
        }
        if (kind == Noise::Hot) {
            for (int frame = 0; frame < frames;) {
                const float sign = noise(random) > 0.0F ? 2.0F : -2.0F;
                const int length = 1 + static_cast<int>(random() % (channel % 2 == 0 ? 2U : 24U));
                const double hertz2 = 18500.0 + 700.0 * channel;
                for (int end = std::min(frames, frame + length); frame < end; ++frame) {
                    samples[frame] = sign + (channel == 5 ? static_cast<float>(
                        2.0 * std::sin(2.0 * Pi * hertz2 * frame / rate)) : 0.0F);
                }
            }
        } else if (kind == Noise::Dull) {
            const auto keep = static_cast<float>(std::exp(-2.0 * Pi * 6000.0 / rate));
            for (int stage = 0; stage < 3; ++stage) {
                float state = 0.0F;
                for (int frame = 0; frame < frames; ++frame) {
                    state = samples[frame] * (1.0F - keep) + state * keep;
                    samples[frame] = state * 1.5F;
                }
            }
        }
    }
    return bus;
}

struct Limited {
    Bus bus;
    std::vector<float> gain;
};

Limited limit(const Bus& source, int rate, float ceiling, int block) {
    const int frames = source.view.stride;
    Limited result{source, std::vector<float>(static_cast<std::size_t>(frames), 1.0F)};
    result.bus.view.data = result.bus.samples.data();
    MasterLimiter limiter;
    limiter.configure(rate);
    BusDelay delay(source.view.channels, MasterLimiter::MaximumLatency, MasterLimiter::MaximumFrames);
    delay.setDelay(limiter.latency());
    for (int done = 0; done < frames; done += block) {
        const int count = std::min(block, frames - done);
        const AudioBusView view = result.bus.from(done);
        const float* gain = limiter.detect(view, count, ceiling);
        delay.process(view, count, gain);
        if (gain) {
            std::copy_n(gain, count, result.gain.begin() + done);
        }
    }
    return result;
}

void testLimiter() {
    std::printf("== limiter\n");
    for (const int rate : {44100, 48000, 96000}) {
        for (const Noise kind : {Noise::Dull, Noise::White, Noise::Hot}) {
            const float ceilingDb = kind == Noise::Dull ? -2.0F : -1.0F;
            const float ceiling = std::pow(10.0F, ceilingDb / 20.0F);
            Bus source = loudBus(6, rate * 2, rate, kind);
            bandLimit(source, rate, 1024);
            const Limited result = limit(source, rate, ceiling, 1024);
            double before = 0.0;
            double after = 0.0;
            double standard = 0.0;
            std::vector<std::future<std::array<double, 3>>> channels; // the slow part, side by side
            for (int channel = 0; channel < 6; ++channel) {
                channels.push_back(std::async(std::launch::async, [&, channel] {
                    const float* out = result.bus.view.channel(channel);
                    return std::array<double, 3>{finePeak(source.view.channel(channel), source.view.stride),
                                                 finePeak(out, source.view.stride),
                                                 standardPeak(out, source.view.stride)};
                }));
            }
            for (auto& channel : channels) {
                const std::array<double, 3> peaks = channel.get();
                before = std::max(before, peaks[0]);
                after = std::max(after, peaks[1]);
                standard = std::max(standard, peaks[2]);
            }
            std::printf("%d Hz: %.1f dBTP in, %.3f out (BS.1770: %.3f), ceiling %.0f\n", rate, decibels(before),
                        decibels(after), decibels(standard), static_cast<double>(ceilingDb));
            check(std::max(standard, after) <= std::pow(10.0, ceilingDb / 20.0),
                  QStringLiteral("A peak got through the limiter."));
            check(decibels(after) > ceilingDb - 1.0, QStringLiteral("The limiter takes too much."));
            // One gain for all channels, late by the latency and nothing else.
            const int latency = MasterLimiter::latencyFor(rate);
            bool linked = true;
            float steepest = 0.0F;
            for (int frame = latency; frame < source.view.stride; ++frame) {
                const float gain = result.gain[static_cast<std::size_t>(frame)];
                steepest = std::max(steepest, std::abs(gain - result.gain[static_cast<std::size_t>(frame - 1)]));
                for (int channel = 0; channel < 6; ++channel) {
                    linked = linked && result.bus.view.channel(channel)[frame] ==
                                           source.view.channel(channel)[frame - latency] * gain;
                }
            }
            check(linked, QStringLiteral("The channels are not limited alike."));
            check(steepest < 0.06F * 48000.0F / static_cast<float>(rate),
                  QStringLiteral("The gain jumps by %1.").arg(static_cast<double>(steepest)));
            Bus pieces = loudBus(6, rate * 2, rate, kind);
            bandLimit(pieces, rate, 37);
            check(limit(pieces, rate, ceiling, 37).bus.samples == result.bus.samples,
                  QStringLiteral("The limiter depends on the block size."));
        }
    }
    // Under the ceiling, and switched off, not a bit changes.
    Bus quiet = loudBus(2, 48000, 48000);
    for (float& sample : quiet.samples) {
        sample *= 0.2F;
    }
    const int latency = MasterLimiter::latencyFor(48000);
    for (const float ceiling : {0.89F, 0.0F}) {
        const Bus& source = ceiling > 0.0F ? quiet : loudBus(2, 48000, 48000);
        Limited result = limit(source, 48000, ceiling, 512);
        if (ceiling == 0.0F) {
            bandLimit(result.bus, 48000, 512, false); // off as well: a delay
        }
        const int late = latency + (ceiling == 0.0F ? BandLimiter::Latency : 0);
        bool same = true;
        for (int channel = 0; channel < 2; ++channel) {
            same = same && std::equal(result.bus.view.channel(channel) + late,
                                      result.bus.view.channel(channel) + 48000, source.view.channel(channel));
        }
        check(same, QStringLiteral("The limiter touches what it should let pass."));
    }
    // One peak, then quiet: the gain comes back to exactly 1.
    Bus click(1, 96000);
    std::fill(click.samples.begin(), click.samples.end(), 0.25F);
    click.samples[1000] = 3.0F;
    const Limited result = limit(click, 48000, 0.89F, 256);
    const auto recovered = std::find_if(result.gain.begin() + 2000, result.gain.end(),
                                        [](float gain) { return gain == 1.0F; }) - result.gain.begin();
    std::printf("back to unity %.0f ms after a peak\n", static_cast<double>(recovered - 1000) / 48.0);
    check(recovered < 96000 && result.gain.back() == 1.0F, QStringLiteral("The gain does not recover."));
}

// --- 3. Loudness --------------------------------------------------------------------------

struct Passage {
    double seconds;
    std::vector<double> levels; // dBFS peak per channel of the layout
};

Loudness measure(SpeakerLayout layout, int rate, const std::vector<Passage>& passages) {
    LoudnessMeter meter;
    meter.configure(layout, rate);
    const int channels = speakerCount(layout);
    Bus bus(channels, 1000);
    qint64 position = 0;
    for (const Passage& passage : passages) {
        const auto end = position + static_cast<qint64>(passage.seconds * rate);
        while (position < end) {
            const int frames = static_cast<int>(std::min<qint64>(1000, end - position));
            for (int channel = 0; channel < channels; ++channel) {
                const double level = passage.levels[static_cast<std::size_t>(channel)];
                const double amplitude = level < -150.0 ? 0.0 : std::pow(10.0, level / 20.0);
                for (int frame = 0; frame < frames; ++frame) {
                    bus.view.channel(channel)[frame] = static_cast<float>(
                        amplitude * std::sin(2.0 * Pi * 1000.0 * static_cast<double>(position + frame) / rate));
                }
            }
            meter.process(bus.view, frames);
            position += frames;
        }
    }
    return meter.result();
}

void testLoudness() {
    std::printf("== loudness (EBU Tech 3341)\n");
    const auto stereo = [](double seconds, double level) { return Passage{seconds, {level, level}}; };
    struct Case {
        const char* name;
        std::vector<Passage> passages;
        double expected;
    };
    const std::vector<Case> cases{
        {"1: -23 dBFS", {stereo(20, -23)}, -23.0},
        {"2: -33 dBFS", {stereo(20, -33)}, -33.0},
        {"3: relative gate", {stereo(10, -36), stereo(60, -23), stereo(10, -36)}, -23.0},
        {"4: absolute gate", {stereo(10, -72), stereo(10, -36), stereo(60, -23), stereo(10, -36), stereo(10, -72)},
         -23.0},
        {"5: levels", {stereo(20, -26), stereo(20.1, -20), stereo(20, -26)}, -23.0}};
    for (const int rate : {44100, 48000, 96000}) {
        for (const Case& each : cases) {
            const Loudness loudness = measure(SpeakerLayout::Stereo, rate, each.passages);
            std::printf("%-20s %5d Hz: %.2f LUFS\n", each.name, rate, static_cast<double>(loudness.integrated));
            check(std::abs(loudness.integrated - each.expected) <= 0.1,
                  QStringLiteral("%1: wrong loudness.").arg(QLatin1String(each.name)));
        }
    }
    // 6: 5.0 channels at -28 / -28 / -24 / -30 / -30; the LFE does not count.
    const Loudness surround =
        measure(SpeakerLayout::Surround51, 48000, {{20, {-28, -28, -24, -3, -30, -30}}});
    std::printf("6: 5.1               %.2f LUFS, %.2f short, %.2f dBTP\n",
                static_cast<double>(surround.integrated), static_cast<double>(surround.shortTerm),
                static_cast<double>(surround.truePeak));
    check(std::abs(surround.integrated + 23.0F) <= 0.1F && std::abs(surround.shortTerm + 23.0F) <= 0.1F,
          QStringLiteral("6: wrong surround loudness."));
    check(std::abs(surround.truePeak + 3.0F) < 0.2F, QStringLiteral("The LFE is missing in the true peak."));
    // Weights by direction: side and wide 1.41, rear and height 1.
    const auto alone = [](SpeakerLayout layout, int channel) {
        std::vector<double> levels(static_cast<std::size_t>(speakerCount(layout)), -200.0);
        levels[static_cast<std::size_t>(channel)] = -20.0;
        return static_cast<double>(measure(layout, 48000, {{2, levels}}).integrated);
    };
    const double front = alone(SpeakerLayout::Surround712, 0);
    const auto weighs = [&](SpeakerLayout layout, int channel, double db, const char* what) {
        check(std::abs(alone(layout, channel) - front - db) < 0.02,
              QStringLiteral("%1 has the wrong weight.").arg(QLatin1String(what)));
    };
    weighs(SpeakerLayout::Surround712, 4, 0.0, "Lb");
    weighs(SpeakerLayout::Surround712, 6, 1.49, "Lss");
    weighs(SpeakerLayout::Surround712, 8, 0.0, "Ltf");
    weighs(SpeakerLayout::Surround91, 8, 1.49, "Lw");
    weighs(SpeakerLayout::Surround51, 4, 1.49, "Ls");
    const Loudness silence = measure(SpeakerLayout::Stereo, 48000, {stereo(5, -200)});
    check(!Loudness::isValid(silence.integrated) && !Loudness::isValid(silence.truePeak),
          QStringLiteral("Silence has a loudness."));
}

// --- 4. Cost --------------------------------------------------------------------------------

void testCost() {
    std::printf("== cost of the master stage, 7.1.2 at 48 kHz\n");
    const Bus source = loudBus(10, 48000 * 10, 48000);
    Bus work(10, 1024);
    LfeCrossover crossover;
    crossover.configure(120.0F, 48000);
    BandLimiter band;
    band.configure(true, 48000);
    MasterLimiter limiter;
    BusDelay delay(10, MasterLimiter::MaximumLatency, 1024);
    delay.setDelay(limiter.latency());
    LoudnessMeter meter;
    meter.configure(SpeakerLayout::Surround712, 48000);
    const long long before = allocations.load();
    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame + 1024 <= source.view.stride; frame += 1024) {
        for (int channel = 0; channel < 10; ++channel) {
            std::copy_n(source.view.channel(channel) + frame, 1024, work.view.channel(channel));
        }
        crossover.process(work.view, 3, 1024);
        band.process(work.view, 1024);
        delay.process(work.view, 1024, limiter.detect(work.view, 1024, 0.89F));
        meter.process(work.view, 1024);
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("%.2f %% of one core, %lld allocations\n", seconds * 10.0, allocations.load() - before);
    check(allocations.load() == before, QStringLiteral("The master stage allocates."));
    check(seconds < 1.0, QStringLiteral("The master stage is slow."));
}

} // namespace

int main() {
    testCrossover();
    testCrossoverPhase();
    testTruePeak();
    testBandLimit();
    testLimiter();
    testLoudness();
    testCost();
    return fxtest::finish("audio_master_tests");
}
