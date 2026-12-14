// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HUM's pitch tracker and note finder (ADR 0375, issue #355) on synthesised
// singing: tones, vibrato, glides, level dips, breath, low and high voices,
// a weak fundamental; then the clip: scales, OCT, STRENGTH, meters, edges.
// The note sequences are made up for the tests.

#include <pun/engine/clip.hpp>
#include <pun/engine/hum_to_clip.hpp>
#include <pun/engine/sample.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double two_pi = 2.0 * std::numbers::pi;

// A small portable generator (the same numbers on every standard library).
class Noise {
public:
    explicit Noise(std::uint32_t seed) : state_(seed * 2654435761u + 1u) {}
    double next() // uniform in [-1, 1)
    {
        state_ = state_ * 1664525u + 1013904223u;
        return static_cast<double>(state_ >> 8) / 8388608.0 - 1.0;
    }

private:
    std::uint32_t state_;
};

enum class Voice { sine, sung, weak_fundamental };

// The amplitude of harmonic k at a fundamental of f0.
double harmonic(Voice voice, int k, double f0)
{
    if (voice == Voice::sine) {
        return k == 1 ? 1.0 : 0.0;
    }
    const double hz = k * f0;
    const auto formant = [&](double centre, double width, double gain) {
        const double d = (hz - centre) / width;
        return gain * std::exp(-0.5 * d * d);
    };
    // A falling glottal source through three formants (an "ah").
    const double a = (0.15 + formant(650.0, 120.0, 1.0) + formant(1080.0, 140.0, 0.8) + formant(2650.0, 250.0, 0.5)) /
                     std::pow(static_cast<double>(k), 0.8);
    // Weak: 26 dB off the fundamental (a small speaker, a thin microphone).
    return voice == Voice::weak_fundamental && k == 1 ? 0.05 * a : a;
}

using Curve = std::function<double(double)>; // of time, seconds

// One voice along a pitch curve (fractional MIDI notes) and a gain curve.
std::vector<float> sing(double rate, double seconds, Voice voice, const Curve& pitch, const Curve& gain)
{
    std::vector<float> out(static_cast<std::size_t>(seconds * rate));
    double phase = 0.0; // turns
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const double g = gain(t);
        const double f0 = 440.0 * std::exp2((pitch(t) - 69.0) / 12.0);
        phase += f0 / rate;
        phase -= std::floor(phase);
        if (g <= 0.0) {
            continue;
        }
        double v = 0.0;
        double power = 0.0;
        for (int k = 1; k * f0 < 5500.0; ++k) {
            const double a = harmonic(voice, k, f0);
            if (a <= 0.0) {
                break;
            }
            v += a * std::sin(two_pi * phase * k);
            power += 0.5 * a * a;
        }
        out[i] = static_cast<float>(g * v / std::sqrt(power));
    }
    return out;
}

struct Sung {
    double start = 0.0; // seconds
    double length = 0.0;
    double pitch = 60.0;
    double gain = 0.1; // RMS
};

// Notes with a 15 ms attack and a 30 ms release inside their length; the
// pitch steps where a note starts.
std::vector<float> sing(double rate, double seconds, Voice voice, const std::vector<Sung>& notes)
{
    const auto at = [&](double t) {
        std::size_t n = 0;
        while (n + 1 < notes.size() && t >= notes[n + 1].start) {
            ++n;
        }
        return notes[n];
    };
    return sing(
        rate, seconds, voice, [&](double t) { return at(t).pitch; },
        [&](double t) {
            const Sung n = at(t);
            const double in = (t - n.start) / 0.015;
            const double out = (n.start + n.length - t) / 0.030;
            return n.gain * std::clamp(std::min(in, out), 0.0, 1.0);
        });
}

void add_noise(std::vector<float>& x, double gain, std::uint32_t seed)
{
    Noise noise(seed);
    for (float& v : x) {
        v += static_cast<float>(gain * noise.next());
    }
}

HumTake find(const std::vector<float>& mono, double rate)
{
    const std::array<std::span<const float>, 1> channels{mono};
    return find_hum_notes(channels, rate);
}

struct Errors {
    double cents = 0.0;
    double start_ms = 0.0;
    double end_ms = 0.0;
};

