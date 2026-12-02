// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Slice detection (ADR 0209, issue #184): TRANSIENTS on synthetic drum
// loops, plucks, noise and a pad; EQUAL and GRID exactness; the cap, the
// dedupe and determinism.

#include <pun/engine/sample.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/engine/sound_shape.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

using pun::engine::detect_slices;
using pun::engine::max_slices;
using pun::engine::read_shape;
using pun::engine::Sample;
using pun::engine::SliceGrid;
using pun::engine::SliceMode;
using pun::engine::SliceSettings;
using pun::engine::SoundShape;
using pun::engine::tidy_slices;
using pun::engine::TimeMode;

namespace {

constexpr double pi = std::numbers::pi;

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

struct Signal {
    double rate = 48000.0;
    std::vector<float> left;
    std::vector<float> right; // empty: mono
    std::vector<std::int64_t> truth; // the hits' first frames

    [[nodiscard]] std::vector<std::int64_t> slices(const SliceSettings& settings) const
    {
        std::vector<std::span<const float>> channels{left};
        if (!right.empty()) {
            channels.emplace_back(right);
        }
        return detect_slices(channels, rate, 0, static_cast<std::int64_t>(left.size()), settings);
    }
};

Signal silence(double seconds, double rate = 48000.0, bool stereo = false)
{
    Signal s;
    s.rate = rate;
    s.left.assign(static_cast<std::size_t>(seconds * rate), 0.0f);
    if (stereo) {
        s.right = s.left;
    }
    return s;
}

void add_noise_bed(Signal& s, double amplitude, std::uint32_t seed)
{
    Noise n(seed);
    for (auto& v : s.left) {
        v += static_cast<float>(amplitude * n.next());
    }
    for (auto& v : s.right) {
        v += static_cast<float>(amplitude * n.next());
    }
}

// Mixes `sound` in at `at`, with a 30 ms fade at its end (so its end is no
// click). `pan` 0 = left only ... 1 = right only (stereo signals); mono
// ignores it.
void add(Signal& s, std::int64_t at, std::vector<double> sound, double pan = 0.5)
{
    const auto fade = std::min(sound.size(), static_cast<std::size_t>(0.030 * s.rate));
    for (std::size_t i = 0; i < fade; ++i) {
        sound[sound.size() - 1 - i] *= 0.5 - 0.5 * std::cos(pi * static_cast<double>(i) / static_cast<double>(fade));
    }
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const auto f = static_cast<std::size_t>(at) + i;
        if (f >= s.left.size()) {
            break;
        }
        if (s.right.empty()) {
            s.left[f] += static_cast<float>(sound[i]);
        } else {
            s.left[f] += static_cast<float>(sound[i] * std::sqrt(2.0 * (1.0 - pan)));
            s.right[f] += static_cast<float>(sound[i] * std::sqrt(2.0 * pan));
        }
    }
}

enum class Drum { kick, snare, hat };

// Kick: a sine sweeping 160 -> 50 Hz, 0.25 s decay. Snare: a 190 Hz tone
// and noise. Hat: high-passed noise, 30 ms decay. All start at their first
// frame (phase 0, no fade in).
std::vector<double> drum(Drum kind, double amplitude, double rate, std::uint32_t seed)
{
    Noise n(seed);
    const double seconds = kind == Drum::kick ? 0.6 : kind == Drum::snare ? 0.4 : 0.15;
    std::vector<double> out(static_cast<std::size_t>(seconds * rate));
    double phase = 0.0;
    double prev = 0.0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        double v = 0.0;
        switch (kind) {
        case Drum::kick: {
            const double hz = 50.0 + 110.0 * std::exp(-t / 0.03);
            phase += 2.0 * pi * hz / rate;
            v = std::sin(phase) * std::exp(-t / 0.25);
            break;
        }
        case Drum::snare: {
            phase += 2.0 * pi * 190.0 / rate;
            v = 0.5 * std::sin(phase) * std::exp(-t / 0.08) + 0.7 * n.next() * std::exp(-t / 0.1);
            break;
        }
        case Drum::hat: {
            const double w = n.next();
            v = 0.8 * (w - prev) * std::exp(-t / 0.03);
            prev = w;
            break;
        }
        }
        out[i] = amplitude * v;
    }
    return out;
}

