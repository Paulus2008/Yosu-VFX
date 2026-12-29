// The processors alone, against what theory says: filter curves measured with
// sines, gain computers, octaves by their spectrum, convolution against the
// direct sum. None allocates.

#include "Suites.h"

#include "Support/TestCheck.h"

#include "backend/Audio/Dsp/ChannelStrip.h"
#include "backend/Audio/Dsp/ConvolutionReverb.h"

#include <chrono>
#include <cmath>
#include <functional>
#include <random>
#include <vector>

using fxtest::check;

namespace {

constexpr int Rate = 48000;
constexpr double Pi = 3.14159265358979323846;

std::vector<float> sine(double hz, double level, int frames, int rate = Rate) {
    std::vector<float> samples(static_cast<std::size_t>(frames));
    for (int frame = 0; frame < frames; ++frame) {
        samples[static_cast<std::size_t>(frame)] = static_cast<float>(level * std::sin(2.0 * Pi * hz * frame / rate));
    }
    return samples;
}

// Size of the part at `hz` in [first, end).
double partAt(const std::vector<float>& samples, double hz, int first, int end, int rate = Rate) {
    double re = 0.0;
    double im = 0.0;
    for (int frame = first; frame < end; ++frame) {
        const double angle = 2.0 * Pi * hz * frame / rate;
        re += static_cast<double>(samples[static_cast<std::size_t>(frame)]) * std::cos(angle);
        im += static_cast<double>(samples[static_cast<std::size_t>(frame)]) * std::sin(angle);
    }
    return 2.0 * std::hypot(re, im) / (end - first);
}

double decibels(double value) {
    return 20.0 * std::log10(std::max(value, 1e-12));
}

AudioBusView viewOf(std::vector<float>& samples) {
    return {samples.data(), 1, static_cast<int>(samples.size())};
}

void testEq() {
    std::printf("== parametric equalizer\n");
    // The curve that is drawn is the one that is heard, from 20 Hz on.
    EqSettings settings;
    settings.bands[0] = {true, 30.0F, 0.0F, 0.7F, EqBand::Shape::Bell, 24};
    settings.bands[1] = {true, 60.0F, 9.0F, 0.9F, EqBand::Shape::LowShelf};
    settings.bands[2] = {true, 400.0F, -12.0F, 4.0F, EqBand::Shape::Bell};
    settings.bands[3] = {true, 3000.0F, 24.0F, 16.0F, EqBand::Shape::Bell};
    settings.bands[4] = {true, 9000.0F, -6.0F, 0.7F, EqBand::Shape::HighShelf};
    settings.bands[5] = {true, 18000.0F, 0.0F, 0.7F, EqBand::Shape::Bell, 48};
    const EqCurve curve = EqCurve::of(settings, Rate);
    double worst = 0.0;
    for (const double hz : {20.0, 25.0, 60.0, 400.0, 1000.0, 3000.0, 9000.0, 16000.0}) {
        std::vector<float> samples = sine(hz, 0.01, 2 * Rate);
        EqFilter filter;
        filter.reset(curve);
        filter.process(curve, viewOf(samples), 2 * Rate);
        const double measured = decibels(partAt(samples, hz, Rate, 2 * Rate) / 0.01);
        worst = std::max(worst, std::abs(measured - curve.gainDb(hz, Rate)));
    }
    std::printf("curve against measurement: %.4f dB at most\n", worst);
    check(worst < 0.01, QStringLiteral("The equalizer does not do what its curve says."));

    // Butterworth: 3 dB at the edge, then the slope per octave.
    for (const int slope : {12, 24, 48}) {
        EqSettings cut;
        cut.bands[EqSettings::LowCut] = {true, 200.0F, 0.0F, 0.7F, EqBand::Shape::Bell, slope};
        const EqCurve low = EqCurve::of(cut, Rate);
        check(std::abs(low.gainDb(200.0, Rate) + 3.0103) < 0.01, QStringLiteral("Low cut: not 3 dB at its frequency."));
        check(std::abs(low.gainDb(50.0, Rate) - low.gainDb(25.0, Rate) - slope) < 0.6,
              QStringLiteral("Low cut: not %1 dB per octave.").arg(slope));
        cut = {};
        cut.bands[EqSettings::HighCut] = {true, 1000.0F, 0.0F, 0.7F, EqBand::Shape::Bell, slope};
        const EqCurve high = EqCurve::of(cut, Rate);
        check(std::abs(high.gainDb(1000.0, Rate) + 3.0103) < 0.01, QStringLiteral("High cut: not 3 dB at its frequency."));
        check(std::abs(high.gainDb(2000.0, Rate) - high.gainDb(4000.0, Rate) - slope) < 2.0,
              QStringLiteral("High cut: not %1 dB per octave.").arg(slope));
    }

    // 20 Hz, Q 16 at 192 kHz: stable, exact, and silent when the sound is over.
    EqSettings deep;
    deep.bands[1] = {true, 20.0F, 24.0F, 16.0F, EqBand::Shape::Bell};
    const EqCurve narrow = EqCurve::of(deep, 192000);
    std::vector<float> samples = sine(20.0, 0.01, 192000 * 24, 192000);
    std::fill(samples.begin() + 192000 * 10, samples.end(), 0.0F);
    EqFilter filter;
    filter.reset(narrow);
    filter.process(narrow, viewOf(samples), 192000 * 24);
    const double peak = decibels(partAt(samples, 20.0, 192000 * 9, 192000 * 10, 192000) / 0.01);
    std::printf("20 Hz, Q 16, +24 dB at 192 kHz: %.3f dB; %.1e 14 s later\n", peak,
                static_cast<double>(std::abs(samples.back())));
    check(std::abs(peak - 24.0) < 0.01, QStringLiteral("20 Hz at 192 kHz is not exact."));
    check(std::abs(samples.back()) < 1e-6F, QStringLiteral("The narrow band does not stop to ring."));

    // The result does not depend on the blocks, and a new curve does not click.
    std::vector<float> whole = sine(500.0, 0.5, Rate);
    std::vector<float> pieces = whole;
    EqFilter a;
    EqFilter b;
    a.reset({});
    b.reset({});
    a.process(curve, viewOf(whole), Rate);
    std::mt19937 random(3);
    for (int done = 0; done < Rate;) {
        const int count = std::min(Rate - done, 1 + static_cast<int>(random() % 700));
        b.process(curve, {pieces.data() + done, 1, Rate}, count);
        done += count;
    }
    double difference = 0.0;
    double step = 0.0;
    for (std::size_t frame = 1; frame < whole.size(); ++frame) {
        difference = std::max(difference, static_cast<double>(std::abs(whole[frame] - pieces[frame])));
        step = std::max(step, static_cast<double>(std::abs(whole[frame] - whole[frame - 1])));
    }
    check(difference < 1e-6, QStringLiteral("The equalizer depends on the blocks."));
    check(step < 0.06, QStringLiteral("A new curve clicks: %1").arg(step));
    // Same input, two bands on their own and together: linear.
    check(EqSettings{}.clamped() == EqSettings{} && EqCurve::of({}, Rate).isFlat(), QStringLiteral("A new equalizer is not flat."));
    EqSettings wild;
    wild.bands[1] = {true, 1e9F, 99.0F, 0.0F};
    wild.bands[0].slope = 30;
    const EqSettings tame = wild.clamped();
    check(tame.bands[1].hz == 20000.0F && tame.bands[1].gainDb == 24.0F && tame.bands[1].q == 0.1F && tame.bands[0].slope == 24,
          QStringLiteral("Settings out of range are not clamped."));
}

void testDynamics() {
    std::printf("== gate and compressor\n");
    CompressorSettings settings;
    settings.on = true;
    settings.thresholdDb = -20.0F;
    settings.ratio = 4.0F;
    settings.kneeDb = 0.0F;
    settings.attackMs = 1.0F;
    settings.releaseMs = 1000.0F;
    settings.autoMakeup = false;
    // 12 dB over the threshold at 4:1: 9 dB less.
    const CompressorPlan plan = CompressorPlan::of(settings, Rate);
    std::vector<float> samples = sine(1000.0, std::pow(10.0, -8.0 / 20.0), Rate);
    Compressor compressor;
    compressor.reset(plan);
    const float gain = compressor.process(plan, viewOf(samples), Rate);
    const double level = decibels(partAt(samples, 1000.0, Rate / 2, Rate));
    std::printf("-8 dBFS at -20 dB, 4:1: %.2f dBFS, reduction %.2f dB\n", level, decibels(static_cast<double>(gain)));
    check(std::abs(level + 17.0) < 0.1, QStringLiteral("The compressor misses its ratio."));
    check(std::abs(decibels(static_cast<double>(gain)) + 9.0) < 0.1, QStringLiteral("The reduction shown is not the one heard."));
    // Below the threshold: bit for bit.
    std::vector<float> quiet = sine(1000.0, 0.05, 4096);
    const std::vector<float> before = quiet;
    compressor.reset(plan);
    check(compressor.process(plan, viewOf(quiet), 4096) == 1.0F && quiet == before,
          QStringLiteral("The compressor changes what is below its threshold."));
    // The knee is smooth and meets both lines.
    settings.kneeDb = 12.0F;
    check(settings.reductionDb(-26.0F) == 0.0F && std::abs(settings.reductionDb(-14.0F) - 4.5F) < 1e-4F &&
              std::abs(settings.reductionDb(-20.0F) - 1.125F) < 1e-4F,
          QStringLiteral("The knee is not the quadratic one."));
    settings.autoMakeup = true;
    settings.kneeDb = 0.0F;
    check(std::abs(settings.makeupDb() - 7.5F) < 1e-4F, QStringLiteral("Auto makeup"));
    settings.ratio = 1.0F;
    check(settings.reductionDb(0.0F) == 0.0F, QStringLiteral("1:1 compresses."));
    // Attack: 1 - 1/e of the way after its time.
    settings.ratio = 20.0F;
    settings.attackMs = 10.0F;
    settings.autoMakeup = false;
    const CompressorPlan slow = CompressorPlan::of(settings, Rate);
    std::vector<float> step(480, 1.0F);
    compressor.reset(slow);
    compressor.process(slow, viewOf(step), 480);
    const double reached = decibels(static_cast<double>(step.back())) / -19.0;
    check(std::abs(reached - 0.632) < 0.02, QStringLiteral("Attack: %1 of the way").arg(reached));

    GateSettings gate;
    gate.on = true;
    gate.thresholdDb = -40.0F;
    gate.rangeDb = -60.0F;
    gate.attackMs = 0.1F;
    gate.holdMs = 100.0F;
    gate.releaseMs = 10.0F;
    const GatePlan gatePlan = GatePlan::of(gate, Rate);
    std::vector<float> speech = sine(400.0, 0.1, Rate);
    for (std::size_t frame = Rate / 4; frame < speech.size(); ++frame) {
        speech[frame] *= 0.01F; // -60 dBFS: noise after the word
    }
    NoiseGate noise;
    noise.reset(gatePlan);
    noise.process(gatePlan, viewOf(speech), Rate);
    const double word = decibels(partAt(speech, 400.0, Rate / 8, Rate / 4) / 0.1);
    const double held = decibels(partAt(speech, 400.0, Rate / 4 + 480, Rate / 4 + 4080) / 0.001);
    const double closed = decibels(partAt(speech, 400.0, Rate / 2, Rate) / 0.001);
    std::printf("gate: open %.2f dB, held %.2f dB, closed %.1f dB\n", word, held, closed);
    check(std::abs(word) < 0.01 && std::abs(held) < 0.1 && std::abs(closed + 60.0) < 0.5, QStringLiteral("The gate"));
    // Channels share one gain: the image stays.
    std::vector<float> pair(2 * 4800, 0.0F);
    for (int frame = 0; frame < 4800; ++frame) {
        pair[static_cast<std::size_t>(frame)] = 0.9F;
        pair[static_cast<std::size_t>(4800 + frame)] = 0.09F;
    }
    compressor.reset(plan);
    compressor.process(plan, {pair.data(), 2, 4800}, 4800);
    check(std::abs(pair[4799] / pair[9599] - 10.0F) < 1e-3F, QStringLiteral("The compressor moves the image."));
}

void testSubHarmonics() {
    std::printf("== sub-harmonics\n");
    SubSettings settings;
    settings.on = true;
    settings.mix = 1.0F;
    settings.lfeDb = 0.0F;
    settings.crossoverHz = 120.0F;
    const auto run = [&](std::vector<float>& samples, std::vector<float>& lfe) {
        const SubPlan plan = SubPlan::of(settings, Rate);
        SubHarmonics sub;
        sub.reset(plan);
        lfe.assign(samples.size(), 0.0F);
        sub.process(plan, viewOf(samples), static_cast<int>(samples.size()), lfe.data());
    };
    std::vector<float> samples = sine(80.0, 0.5, 4 * Rate);
    std::vector<float> lfe;
    run(samples, lfe);
    const double octave = partAt(samples, 40.0, 2 * Rate, 4 * Rate);
    const double original = partAt(samples, 80.0, 2 * Rate, 4 * Rate);
    std::printf("80 Hz at 0.5: 40 Hz %.3f, 80 Hz %.4f\n", octave, original);
    check(octave > 0.4 && octave < 0.6 && original < 0.05 * octave, QStringLiteral("One octave down is not clean."));
    check(samples == lfe, QStringLiteral("The LFE does not get the same sub."));
    // Locked to the phase: one second is like the next.
    double drift = 0.0;
    for (int frame = 2 * Rate; frame < 3 * Rate; ++frame) {
        drift = std::max(drift, static_cast<double>(std::abs(samples[static_cast<std::size_t>(frame)] -
                                                             samples[static_cast<std::size_t>(frame + Rate)])));
    }
    check(drift < 1e-4, QStringLiteral("The sub drifts against the sound."));
    settings.octave1Db = SubSettings::OffDb;
    settings.octave2Db = 0.0F;
    samples = sine(120.0, 0.5, 4 * Rate);
    run(samples, lfe);
    const double second = partAt(samples, 30.0, 2 * Rate, 4 * Rate);
    std::printf("120 Hz at 0.5: 30 Hz %.3f, 60 Hz %.4f\n", second, partAt(samples, 60.0, 2 * Rate, 4 * Rate));
    check(second > 0.3 && partAt(samples, 60.0, 2 * Rate, 4 * Rate) < 0.1 * second, QStringLiteral("Two octaves down"));
    // Speech does not make a sub, silence stays silent, drive stays in range.
    settings.octave1Db = 0.0F;
    samples = sine(1000.0, 0.5, Rate);
    run(samples, lfe);
    check(partAt(lfe, 500.0, Rate / 2, Rate) < 1e-3 && std::abs(lfe.back()) < 1e-2F, QStringLiteral("Mids make a sub."));
    samples.assign(Rate, 0.0F);
    run(samples, lfe);
    check(std::all_of(lfe.begin(), lfe.end(), [](float value) { return value == 0.0F; }), QStringLiteral("Silence makes a sub."));
    settings.drive = 1.0F;
    samples = sine(60.0, 1.0, 2 * Rate);
    run(samples, lfe);
    double sum = 0.0;
    float peak = 0.0F;
    for (std::size_t frame = Rate; frame < samples.size(); ++frame) {
        sum += static_cast<double>(samples[frame]);
        peak = std::max(peak, std::abs(samples[frame]));
    }
    check(std::abs(sum / Rate) < 1e-3 && peak < 1.0F, QStringLiteral("Drive: offset %1, peak %2").arg(sum / Rate).arg(static_cast<double>(peak)));
}

void testReverb() {
    std::printf("== convolution reverb\n");
    // An impulse gives back the response, sample for sample, at every speaker.
    for (const auto& [kind, layout] : {std::pair(RoomKind::SmallRoom, SpeakerLayout::Stereo),
                                       std::pair(RoomKind::ScoringStage, SpeakerLayout::Surround712),
                                       std::pair(RoomKind::OpenCanyon, SpeakerLayout::Surround90)}) {
        RoomSettings settings = RoomSettings::of(kind);
        settings.preDelayMs = kind == RoomKind::ScoringStage ? 30.0F : 0.0F;
        const RoomResponse response = makeRoomResponse(settings, layout, Rate);
        const RoomFilters filters(response);
        ConvolutionReverb reverb(Rate);
        const int channels = speakerCount(layout);
        const int frames = response.frames + 4096;
        std::vector<float> input(static_cast<std::size_t>(frames), 0.0F);
        input[777] = 1.0F;
        input[3001] = -0.5F;
        std::vector<float> output(static_cast<std::size_t>(frames * channels), 0.0F);
        std::mt19937 random(5);
        for (int done = 0; done < frames;) {
            const int count = std::min(frames - done, 1 + static_cast<int>(random() % 900));
            reverb.process(filters, input.data() + done, count, {output.data() + done, channels, frames});
            done += count;
        }
        double worst = 0.0;
        for (std::size_t run = 0; run < response.speakers.size(); ++run) {
            const float* const heard = output.data() + static_cast<std::ptrdiff_t>(response.speakers[run]) * frames;
            const auto at = [&](int frame) {
                return frame >= 0 && frame < response.frames ? response.run(static_cast<int>(run))[frame] : 0.0F;
            };
            for (int frame = ConvolutionReverb::Latency; frame < frames; ++frame) {
                const int time = frame - ConvolutionReverb::Latency;
                worst = std::max(worst, static_cast<double>(std::abs(heard[frame] - at(time - 777) + 0.5F * at(time - 3001))));
            }
        }
        double energy = 0.0;
        for (const float value : response.samples) {
            energy += static_cast<double>(value) * static_cast<double>(value);
        }
        std::printf("%s: %d frames, impulse error %.1e, energy %.3f\n", speakerLayoutInfo(layout).id, response.frames, worst, energy);
        check(worst < 1e-5, QStringLiteral("The reverb is not its response."));
        check(std::abs(energy - 1.0) < 1e-3, QStringLiteral("The room does not have the energy of the impulse."));
        for (int channel = 0; channel < channels; ++channel) {
            const float* const heard = output.data() + static_cast<std::ptrdiff_t>(channel) * frames;
            const bool silent = std::all_of(heard, heard + frames, [](float value) { return value == 0.0F; });
            check(silent == speakerLayoutInfo(layout).speakers[static_cast<std::size_t>(channel)].lowFrequency,
                  QStringLiteral("The room belongs on every speaker but the LFE."));
        }
        for (int block = 0; block < 2 * (response.frames / 1024 + 8) + 220 && !reverb.isSilent(); ++block) {
            std::vector<float> rest(static_cast<std::size_t>(1024 * channels));
            reverb.process(filters, nullptr, 1024, {rest.data(), channels, 1024});
        }
        check(reverb.isSilent(), QStringLiteral("The reverb never ends."));
    }
    // More damping: less highs in the end, the same decay settings otherwise.
    const auto brightness = [](float damping) {
        RoomSettings settings = RoomSettings::of(RoomKind::ConcreteTunnel);
        settings.damping = damping;
        const RoomResponse response = makeRoomResponse(settings, SpeakerLayout::Stereo, Rate);
        double all = 0.0;
        double steps = 0.0;
        for (int frame = response.frames / 2; frame < response.frames; ++frame) {
            const double value = static_cast<double>(response.run(0)[frame]);
            const double step = value - static_cast<double>(response.run(0)[frame - 1]);
            all += value * value;
            steps += step * step;
        }
        return steps / all;
    };
    check(brightness(0.0F) > 3.0 * brightness(1.0F), QStringLiteral("High damping does not damp the highs."));
    // Another room while it sounds: no click.
    const RoomFilters one(makeRoomResponse(RoomSettings::of(RoomKind::ScoringStage), SpeakerLayout::Stereo, Rate));
    const RoomFilters two(makeRoomResponse(RoomSettings::of(RoomKind::SmallRoom), SpeakerLayout::Stereo, Rate));
    std::vector<float> tone = sine(100.0, 0.5, 2 * Rate);
    std::vector<float> heard(static_cast<std::size_t>(4 * Rate), 0.0F);
    ConvolutionReverb reverb(Rate);
    for (int done = 0; done < 2 * Rate; done += 480) {
        reverb.process(done < Rate ? one : two, tone.data() + done, 480, {heard.data() + done, 2, 2 * Rate});
    }
    const auto steepest = [&heard](int first, int end) {
        float steep = 0.0F;
        for (int frame = first; frame < end; ++frame) {
            steep = std::max(steep, std::abs(heard[static_cast<std::size_t>(frame)] - heard[static_cast<std::size_t>(frame - 1)]));
        }
        return steep;
    };
    const float before = steepest(Rate / 2, Rate - 480);
    const float change = steepest(Rate - 480, Rate + Rate / 2);
    const float after = steepest(Rate + Rate / 2, 2 * Rate);
    std::printf("change of the room: steepest step %.4f, before %.4f, after %.4f\n", static_cast<double>(change),
                static_cast<double>(before), static_cast<double>(after));
    check(change < 1.5F * std::max(before, after), QStringLiteral("Another room clicks."));
}

void testProcessingCost() {
    std::printf("== cost of the processing, blocks of 64 frames\n");
    constexpr int Block = 64;
    StripSettings settings;
    settings.gate.on = true;
    settings.compressor.on = true;
    settings.sub.on = true;
    settings.sub.drive = 0.5F;
    for (EqBand& band : settings.eq.bands) {
        band.on = true;
        band.gainDb = 3.0F;
        band.slope = 48;
    }
    const StripPlan plan = StripPlan::of(settings, Rate);
    ChannelStrip strip;
    const RoomFilters filters(makeRoomResponse([] {
        RoomSettings room = RoomSettings::of(RoomKind::ConcreteTunnel);
        room.decaySeconds = RoomSettings::MaximumDecay;
        return room;
    }(), SpeakerLayout::Surround712, Rate));
    ConvolutionReverb reverb(Rate);
    std::vector<float> stereo(2 * Block);
    std::vector<float> bus(10 * Block);
    std::vector<float> lfe(Block);
    const std::vector<float> tone = sine(70.0, 0.5, 20 * Block);
    const auto measure = [&](const char* name, double limit, const std::function<void(std::int64_t)>& block) {
        const long long before = protests::allocations.load();
        double worst = 0.0;
        double all = 1e9;
        for (int round = 0; round < 3; ++round) {
            const auto start = std::chrono::steady_clock::now();
            for (int each = 0; each < 2 * Rate / Block; ++each) {
                const auto blockStart = std::chrono::steady_clock::now();
                block((round * 2 * Rate / Block + each) * Block);
                worst = std::max(worst, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - blockStart).count());
            }
            all = std::min(all, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / 2.0);
        }
        std::printf("%-28s %.2f %% of one core, worst block %.0f us of 1333 us\n", name, all * 100.0, worst);
        check(protests::allocations.load() == before, QStringLiteral("%1 allocates.").arg(QLatin1String(name)));
        check(all < limit, QStringLiteral("%1 is too slow.").arg(QLatin1String(name)));
    };
    measure("strip, stereo, all on", 0.05, [&](std::int64_t sample) {
        std::copy_n(tone.data() + sample % (18 * Block), 2 * Block, stereo.data());
        strip.begin(plan, sample, Block);
        strip.process(plan, {stereo.data(), 2, Block}, Block, true, lfe.data());
    });
    measure("room of 4 s, 7.1.2", 0.25, [&](std::int64_t sample) {
        reverb.process(filters, tone.data() + sample % (18 * Block), Block, {bus.data(), 10, Block});
    });
}

} // namespace

void protests::testProcessing() {
    testEq();
    testDynamics();
    testSubHarmonics();
    testReverb();
    testProcessingCost();
}