// The notes found against the notes sung: the same number, each pitch within
// 20 cents, starts within 20 ms, ends within 35 ms (a release counts as
// part of the note down to -15 dB).
Errors check(const char* name, const HumTake& take, const std::vector<Sung>& sung)
{
    Errors e;
    INFO(name);
    for (const HumNote& n : take.notes) {
        UNSCOPED_INFO("found " << n.start << " - " << n.end << " pitch " << n.pitch << " level " << n.level_db);
    }
    REQUIRE(take.notes.size() == sung.size());
    for (std::size_t i = 0; i < sung.size(); ++i) {
        e.cents = std::max(e.cents, 100.0 * std::abs(take.notes[i].pitch - sung[i].pitch));
        e.start_ms = std::max(e.start_ms, 1000.0 * std::abs(take.notes[i].start - sung[i].start));
        e.end_ms = std::max(e.end_ms, 1000.0 * std::abs(take.notes[i].end - sung[i].start - sung[i].length));
    }
    std::printf("hum %-34s notes %2zu  worst: pitch %5.1f cents  start %5.1f ms  end %5.1f ms\n", name, sung.size(),
                e.cents, e.start_ms, e.end_ms);
    CHECK(e.cents < 20.0);
    CHECK(e.start_ms < 20.0);
    CHECK(e.end_ms < 35.0);
    return e;
}

// Raw notes written by hand, for the clip half. Times in 1/16 at 120 (0.125 s).
HumTake raw(const std::vector<Sung>& sixteenths)
{
    HumTake take;
    for (const Sung& s : sixteenths) {
        HumNote n;
        n.start = s.start * 0.125;
        n.end = (s.start + s.length) * 0.125;
        n.pitch = s.pitch;
        n.level_db = 20.0 * std::log10(s.gain);
        take.notes.push_back(n);
    }
    return take;
}

HumClipSettings bars(std::uint32_t count)
{
    HumClipSettings s;
    s.bars = count;
    return s;
}

std::vector<int> pitches(const ClipContents& c)
{
    std::vector<int> v;
    for (const ClipNote& n : c.notes) {
        v.push_back(n.pitch);
    }
    return v;
}

using Placing = std::vector<std::pair<ClipTick, ClipTick>>; // start, length

Placing placing(const ClipContents& c)
{
    Placing v;
    for (const ClipNote& n : c.notes) {
        v.emplace_back(n.start, n.length);
    }
    return v;
}

void check_one_voice(const ClipContents& c)
{
    for (std::size_t i = 0; i < c.notes.size(); ++i) {
        CHECK(c.notes[i].length >= 1);
        CHECK(c.notes[i].end() <= (i + 1 < c.notes.size() ? c.notes[i + 1].start : c.length_ticks()));
    }
    CHECK(normalize(c) == c);
}

} // namespace

TEST_CASE("hum finds a steady sine and a steady voice")
{
    for (const double rate : {44100.0, 48000.0}) {
        for (const Voice voice : {Voice::sine, Voice::sung}) {
            const std::vector<Sung> one{{0.3, 1.2, 57.0}};
            const HumTake take = find(sing(rate, 2.0, voice, one), rate);
            check(voice == Voice::sine ? "steady sine" : "steady voice", take, one);
            CHECK(std::abs(take.notes[0].level_db - -20.0) < 1.0);
        }
    }
}

TEST_CASE("hum finds a scale run")
{
    // Eighths at 120, 200 ms of each 250 sung; then sixteenths, legato.
    for (const double rate : {22050.0, 44100.0, 48000.0, 96000.0}) {
        std::vector<Sung> run;
        for (const int degree : {0, 2, 4, 5, 7, 9, 11, 12, 11, 9}) {
            run.push_back({0.1 + 0.25 * static_cast<double>(run.size()), 0.2, 50.0 + degree});
        }
        check(("scale run, eighths, " + std::to_string(static_cast<int>(rate))).c_str(),
              find(sing(rate, 2.8, Voice::sung, run), rate), run);
    }
    const std::vector<double> steps{55, 57, 58, 60, 62, 61, 60, 58};
    const auto legato = sing(
        48000.0, 1.4, Voice::sung,
        [&](double t) {
            return steps[static_cast<std::size_t>(std::clamp((t - 0.2) / 0.125, 0.0, 7.0))];
        },
        [](double t) { return t >= 0.2 && t < 1.2 ? 0.1 : 0.0; });
    std::vector<Sung> sung;
    for (const double p : steps) {
        sung.push_back({0.2 + 0.125 * static_cast<double>(sung.size()), 0.125, p});
    }
    const HumTake take = find(legato, 48000.0);
    check("legato run, sixteenths", take, sung);
    CHECK_FALSE(take.notes[0].legato);
    CHECK(take.notes[1].legato);
}