// A drum loop: `pattern` is 16 steps per bar, each a set of 'k' 's' 'h'
// letters or '.'; `swing_ms` humanises every hit by up to that much.
Signal drum_loop(const char* const* bars, std::size_t bar_count, double bpm, double rate, bool stereo,
                 double noise, double swing_ms, std::uint32_t seed)
{
    const double lead = 0.05;
    const double step = 15.0 / bpm;
    Signal s = silence(lead + static_cast<double>(bar_count) * 16.0 * step + 0.5, rate, stereo);
    add_noise_bed(s, noise, seed);
    Noise jitter(seed + 7);
    std::uint32_t drum_seed = seed * 31;
    for (std::size_t b = 0; b < bar_count; ++b) {
        for (std::size_t i = 0; i < 16; ++i) {
            const char c = bars[b][i];
            if (c == '.') {
                continue;
            }
            const double at = lead + static_cast<double>(b * 16 + i) * step + swing_ms * 1e-3 * jitter.next();
            const auto frame = static_cast<std::int64_t>(std::llround(at * rate));
            const Drum kind = c == 'k' ? Drum::kick : c == 's' ? Drum::snare : Drum::hat;
            const double amp = (c == 'k' ? 0.8 : c == 's' ? 0.6 : 0.25) * (0.8 + 0.2 * jitter.next());
            add(s, frame, drum(kind, amp, rate, ++drum_seed), 0.5 + 0.3 * jitter.next());
            s.truth.push_back(frame);
        }
    }
    return s;
}

// A plucked string: harmonics 1..12 at 1/k, the higher ones decaying faster,
// the fundamental over `decay` seconds, starting at full level.
std::vector<double> pluck(double hz, double amplitude, double decay, double seconds, double rate)
{
    std::vector<double> out(static_cast<std::size_t>(seconds * rate), 0.0);
    for (int k = 1; k <= 12 && k * hz < 0.45 * rate; ++k) {
        const double w = 2.0 * pi * k * hz / rate;
        const double tau = decay / (1.0 + 0.5 * (k - 1));
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double t = static_cast<double>(i) / rate;
            out[i] += amplitude / k * std::sin(w * static_cast<double>(i)) * std::exp(-t / tau);
        }
    }
    return out;
}

struct Score {
    std::size_t truths = 0;
    std::size_t found = 0;   // markers after S
    std::size_t matched = 0; // truths with a marker within the tolerance
    std::size_t correct = 0; // markers within the tolerance of a truth
    double worst_ms = 0.0;   // the largest |marker - truth| among the matches
    double mean_ms = 0.0;    // the mean signed (marker - truth): negative = before the attack
    double latest_ms = -1e9; // the latest marker relative to its truth

    [[nodiscard]] double recall() const { return truths ? static_cast<double>(matched) / static_cast<double>(truths) : 1.0; }
    [[nodiscard]] double precision() const { return found ? static_cast<double>(correct) / static_cast<double>(found) : 1.0; }
};