TEST_CASE("hum keeps a vibrato note one note")
{
    for (const double depth : {0.25, 0.5}) {
        for (const double speed : {4.5, 5.5, 7.0}) {
            const std::vector<Sung> one{{0.2, 2.0, 62.0}};
            const auto x = sing(
                48000.0, 2.5, Voice::sung,
                [&](double t) { return 62.0 + depth * std::sin(two_pi * speed * t); },
                [](double t) { return t >= 0.2 && t < 2.2 ? 0.1 : 0.0; });
            char name[64];
            std::snprintf(name, sizeof name, "vibrato +-%.0f cents at %.1f Hz", 100.0 * depth, speed);
            check(name, find(x, 48000.0), one);
        }
    }
    // Two vibrato notes a whole tone apart are still two.
    const auto two = sing(
        48000.0, 2.0, Voice::sung,
        [](double t) { return (t < 1.0 ? 60.0 : 62.0) + 0.4 * std::sin(two_pi * 5.5 * t); },
        [](double t) { return t >= 0.2 && t < 1.8 ? 0.1 : 0.0; });
    const HumTake take = find(two, 48000.0);
    REQUIRE(take.notes.size() == 2);
    CHECK(std::lround(take.notes[0].pitch) == 60);
    CHECK(std::lround(take.notes[1].pitch) == 62);
    CHECK(std::abs(take.notes[1].start - 1.0) < 0.05);
}

TEST_CASE("hum gives a glide's time to the two notes around it")
{
    for (const double seconds : {0.06, 0.15, 0.3}) {
        for (const double to : {57.0, 59.0, 64.0, 47.0}) {
            const auto x = sing(
                48000.0, 2.0, Voice::sung,
                [&](double t) { return 52.0 + (to - 52.0) * std::clamp((t - 1.0) / seconds + 0.5, 0.0, 1.0); },
                [](double t) { return t >= 0.2 && t < 1.8 ? 0.1 : 0.0; });
            char name[64];
            std::snprintf(name, sizeof name, "glide 52 to %.0f in %.0f ms", to, 1000.0 * seconds);
            check(name, find(x, 48000.0), {{0.2, 0.8, 52.0}, {1.0, 0.8, to}});
        }
    }
    // A scoop up into a note and a fall off it stay part of it.
    const auto scoop = sing(
        48000.0, 1.4, Voice::sung,
        [](double t) { return 60.0 - 3.0 * std::clamp((0.3 - t) / 0.1, 0.0, 1.0) - 4.0 * std::clamp((t - 1.1) / 0.1, 0.0, 1.0); },
        [](double t) { return t >= 0.2 && t < 1.2 ? 0.1 : 0.0; });
    check("a scoop and a fall", find(scoop, 48000.0), {{0.2, 1.0, 60.0}});
}

TEST_CASE("hum splits a repeated note at its level dips")
{
    // One breath on one pitch; the level dips 12 dB for 60 ms between notes.
    const std::vector<double> dips{0.5, 0.75, 1.25};
    const auto x = sing(
        48000.0, 1.8, Voice::sung, [](double) { return 58.0; },
        [&](double t) {
            double g = t >= 0.2 && t < 1.6 ? 0.1 : 0.0;
            for (const double d : dips) {
                const double away = std::abs(t - d) / 0.03;
                g *= away < 1.0 ? 0.25 + 0.75 * away : 1.0;
            }
            return g;
        });
    const HumTake take = find(x, 48000.0);
    check("a repeated note", take, {{0.2, 0.3, 58.0}, {0.5, 0.25, 58.0}, {0.75, 0.5, 58.0}, {1.25, 0.35, 58.0}});
    CHECK_FALSE(take.notes[1].legato);

    // Tremolo of +-2 dB and a slow swell are not new notes.
    const auto swell = sing(
        48000.0, 3.0, Voice::sung, [](double) { return 58.0; },
        [](double t) {
            const double db = 2.0 * std::sin(two_pi * 5.0 * t) - 12.0 * std::sin(std::numbers::pi * std::clamp((t - 0.3) / 2.4, 0.0, 1.0));
            return t >= 0.2 && t < 2.8 ? 0.2 * std::pow(10.0, db / 20.0) : 0.0;
        });
    CHECK(find(swell, 48000.0).notes.size() == 1);
}

TEST_CASE("hum finds nothing in silence, breath, noise and blips")
{
    CHECK(find(std::vector<float>(96000, 0.0f), 48000.0).notes.empty());
    CHECK(find({}, 48000.0).notes.empty());
    CHECK(find(std::vector<float>(10, 0.5f), 48000.0).notes.empty());
    CHECK(find(std::vector<float>(1000, 0.5f), 0.0).notes.empty());
    CHECK(find_hum_notes(std::span<const std::span<const float>>{}, 48000.0).notes.empty());

    for (std::uint32_t seed = 1; seed <= 4; ++seed) {
        std::vector<float> white(4 * 48000, 0.0f);
        add_noise(white, 0.1, seed);
        CHECK(find(white, 48000.0).notes.empty());

        // Breath: noise through a wide resonance around 1.2 kHz, in gusts.
        std::vector<float> breath(4 * 48000, 0.0f);
        Noise noise(seed + 100);
        const double r = std::exp(-std::numbers::pi * 900.0 / 48000.0);
        const double c = 2.0 * r * std::cos(two_pi * 1200.0 / 48000.0);
        double y1 = 0.0;
        double y2 = 0.0;
        for (std::size_t i = 0; i < breath.size(); ++i) {
            const double y = noise.next() + c * y1 - r * r * y2;
            y2 = y1;
            y1 = y;
            const double gust = std::sin(std::numbers::pi * static_cast<double>(i) / 48000.0);
            breath[i] = static_cast<float>(0.01 * gust * gust * y);
        }
        CHECK(find(breath, 48000.0).notes.empty());
    }
    // A 35 ms blip goes, the note after it stays; so does one between breaths.
    const std::vector<Sung> blip{{0.2, 0.035, 70.0}, {0.6, 0.5, 57.0}};
    auto x = sing(48000.0, 1.4, Voice::sung, blip);
    add_noise(x, 0.01, 7); // about 25 dB below the voice
    check("a blip dropped, a little noise", find(x, 48000.0), {{0.6, 0.5, 57.0}});
}

TEST_CASE("hum follows low and high voices without octave errors")
{
    const auto line = [](double low) {
        std::vector<Sung> notes;
        for (const int step : {0, 3, 1, 8, 5, 12, 0}) {
            notes.push_back({0.1 + 0.3 * static_cast<double>(notes.size()), 0.25, low + step});
        }
        return notes;
    };
    for (const double rate : {44100.0, 48000.0}) {
        for (const Voice voice : {Voice::sine, Voice::sung, Voice::weak_fundamental}) {
            // B1 (62 Hz) to B2; C3 range; C5 to C6 (1047 Hz).
            for (const double low : {35.0, 47.0, 60.0, 72.0}) {
                // Above C5 the weak voice has nothing but a faint fundamental
                // and one harmonic; nobody sings that.
                if (voice == Voice::weak_fundamental && low > 60.0) {
                    continue;
                }
                char name[64];
                std::snprintf(name, sizeof name, "%s from %.0f at %.0f",
                              voice == Voice::sine ? "sine" : voice == Voice::sung ? "voice" : "weak fundamental", low,
                              rate);
                auto x = sing(rate, 2.4, voice, line(low));
                add_noise(x, 0.003, 11);
                check(name, find(x, rate), line(low));
            }
        }
    }
}

TEST_CASE("hum takes a steady mistuning out, and only that")
{
    const auto tune = [](double cents, const std::vector<double>& off) {
        std::vector<Sung> notes;
        const std::vector<int> steps{0, 4, 2, 7, 5, 9};
        for (std::size_t i = 0; i < steps.size(); ++i) {
            notes.push_back({0.1 + 0.3 * static_cast<double>(i), 0.25, 55.0 + steps[i] + (cents + off[i]) / 100.0});
        }
        return find(sing(48000.0, 2.0, Voice::sung, notes), 48000.0);
    };
    // 42 cents flat, +-12 around it: uncorrected, some notes fall a semitone low.
    const std::vector<double> loose{0, -12, 10, -11, 12, 1};
    const HumTake flat = tune(-42.0, loose);
    CHECK(std::abs(flat.tuning_cents - -42.0) < 5.0);
    HumClipSettings s = bars(1);
    CHECK(pitches(hum_clip(flat, s)) == std::vector<int>{55, 59, 57, 62, 60, 64});
    s.correct_tuning = false;
    CHECK(pitches(hum_clip(flat, s)) != std::vector<int>{55, 59, 57, 62, 60, 64});
    // Off in every direction: there is nothing shared to correct.
    CHECK(tune(0.0, {30, -45, 5, -20, 45, -5}).tuning_cents == 0.0);
    // Too few notes to tell.
    CHECK(find(sing(48000.0, 1.0, Voice::sung, {{0.2, 0.6, 60.3}}), 48000.0).tuning_cents == 0.0);
}