// Truths within 10 ms of each other count as one hit (the first); a truth
// at S is not scored (S is always a slice).
Score score(const Signal& s, const std::vector<std::int64_t>& slices, double tolerance_ms = 5.0)
{
    std::vector<std::int64_t> truth = s.truth;
    std::sort(truth.begin(), truth.end());
    std::vector<std::int64_t> hits;
    for (const auto t : truth) {
        if (hits.empty() || static_cast<double>(t - hits.back()) > 0.010 * s.rate) {
            hits.push_back(t);
        }
    }
    const auto tol = static_cast<std::int64_t>(tolerance_ms * 1e-3 * s.rate);
    Score r;
    r.truths = hits.size();
    r.found = slices.empty() ? 0 : slices.size() - 1;
    double sum = 0.0;
    for (const auto h : hits) {
        std::int64_t best = -1;
        for (std::size_t i = 1; i < slices.size(); ++i) {
            if (std::abs(slices[i] - h) <= tol && (best < 0 || std::abs(slices[i] - h) < std::abs(best - h))) {
                best = slices[i];
            }
        }
        if (best >= 0) {
            ++r.matched;
            const double ms = static_cast<double>(best - h) * 1e3 / s.rate;
            r.worst_ms = std::max(r.worst_ms, std::abs(ms));
            r.latest_ms = std::max(r.latest_ms, ms);
            sum += ms;
        }
    }
    r.mean_ms = r.matched ? sum / static_cast<double>(r.matched) : 0.0;
    for (std::size_t i = 1; i < slices.size(); ++i) {
        const bool near = std::any_of(hits.begin(), hits.end(), [&](std::int64_t h) {
            return std::abs(slices[i] - h) <= tol;
        });
        r.correct += near ? 1 : 0;
    }
    return r;
}

void report(const char* what, const Score& r)
{
    std::printf("slices %-28s hits %3zu  found %3zu  recall %.3f  precision %.3f  mean %+.2f ms  worst %.2f ms  "
                "latest %+.2f ms\n",
                what, r.truths, r.found, r.recall(), r.precision(), r.mean_ms, r.worst_ms, r.latest_ms);
}

SliceSettings transients(double sens = pun::engine::default_slice_sensitivity)
{
    SliceSettings s;
    s.mode = SliceMode::transients;
    s.sensitivity = sens;
    return s;
}

const char* const rock[] = {"k.h.s.h.k.hkshh.", "k.h.s.hkk.h.s.hs"};
const char* const funk[] = {"k.hhs.hkh.khs.hh", "khh.s.hhk.hks.hk"};
const char* const hats16[] = {"khhhshhhkhhhshhh", "khhhshhkkhhhshhh"};
const char* const sparse[] = {"k.......s.......", "k.....k.s......."};

Signal plucks(double rate, std::uint32_t seed)
{
    Signal s = silence(8.0, rate);
    add_noise_bed(s, 0.003, seed);
    Noise r(seed + 1);
    const double notes[] = {110.0, 146.83, 196.0, 110.0, 220.0, 164.81, 164.81, 261.63, 98.0, 130.81, 293.66, 87.31};
    double at = 0.08;
    for (const double hz : notes) {
        const auto frame = static_cast<std::int64_t>(std::llround(at * rate));
        add(s, frame, pluck(hz, 0.35 + 0.15 * r.next(), 1.8, 3.0, rate));
        s.truth.push_back(frame);
        at += 0.32 + 0.25 * (r.next() + 1.0);
    }
    return s;
}

Signal white_noise(double seconds, double amplitude, std::uint32_t seed)
{
    Signal s = silence(seconds);
    add_noise_bed(s, amplitude, seed);
    return s;
}

// A held chord of detuned saws with a 300 ms fade in, 5 Hz vibrato and a
// slow tremolo.
Signal pad(double seconds)
{
    Signal s = silence(seconds, 48000.0, true);
    const double notes[] = {220.0, 277.18, 329.63, 440.0};
    for (std::size_t c = 0; c < 2; ++c) {
        auto& out = c == 0 ? s.left : s.right;
        for (std::size_t v = 0; v < 4; ++v) {
            for (int d = -1; d <= 1; ++d) {
                const double base = notes[v] * (1.0 + 0.003 * d + 0.001 * static_cast<double>(c));
                double phase = 0.3 * static_cast<double>(v) + 0.7 * d;
                for (std::size_t i = 0; i < out.size(); ++i) {
                    const double t = static_cast<double>(i) / s.rate;
                    const double hz = base * (1.0 + 0.004 * std::sin(2.0 * pi * 5.0 * t + static_cast<double>(v)));
                    phase += hz / s.rate;
                    phase -= std::floor(phase);
                    // a gentle saw: the first 8 harmonics
                    double saw = 0.0;
                    for (int k = 1; k <= 8; ++k) {
                        saw += std::sin(2.0 * pi * k * phase) / k;
                    }
                    const double env = std::min(1.0, t / 0.3) * (0.85 + 0.15 * std::sin(2.0 * pi * 0.7 * t));
                    out[i] += static_cast<float>(0.025 * saw * env);
                }
            }
        }
    }
    return s;
}

std::size_t hits_after_start(const std::vector<std::int64_t>& slices)
{
    return slices.empty() ? 0 : slices.size() - 1;
}

} // namespace

TEST_CASE("slices TRANSIENTS finds the hits of drum loops within 5 ms", "[slices]")
{
    struct Case {
        const char* name;
        const char* const* bars;
        double bpm;
        double rate;
        bool stereo;
        double noise;
        double swing_ms;
    };
    const Case cases[] = {
        {"rock 120 mono", rock, 120.0, 48000.0, false, 0.005, 0.0},
        {"rock 96 stereo swing", rock, 96.0, 48000.0, true, 0.005, 6.0},
        {"funk 100 44.1k noisy", funk, 100.0, 44100.0, false, 0.02, 4.0},
        {"16th hats 128 stereo", hats16, 128.0, 48000.0, true, 0.01, 3.0},
        {"sparse 90 96k", sparse, 90.0, 96000.0, false, 0.005, 0.0},
    };
    std::size_t truths = 0;
    std::size_t matched = 0;
    std::size_t found = 0;
    std::size_t correct = 0;
    std::uint32_t seed = 1;
    for (const Case& c : cases) {
        const Signal s = drum_loop(c.bars, 2, c.bpm, c.rate, c.stereo, c.noise, c.swing_ms, ++seed);
        const Score r = score(s, s.slices(transients()));
        report(c.name, r);
        CAPTURE(c.name, r.recall(), r.precision(), r.worst_ms, r.latest_ms);
        // The misses (as built): a quiet hat one 1/16 after a snare, only
        // ~5 dB over the snare's noise tail, is masked (one per bar here).
        CHECK(r.recall() >= 0.85);
        CHECK(r.precision() >= 0.95);
        CHECK(r.worst_ms <= 5.0);
        CHECK(r.latest_ms <= 1.0); // just before the attack, not into it
        truths += r.truths;
        matched += r.matched;
        found += r.found;
        correct += r.correct;
    }
    const double recall = static_cast<double>(matched) / static_cast<double>(truths);
    const double precision = static_cast<double>(correct) / static_cast<double>(found);
    std::printf("slices drum loops total: recall %.3f (%zu / %zu)  precision %.3f (%zu / %zu)\n", recall, matched,
                truths, precision, correct, found);
    CHECK(recall >= 0.93);
    CHECK(precision >= 0.97);
}

TEST_CASE("slices TRANSIENTS finds plucks with long decays", "[slices]")
{
    const double rates[] = {48000.0, 44100.0};
    std::uint32_t seed = 40;
    for (const double rate : rates) {
        const Signal s = plucks(rate, ++seed);
        const Score r = score(s, s.slices(transients()));
        report(rate == 48000.0 ? "plucks 48k" : "plucks 44.1k", r);
        CAPTURE(rate, r.recall(), r.precision(), r.worst_ms);
        CHECK(r.recall() >= 0.9);
        CHECK(r.precision() >= 0.9);
        CHECK(r.worst_ms <= 5.0);
        CHECK(r.latest_ms <= 1.0);
    }
}