TEST_CASE("hum reads both channels and a range of a Sample")
{
    const std::vector<Sung> notes{{0.3, 0.4, 55.0}, {0.8, 0.4, 59.0}, {1.3, 0.4, 62.0}};
    const auto voice = sing(48000.0, 2.0, Voice::sung, notes);
    const std::vector<float> silent(voice.size(), 0.0f);
    const auto sound = Sample::make_stereo(48000.0, silent, voice);
    check("the right channel alone", find_hum_notes(*sound, 0, sound->frames()), notes);
    check("a range of a sample", find_hum_notes(*sound, 33600, 1'000'000), {{0.1, 0.4, 59.0}, {0.6, 0.4, 62.0}});
    CHECK(find_hum_notes(*sound, 500, 100).notes.empty());
}

TEST_CASE("hum scales")
{
    const auto notes_in = [](HumScale scale, std::uint32_t root) {
        std::vector<int> v;
        for (int n = 60; n < 72; ++n) {
            if (in_hum_scale(scale, root, n)) {
                v.push_back(n - 60);
            }
        }
        return v;
    };
    CHECK(notes_in(HumScale::off, 5).size() == 12);
    CHECK(notes_in(HumScale::major, 0) == std::vector<int>{0, 2, 4, 5, 7, 9, 11});
    CHECK(notes_in(HumScale::minor, 0) == std::vector<int>{0, 2, 3, 5, 7, 8, 10});
    CHECK(notes_in(HumScale::pentatonic_major, 0) == std::vector<int>{0, 2, 4, 7, 9});
    CHECK(notes_in(HumScale::pentatonic_minor, 0) == std::vector<int>{0, 3, 5, 7, 10});
    CHECK(notes_in(HumScale::dorian, 0) == std::vector<int>{0, 2, 3, 5, 7, 9, 10});
    CHECK(notes_in(HumScale::mixolydian, 0) == std::vector<int>{0, 2, 4, 5, 7, 9, 10});
    CHECK(notes_in(HumScale::minor, 9) == notes_in(HumScale::major, 0)); // A minor = C major
    CHECK(in_hum_scale(HumScale::major, 2, 1)); // C#-1 in D major
    CHECK(std::string(hum_scale_name(HumScale::pentatonic_minor)) == "PENTA MINOR");

    const HumTake take = raw({{0, 2, 60.1}, {2, 2, 61.2}, {4, 2, 60.8}, {6, 2, 66.1}, {8, 2, 70.0}});
    HumClipSettings s = bars(1);
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{60, 61, 61, 66, 70});
    s.scale = HumScale::major; // between two notes of the scale: the side it leans to
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{60, 62, 60, 67, 69});
    s.root = 1;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{60, 61, 61, 66, 70});
    s.scale = HumScale::pentatonic_minor;
    s.root = 0;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{60, 60, 60, 67, 70});
}

TEST_CASE("hum OCT shifts whole octaves and stays in range")
{
    const HumTake take = raw({{0, 2, 48.0}, {2, 2, 55.0}});
    HumClipSettings s = bars(1);
    s.octaves = 1;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{60, 67});
    s.octaves = -2;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{24, 31});
    s.octaves = 7;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{120, 127});
    s.octaves = 8;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{120, 127});
    s.octaves = -5;
    CHECK(pitches(hum_clip(take, s)) == std::vector<int>{0, 7});
}

TEST_CASE("hum STRENGTH moves starts and ends to the grid")
{
    // In 1/16 (240 ticks): 0.25 late, 0.3 early, between.
    const HumTake take = raw({{0.25, 1.5, 60.0}, {3.7, 2.1, 62.0}, {8.0, 4.4, 64.0}});
    HumClipSettings s = bars(1);
    CHECK(placing(hum_clip(take, s)) == Placing{{0, 480}, {960, 480}, {1920, 960}});
    s.strength = 0.0;
    CHECK(placing(hum_clip(take, s)) == Placing{{60, 360}, {888, 504}, {1920, 1056}});
    s.strength = 0.5;
    CHECK(placing(hum_clip(take, s)) == Placing{{30, 420}, {924, 492}, {1920, 1008}});
    s.strength = 7.0; // clamped
    CHECK(placing(hum_clip(take, s)) == Placing{{0, 480}, {960, 480}, {1920, 960}});
    s.step = StepLength::eighth_triplet; // 320 ticks
    CHECK(placing(hum_clip(take, s)) == Placing{{0, 320}, {960, 320}, {1920, 960}});
    CHECK(hum_clip(take, s).step == StepLength::eighth_triplet);
}

TEST_CASE("hum's clip has one voice, inside the clip")
{
    HumClipSettings s = bars(1);
    // Two starts on one step: the second, long, goes to the next; a short
    // one gives way to the longer.
    CHECK(placing(hum_clip(raw({{0.0, 1.3, 60}, {1.3, 2.7, 62}}), s)) == Placing{{0, 240}, {240, 720}});
    CHECK(placing(hum_clip(raw({{4.0, 0.4, 60}, {4.4, 3.0, 62}}), s)) == Placing{{960, 240}, {1200, 480}});
    const ClipContents crowded = hum_clip(raw({{3.6, 0.7, 60}, {4.4, 0.5, 62}}), s);
    CHECK(placing(crowded) == Placing{{960, 240}});
    CHECK(pitches(crowded) == std::vector<int>{60});
    // As sung, both stay.
    s.strength = 0.0;
    CHECK(hum_clip(raw({{3.6, 0.7, 60}, {4.4, 0.5, 62}}), s).notes.size() == 2);
    s.strength = 1.0;

    // The edges: a note before bar 1 and one after the end are left out, one
    // across each edge is cut, a sliver inside is left out.
    const HumTake edges = raw({{-3, 2, 59}, {-1, 3, 60}, {14, 5, 62}, {20, 2, 64}});
    CHECK(placing(hum_clip(edges, s)) == Placing{{0, 480}, {3360, 480}});
    CHECK(hum_clip(raw({{-3, 3.3, 59}, {15.8, 2, 60}}), s).notes.empty());
    CHECK(placing(hum_clip(raw({{15.6, 0.4, 60}}), s)) == Placing{{3600, 240}}); // short, at the end, whole
    // Bar 1 later in the audio: the same notes a beat earlier.
    s.bar_one_seconds = 0.5;
    CHECK(placing(hum_clip(raw({{4, 2, 60}, {8, 2, 62}}), s)) == Placing{{0, 480}, {960, 480}});
    s.bar_one_seconds = -0.5;
    CHECK(placing(hum_clip(raw({{4, 2, 60}}), s)) == Placing{{1920, 480}});

    // Any strength and step, crowded notes: never an overlap.
    Noise noise(5);
    std::vector<Sung> many;
    double at = -2.0;
    while (at < 36.0) {
        const double length = 0.5 + 0.9 * (noise.next() + 1.0);
        many.push_back({at, length, 60.0 + 6.0 * noise.next(), 0.05 + 0.04 * noise.next()});
        at += length + 0.1 * (noise.next() + 1.0);
    }
    for (const StepLength step : {StepLength::sixteenth, StepLength::eighth, StepLength::thirty_second,
                                  StepLength::sixteenth_triplet, StepLength::quarter, StepLength::half, StepLength::bar}) {
        for (const std::uint32_t meter : {3u, 4u, 5u}) {
            for (const double strength : {0.0, 0.3, 0.5, 0.9, 1.0}) {
                HumClipSettings c = bars(2);
                c.step = step;
                c.beats_per_bar = meter;
                c.strength = strength;
                const ClipContents clip = hum_clip(raw(many), c);
                CHECK_FALSE(clip.notes.empty());
                check_one_voice(clip);
            }
        }
    }
}

TEST_CASE("hum joins a legato wobble, not a repeated note")
{
    HumTake take = raw({{0, 4, 60.4}, {4, 4, 59.8}});
    CHECK(placing(hum_clip(take, bars(1))) == Placing{{0, 960}, {960, 960}});
    take.notes[1].legato = true;
    CHECK(placing(hum_clip(take, bars(1))) == Placing{{0, 1920}});
}