TEST_CASE("slices TRANSIENTS gives few hits on noise and a held pad at the default SENS", "[slices]")
{
    const Signal quiet = white_noise(4.0, 0.05, 3);
    const Signal loud = white_noise(4.0, 0.5, 4);
    const Signal held = pad(4.0);
    const auto n_quiet = hits_after_start(quiet.slices(transients()));
    const auto n_loud = hits_after_start(loud.slices(transients()));
    const auto n_pad = hits_after_start(held.slices(transients()));
    std::printf("slices false hits at SENS 50%%: noise -26 dB %zu, noise -6 dB %zu, pad %zu (4 s each)\n", n_quiet,
                n_loud, n_pad);
    CHECK(n_quiet <= 1);
    CHECK(n_loud <= 1);
    CHECK(n_pad <= 1);
}

TEST_CASE("slices TRANSIENTS: more SENS never gives fewer slices", "[slices]")
{
    const Signal signals[] = {
        drum_loop(funk, 2, 100.0, 48000.0, false, 0.02, 4.0, 11),
        plucks(48000.0, 12),
        white_noise(3.0, 0.2, 13),
        pad(3.0),
    };
    for (const Signal& s : signals) {
        std::size_t last = 0;
        std::size_t at_0 = 0;
        for (int step = 0; step <= 10; ++step) {
            const double sens = step / 10.0;
            const std::size_t n = s.slices(transients(sens)).size();
            CAPTURE(sens, n, last);
            CHECK(n >= last);
            if (step == 0) {
                at_0 = n;
            }
            last = n;
        }
        CHECK(last >= at_0);
        CHECK(last >= 1);
    }
}

TEST_CASE("slices EQUAL divides S-E exactly", "[slices]")
{
    const Signal s = white_noise(3.0, 0.1, 5);
    const std::span<const float> channels[] = {s.left};
    const std::uint32_t parts[] = {4, 8, 16, 32};
    for (const auto p : parts) {
        SliceSettings settings;
        settings.mode = SliceMode::equal;
        settings.equal_parts = p;
        const std::int64_t start = 1001;
        const std::int64_t end = 120000; // 118999 frames: not a multiple of any part count
        const auto slices = detect_slices(channels, 48000.0, start, end, settings);
        REQUIRE(slices.size() == p);
        for (std::uint32_t i = 0; i < p; ++i) {
            const double exact = static_cast<double>(start) + static_cast<double>(i) * (end - start) / p;
            CHECK(std::abs(static_cast<double>(slices[i]) - exact) <= 0.5);
        }
    }
    // 96000 frames in 32 parts: 3000 each, exactly.
    SliceSettings settings;
    settings.mode = SliceMode::equal;
    settings.equal_parts = 32;
    const auto slices = detect_slices(channels, 48000.0, 0, 96000, settings);
    REQUIRE(slices.size() == 32);
    for (std::size_t i = 0; i < 32; ++i) {
        CHECK(slices[i] == static_cast<std::int64_t>(i) * 3000);
    }
}

TEST_CASE("slices GRID: 1/4, 1/8, 1/16 at the tempo, counted from S, with the speed", "[slices]")
{
    const Signal s = white_noise(4.0, 0.1, 6);
    const std::span<const float> channels[] = {s.left};
    SliceSettings settings;
    settings.mode = SliceMode::grid;
    settings.tempo_bpm = 120.0; // a beat is 24000 frames at 48 kHz
    const std::int64_t start = 500;
    const std::int64_t end = 500 + 96000; // 2 s: 4 beats

    settings.grid = SliceGrid::quarter;
    CHECK(detect_slices(channels, 48000.0, start, end, settings) ==
          std::vector<std::int64_t>{500, 24500, 48500, 72500});
    settings.grid = SliceGrid::eighth;
    auto slices = detect_slices(channels, 48000.0, start, end, settings);
    REQUIRE(slices.size() == 8);
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(slices[i] == start + static_cast<std::int64_t>(i) * 12000);
    }
    settings.grid = SliceGrid::sixteenth;
    slices = detect_slices(channels, 48000.0, start, end, settings);
    REQUIRE(slices.size() == 16);
    for (std::size_t i = 0; i < 16; ++i) {
        CHECK(slices[i] == start + static_cast<std::int64_t>(i) * 6000);
    }

    // At SPEED 2x a 1/16 of playback is twice the source frames.
    settings.speed = 2.0;
    slices = detect_slices(channels, 48000.0, start, end, settings);
    REQUIRE(slices.size() == 8);
    CHECK(slices[1] == start + 12000);

    // A fractional step rounds each marker from S, so it does not drift.
    settings.speed = 1.0;
    settings.tempo_bpm = 140.0; // a 1/16 is 5142.857 frames
    slices = detect_slices(channels, 48000.0, 0, 192000, settings);
    REQUIRE(slices.size() > 30);
    for (std::size_t i = 0; i < slices.size(); ++i) {
        CHECK(slices[i] == std::llround(static_cast<double>(i) * 48000.0 * 15.0 / 140.0));
    }

    // An invalid tempo: S only.
    settings.tempo_bpm = 0.0;
    CHECK(detect_slices(channels, 48000.0, start, end, settings) == std::vector<std::int64_t>{start});
}

TEST_CASE("slices GRID with a BARS shape's tempo and speed divides S-E into its sixteenths", "[slices]")
{
    // A 1.37 s loop set to 1 bar at 100 bpm: the readout's speed stretches
    // it, and the grid lands on S-E / 16 exactly.
    const Signal s = white_noise(2.0, 0.1, 7);
    const auto sample = Sample::make_mono(48000.0, s.left);
    SoundShape shape;
    shape.start = 3000;
    shape.end = 3000 + 65760;
    shape.mode = TimeMode::bars;
    shape.bars = 1.0;
    shape.tempo_bpm = 100.0;
    const auto readout = read_shape(*sample, shape);
    SliceSettings settings;
    settings.mode = SliceMode::grid;
    settings.grid = SliceGrid::sixteenth;
    settings.tempo_bpm = shape.tempo_bpm;
    settings.speed = readout.speed;
    const auto slices = detect_slices(*sample, readout.start, readout.end, settings);
    REQUIRE(slices.size() == 16);
    for (std::size_t i = 0; i < 16; ++i) {
        CHECK(slices[i] == 3000 + static_cast<std::int64_t>(i) * 65760 / 16);
    }
}

TEST_CASE("slices are capped at 64 and never closer than 10 ms", "[slices]")
{
    // 1/16 hats at 160 bpm over 8 bars: 128 hits.
    const char* const busy[] = {"khhhshhhkhhhshhh", "khhhshhhkhhhshhh", "khhhshhhkhhhshhh", "khhhshhhkhhhshhh",
                                "khhhshhhkhhhshhh", "khhhshhhkhhhshhh", "khhhshhhkhhhshhh", "khhhshhhkhhhshhh"};
    const Signal s = drum_loop(busy, 8, 160.0, 48000.0, false, 0.005, 0.0, 21);
    const auto t0 = std::chrono::steady_clock::now();
    const auto slices = s.slices(transients(1.0));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("slices TRANSIENTS on %.1f s at 48 kHz: %.1f ms (%.2f ms per second of audio)\n",
                static_cast<double>(s.left.size()) / s.rate, ms, ms * s.rate / static_cast<double>(s.left.size()));
    CHECK(slices.size() == max_slices);
    CHECK(std::is_sorted(slices.begin(), slices.end()));
    CHECK(slices.front() == 0);
    for (std::size_t i = 1; i < slices.size(); ++i) {
        CHECK(slices[i] - slices[i - 1] >= 480);
    }
    // The 64 kept are the strongest: every kick and snare (32 of them) is
    // among them.
    const Score r = score(s, slices);
    CHECK(r.precision() >= 0.95);

    const std::span<const float> channels[] = {s.left};
    SliceSettings settings;
    settings.mode = SliceMode::grid;
    settings.grid = SliceGrid::sixteenth;
    settings.tempo_bpm = 160.0;
    const auto grid = detect_slices(channels, 48000.0, 0, static_cast<std::int64_t>(s.left.size()), settings);
    CHECK(grid.size() == max_slices);
    CHECK(grid.back() == std::llround(63.0 * 48000.0 * 15.0 / 160.0)); // the first 64 in time

    settings.mode = SliceMode::equal;
    settings.equal_parts = 32;
    const auto tiny = detect_slices(channels, 48000.0, 0, 9600, settings); // 200 ms: 6.25 ms parts
    CHECK(tiny.size() == 16); // every other one goes: 12.5 ms apart
    for (std::size_t i = 1; i < tiny.size(); ++i) {
        CHECK(tiny[i] - tiny[i - 1] >= 480);
    }
}