TEST_CASE("hum velocity follows how loud each note was")
{
    const auto v = [](const ClipContents& c, std::size_t i) { return static_cast<int>(c.notes[i].velocity); };
    const ClipContents c = hum_clip(raw({{0, 2, 60, 0.1}, {2, 2, 62, 0.05}, {4, 2, 64, 0.2}, {6, 2, 60, 0.002}}), bars(1));
    REQUIRE(c.notes.size() == 4);
    CHECK(v(c, 2) == 112);
    CHECK(v(c, 0) == 94); // 6 dB less
    CHECK(v(c, 1) == 76); // 12 dB less
    CHECK(v(c, 3) == 40);
}

TEST_CASE("hum's clip length and meter")
{
    const HumTake take = raw({{0, 4, 60}, {12, 3, 62}});
    HumClipSettings s;
    CHECK(hum_clip(take, s).beats == 4); // as many bars as the notes need
    s.beats_per_bar = 3;
    CHECK(hum_clip(take, s).beats == 6);
    s.bars = 4;
    CHECK(hum_clip(take, s).beats == 12);
    s.bars = 1;
    CHECK(hum_clip(take, s).beats == 3);
    CHECK(hum_clip(take, s).notes.size() == 1);
    CHECK(hum_clip(HumTake{}, s).beats == 3);
    CHECK(hum_clip(HumTake{}, HumClipSettings{}).beats == 4);
    s.tempo_bpm = 0.0;
    CHECK(hum_clip(take, s).notes.empty());
}

TEST_CASE("hum turns a recording into a clip in 4/4 and 3/4")
{
    struct Case {
        double rate;
        double tempo;
        std::uint32_t meter;
    };
    for (const Case& c : {Case{48000.0, 100.0, 4}, Case{44100.0, 132.0, 3}}) {
        const double sixteenth = 15.0 / c.tempo;
        const double bar_one = 0.35; // a count-in's tail before it
        // Made up, in sixteenths over 2 bars; sung up to 15 ms off the grid.
        struct Want {
            double start, length;
            int pitch;
        };
        const std::vector<Want> want{{0, 2, 57}, {2, 1, 60}, {4, 3, 59}, {8, 2, 64}, {12, 2, 62}, {14, 1, 62}, {16, 6, 57}};
        const std::vector<double> off{0.010, -0.012, 0.015, 0.0, -0.015, 0.008, -0.005};
        std::vector<Sung> sung;
        for (std::size_t i = 0; i < want.size(); ++i) {
            sung.push_back({bar_one + want[i].start * sixteenth + off[i], want[i].length * sixteenth - 0.03,
                            want[i].pitch + off[i] * 8.0, i == 3 ? 0.2 : 0.1});
        }
        auto x = sing(c.rate, bar_one + 2.0 * c.meter * 4.0 * sixteenth, Voice::sung, sung);
        add_noise(x, 0.002, 3);
        HumClipSettings s = bars(2);
        s.tempo_bpm = c.tempo;
        s.beats_per_bar = c.meter;
        s.bar_one_seconds = bar_one;
        s.octaves = 1;
        const ClipContents clip = hum_clip(find(x, c.rate), s);
        CHECK(clip.beats == 2 * c.meter);
        CHECK(clip.name.empty());
        REQUIRE(clip.notes.size() == want.size());
        for (std::size_t i = 0; i < want.size(); ++i) {
            CHECK(clip.notes[i].pitch == want[i].pitch + 12);
            CHECK(clip.notes[i].start == static_cast<ClipTick>(want[i].start * 240.0));
            CHECK(clip.notes[i].length == static_cast<ClipTick>(want[i].length * 240.0));
        }
        CHECK(clip.notes[3].velocity == 112);
        CHECK(clip.notes[0].velocity < 100);
        check_one_voice(clip);
    }
}