TEST_CASE("slices tidy_slices sorts, puts S first and drops close or outside markers", "[slices]")
{
    const std::vector<std::int64_t> markers{9000, 1000, 1200, 5000, 4700, 20000, -5, 47900, 48000, 60000};
    CHECK(tidy_slices(markers, 48000.0, 0, 48000) == std::vector<std::int64_t>{0, 1000, 4700, 9000, 20000});
    CHECK(tidy_slices({}, 48000.0, 100, 200) == std::vector<std::int64_t>{100});
    CHECK(tidy_slices({5}, 48000.0, 200, 100).empty());
    std::vector<std::int64_t> many;
    for (std::int64_t i = 0; i < 200; ++i) {
        many.push_back(i * 1000);
    }
    const auto capped = tidy_slices(many, 48000.0, 0, 200000);
    CHECK(capped.size() == max_slices);
    CHECK(capped.back() == 63000);
}

TEST_CASE("slices detection is deterministic and the Sample overload matches", "[slices]")
{
    const Signal s = drum_loop(funk, 2, 100.0, 48000.0, true, 0.02, 4.0, 31);
    const auto a = s.slices(transients());
    const auto b = s.slices(transients());
    CHECK(a == b);
    const auto sample = Sample::make_stereo(48000.0, s.left, s.right);
    CHECK(detect_slices(*sample, 0, sample->frames(), transients()) == a);

    // A sub-range: S first, every marker inside it, the same hits as the
    // whole sound's within it (the detector reads the context around S).
    const std::int64_t start = 30000;
    const std::int64_t end = 150000;
    const auto part = detect_slices(*sample, start, end, transients());
    REQUIRE(!part.empty());
    CHECK(part.front() == start);
    for (std::size_t i = 1; i < part.size(); ++i) {
        CHECK(part[i] > start);
        CHECK(part[i] < end);
        CHECK(std::find(a.begin(), a.end(), part[i]) != a.end());
    }
}

TEST_CASE("slices edge cases: empty range, silence, bad input", "[slices]")
{
    const Signal s = silence(1.0);
    const std::span<const float> channels[] = {s.left};
    CHECK(detect_slices(channels, 48000.0, 100, 100, transients()).empty());
    CHECK(detect_slices(channels, 48000.0, 500, 100, transients()).empty());
    CHECK(detect_slices(channels, 0.0, 0, 100, transients()).empty());
    CHECK(detect_slices({}, 48000.0, 0, 100, transients()).empty());
    CHECK(detect_slices(channels, 48000.0, 0, 48000, transients()) == std::vector<std::int64_t>{0});
    CHECK(detect_slices(channels, 48000.0, -50, 10, transients()) == std::vector<std::int64_t>{0}); // clamped
    CHECK(std::string_view(pun::engine::slice_mode_name(SliceMode::transients)) == "TRANSIENTS");
    CHECK(std::string_view(pun::engine::slice_grid_name(SliceGrid::sixteenth)) == "1/16");
}