TEST_CASE("hum copes with an untidy singer")
{
    // Made-up random lines at 110, each note scooped into from up to 1.5
    // semitones below, up to 20 cents and 15 ms off, its pitch and level
    // trembling, vibrato on the long ones, breath 24 dB below and mains hum.
    const double sixteenth = 15.0 / 110.0;
    std::size_t wrong = 0;
    std::size_t total = 0;
    for (std::uint32_t seed = 1; seed <= 12; ++seed) {
        Noise noise(seed);
        std::vector<Sung> sung;
        std::vector<ClipNote> want;
        double at = 0.0;
        int pitch = seed % 2 == 0 ? 48 : 60;
        while (at < 30.0) {
            const double length = std::array{1.0, 2.0, 2.0, 3.0, 4.0}[static_cast<std::size_t>((noise.next() + 1.0) * 2.499)];
            pitch = std::max(36, pitch + static_cast<int>(std::lround(4.0 * noise.next())));
            want.push_back({static_cast<std::uint8_t>(pitch), static_cast<ClipTick>(at * 240.0),
                            static_cast<ClipTick>(std::min(length, 32.0 - at) * 240.0), 0, false});
            sung.push_back({0.2 + at * sixteenth + 0.015 * noise.next(), length * sixteenth - 0.04,
                            pitch + 0.2 * noise.next(), 0.1 * std::exp(0.4 * noise.next())});
            at += length;
        }
        std::vector<double> scoop;
        for (std::size_t i = 0; i < sung.size(); ++i) {
            scoop.push_back(0.75 * (noise.next() + 1.0));
        }
        const auto index = [&](double t) {
            std::size_t n = 0;
            while (n + 1 < sung.size() && t >= sung[n + 1].start) {
                ++n;
            }
            return n;
        };
        double tremble = 0.0;
        auto x = sing(
            48000.0, 0.2 + 32.5 * sixteenth, Voice::sung,
            [&](double t) {
                const std::size_t n = index(t);
                const double into = std::max(0.0, t - sung[n].start);
                tremble = 0.9995 * tremble + 0.003 * noise.next();
                return sung[n].pitch + tremble - scoop[n] * std::exp(-into / 0.02) +
                       (into > 0.2 ? 0.35 * std::sin(two_pi * 5.5 * t) : 0.0);
            },
            [&](double t) {
                const Sung& s = sung[index(t)];
                const double in = (t - s.start) / 0.02;
                const double out = (s.start + s.length - t) / 0.04;
                return s.gain * (1.0 + 0.15 * std::sin(two_pi * 6.1 * t)) * std::clamp(std::min(in, out), 0.0, 1.0);
            });
        add_noise(x, 0.011, seed + 50);
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] += static_cast<float>(0.0012 * std::sin(two_pi * 50.0 * static_cast<double>(i) / 48000.0));
        }
        HumClipSettings s = bars(2);
        s.tempo_bpm = 110.0;
        s.bar_one_seconds = 0.2;
        const ClipContents clip = hum_clip(find(x, 48000.0), s);
        std::size_t right = 0;
        for (const ClipNote& w : want) {
            right += static_cast<std::size_t>(std::count_if(clip.notes.begin(), clip.notes.end(), [&](const ClipNote& n) {
                return n.pitch == w.pitch && n.start == w.start && n.length == w.length;
            }));
        }
        total += want.size();
        wrong += std::max(want.size(), clip.notes.size()) - right;
    }
    std::printf("hum untidy singer: %zu of %zu notes wrong (pitch, start or length)\n", wrong, total);
    CHECK(static_cast<double>(wrong) <= 0.06 * static_cast<double>(total));
}

TEST_CASE("hum analyses 8 bars quickly")
{
    // 16 s at 120: sixteen legato half-second notes to a breath, the worst
    // the singing gets for the note fit.
    const std::array<double, 8> steps{0, 5, 3, 7, 2, 8, 5, 10};
    const auto x = sing(
        48000.0, 16.0, Voice::sung,
        [&](double t) { return 50.0 + steps[static_cast<std::size_t>(t * 2.0) % 8] + 0.2 * std::sin(two_pi * 5.0 * t); },
        [](double t) { return std::fmod(t, 8.0) < 7.8 ? 0.1 : 0.0; });
    const auto t0 = std::chrono::steady_clock::now();
    const HumTake take = find(x, 48000.0);
    const auto t1 = std::chrono::steady_clock::now();
    const ClipContents clip = hum_clip(take, bars(8));
    const auto t2 = std::chrono::steady_clock::now();
    const double find_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("hum 8 bars at 120 (16 s, 48 kHz): notes found in %.0f ms, the clip made in %.3f ms\n", find_ms,
                std::chrono::duration<double, std::milli>(t2 - t1).count());
    CHECK(take.notes.size() == 32);
    CHECK(clip.notes.size() == 32);
    CHECK(find_ms < 20000.0); // only a runaway fails (debug, a busy machine)
}
