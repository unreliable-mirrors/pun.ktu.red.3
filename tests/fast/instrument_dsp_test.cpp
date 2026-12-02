// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The instruments pack builder's sample processing (issue #247, ADR 0289),
// on synthetic audio: no CC0 sources needed. Note names, the trim (onset,
// the -60 dB tail, the longest length with its fade), the steady region and
// the loop finder (a seam that matches, judged by the click score of the
// engine's crossfade), the loudness measure and the fine pitch; for issue
// #249, the pitch of a struck sound by its partial and the synthesized kick.

#include "instrument_dsp.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

namespace in = pun::instruments;
using Catch::Approx;

namespace {

constexpr double rate = 44100.0;

std::int64_t frames(double seconds) { return static_cast<std::int64_t>(std::llround(seconds * rate)); }

// A tone with a few harmonics at `hz`, `seconds` long, through `gain(t)`.
template <class Gain>
in::Audio tone(double hz, double seconds, Gain gain, bool stereo = true)
{
    in::Audio a;
    a.rate = rate;
    const auto n = static_cast<std::size_t>(frames(seconds));
    a.channels.assign(stereo ? 2 : 1, std::vector<float>(n, 0.0f));
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double w = 2.0 * std::numbers::pi * hz * t;
        const double v = gain(t) * (0.6 * std::sin(w) + 0.25 * std::sin(2.0 * w + 0.3) + 0.15 * std::sin(3.0 * w + 1.1));
        a.channels[0][i] = static_cast<float>(v);
        if (stereo) {
            a.channels[1][i] = static_cast<float>(0.9 * v);
        }
    }
    return a;
}

// The engine's FWD seam (loop.hpp): [end - X, end) crossfades along a
// smoothstep into [start - X, start), then the read goes on from start.
// `passes` times round the loop, after the frames before it.
std::vector<float> play_loop(const std::vector<float>& x, std::int64_t start, std::int64_t end, std::int64_t xfade,
                             int passes)
{
    std::vector<float> out(x.begin(), x.begin() + start);
    const std::int64_t length = end - start;
    for (int p = 0; p < passes; ++p) {
        for (std::int64_t i = start; i < end; ++i) {
            double v = x[static_cast<std::size_t>(i)];
            if (xfade > 0 && i >= end - xfade) {
                const double t = static_cast<double>(end - i) / static_cast<double>(xfade);
                const double w = t * t * (3.0 - 2.0 * t);
                v = w * v + (1.0 - w) * x[static_cast<std::size_t>(i - length)];
            }
            out.push_back(static_cast<float>(v));
        }
    }
    return out;
}

} // namespace

TEST_CASE("instrument dsp: note names as the sources write them", "[instruments][tools]")
{
    CHECK(in::note_from_name("C4") == 60);
    CHECK(in::note_from_name("A#0") == 22);
    CHECK(in::note_from_name("Bb0") == 22);
    CHECK(in::note_from_name("a0") == 21);
    CHECK(in::note_from_name("F#7") == 102);
    CHECK(in::note_from_name("C-1") == 0);
    CHECK(in::note_from_name("G9") == 127);
    CHECK(in::note_from_name("G#9") == -1); // past 127
    CHECK(in::note_from_name("H3") == -1);
    CHECK(in::note_from_name("C") == -1);
    CHECK(in::note_from_name("C4x") == -1);
    CHECK(in::note_hz(69) == Approx(440.0));
    CHECK(in::note_hz(60) == Approx(261.6255653));
}

TEST_CASE("instrument dsp: the trim cuts the silence before the onset and the tail below -60 dB", "[instruments][tools]")
{
    // 100 ms of silence, then a tone decaying 60 dB in 2 s, then 2 s of a
    // faint hiss 80 dB down.
    const double decay = std::log(1000.0) / 2.0; // e^-kt reaches 1/1000 at 2 s
    in::Audio a = tone(220.0, 4.1, [&](double t) { return t < 0.1 ? 0.0 : 0.8 * std::exp(-decay * (t - 0.1)); });
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> hiss(-1e-4f, 1e-4f);
    for (auto& c : a.channels) {
        for (auto& v : c) {
            v += hiss(rng);
        }
    }
    in::TrimSettings s;
    const in::TrimResult r = in::find_trim(a, s);
    CHECK(r.start == Approx(static_cast<double>(frames(0.1 - 0.003))).margin(static_cast<double>(frames(0.002))));
    CHECK(r.tail_cut);
    CHECK_FALSE(r.capped);
    // Where the peak over 10 ms windows falls under -60 dB of the peak: about
    // 2 s after the onset (the waveform's own peaks sit a little above the decay).
    CHECK(static_cast<double>(r.end - frames(0.1)) / rate == Approx(2.0).margin(0.06));

    in::TrimResult t;
    const in::Audio trimmed = in::trim(a, s, &t);
    CHECK(trimmed.frames() == t.end - t.start);
    CHECK(std::abs(trimmed.channels[0].front()) < 1e-3f); // faded in from the pre-roll
    CHECK(std::abs(trimmed.channels[0].back()) < 1e-6f);  // faded out

    // No longer than 1 s from the onset: capped, with a long fade.
    s.max_seconds = 1.0;
    const in::Audio capped = in::trim(a, s, &t);
    CHECK(t.capped);
    CHECK(static_cast<double>(capped.frames()) / rate == Approx(1.0).margin(0.001));
    CHECK(std::abs(capped.channels[0].back()) < 1e-6f);
    CHECK(in::peak(capped, capped.frames() - frames(0.01), capped.frames()) < 0.05f * in::peak(capped));
}

TEST_CASE("instrument dsp: the steady region of a sustained sound", "[instruments][tools]")
{
    // A 200 ms attack, 2 s held, a 300 ms release.
    const in::Audio a = tone(330.0, 2.5, [](double t) {
        if (t < 0.2) {
            return 0.5 * t / 0.2;
        }
        if (t < 2.2) {
            return 0.5;
        }
        return 0.5 * std::max(0.0, 1.0 - (t - 2.2) / 0.3);
    });
    const in::Region r = in::steady_region(a, 3.0);
    CHECK(static_cast<double>(r.start) / rate > 0.1);
    CHECK(static_cast<double>(r.start) / rate < 0.25);
    CHECK(static_cast<double>(r.end) / rate > 2.15);
    CHECK(static_cast<double>(r.end) / rate < 2.35);
}

TEST_CASE("instrument dsp: the loop finder's seam matches, where a loop of any length clicks", "[instruments][tools]")
{
    // A held tone whose period isn't a whole number of frames (233.08 Hz:
    // 189.2 frames), with a slow wobble in level.
    const double hz = 233.08;
    const in::Audio a = tone(hz, 3.0, [](double t) { return 0.4 * (1.0 + 0.02 * std::sin(2.0 * std::numbers::pi * 0.7 * t)); });
    in::LoopSearch s;
    s.region = {frames(0.3), frames(2.9)};
    s.min_length = frames(0.8);
    s.max_length = frames(1.6);
    s.crossfade = frames(0.03);
    s.latest_end = frames(2.5);
    const in::LoopFound loop = in::find_loop(a, s);
    REQUIRE(loop.ok);
    CHECK(loop.end <= frames(2.5));
    CHECK(loop.end - loop.start >= s.min_length);
    CHECK(loop.end - loop.start <= s.max_length);
    CHECK(loop.start - s.crossfade >= s.region.start);
    CHECK(loop.correlation > 0.999);
    CHECK(std::abs(loop.level_diff_db) < 0.2);
    // A whole number of periods, within a frame.
    const double periods = static_cast<double>(loop.end - loop.start) * hz / rate;
    CHECK(std::abs(periods - std::round(periods)) * rate / hz < 1.0);

    // Played through the engine's seam three times: no click.
    const auto good = play_loop(a.channels[0], loop.start, loop.end, s.crossfade, 3);
    const double good_click = in::click_score_db(good, rate, frames(0.4), static_cast<std::int64_t>(good.size()));
    // A loop half a period off, with a hard seam: a click.
    const std::int64_t off = loop.start + static_cast<std::int64_t>(rate / hz / 2.0);
    const auto bad = play_loop(a.channels[0], off, loop.end, 0, 3);
    const double bad_click = in::click_score_db(bad, rate, frames(0.4), static_cast<std::int64_t>(bad.size()));
    INFO("found loop: click score " << good_click << " dB; half a period off, hard seam: " << bad_click << " dB");
    CHECK(good_click < 6.0); // a steady tone's own: 2 ms windows on a 4.3 ms period
    CHECK(bad_click > 20.0);
    // And the level holds through the found seam.
    CHECK(in::ripple_db(good, rate, frames(0.4), static_cast<std::int64_t>(good.size())) < 0.5);
}

TEST_CASE("instrument dsp: the click check counts what a seam adds, not a saturated tone's own knees",
          "[instruments][tools]")
{
    // Issue #263 (ADR 0307): a sine through tanh at a high drive (a sub bass
    // into tape) has sharp knees in every cycle, so its click score is high
    // with no seam at all; the check scores a held note against the same
    // audio's own in a seam-free window. 110.25 Hz: a period of 400 frames.
    const double hz = rate / 400.0;
    const double drive = std::pow(10.0, 24.0 / 20.0); // +24 dB into the curve
    const auto n = static_cast<std::size_t>(frames(2.5));
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double fade = std::min(1.0, t / 0.05);
        x[i] = static_cast<float>(0.7 * fade * std::tanh(drive * std::sin(2.0 * std::numbers::pi * hz * t)));
    }
    // A loop of 100 whole periods ending near 2 s, a 30 ms X-Fade, three passes.
    const std::int64_t end = 220 * 400;
    const std::int64_t start = end - 100 * 400;
    const std::int64_t xfade = frames(0.03);
    const auto played = play_loop(x, start, end, xfade, 3);
    const auto size = static_cast<std::int64_t>(played.size());
    const in::Region held{frames(0.4), size};
    const in::Region own{frames(0.4), end - xfade}; // the steady part before the first X-Fade
    const in::ClickExcess good = in::click_excess(played, rate, held, own);
    // The same loop a quarter period off, with a hard seam: a real click.
    const auto clicked = play_loop(x, start + 100, end, 0, 3);
    const in::ClickExcess bad =
        in::click_excess(clicked, rate, {frames(0.4), static_cast<std::int64_t>(clicked.size())}, {frames(0.4), end});
    INFO("saturated, whole loop: held " << good.held_db << " dB, own " << good.own_db << " dB; a quarter period off, "
                                        "hard seam: held " << bad.held_db << " dB, own " << bad.own_db << " dB");
    CHECK(good.held_db > 12.0);      // the old absolute limit would fail it
    CHECK(good.excess_db() < 1.0);   // the seam adds nothing
    CHECK(good.excess_db() > -1.0);
    CHECK(bad.excess_db() > 6.0);    // the new limit catches the seam
    CHECK(bad.own_db == Approx(good.own_db).margin(0.01)); // the same audio before the seam
    // Too short a seam-free window (under 3 windows): no baseline.
    CHECK(in::click_excess(played, rate, held, {frames(0.4), frames(0.4) + 100}).own_db == 0.0);
}

TEST_CASE("instrument dsp: loudness, peak and the stereo side", "[instruments][tools]")
{
    // A 1 kHz sine at -20 dBFS in both channels reads about -20 LUFS (BS.1770:
    // K-weighting is +0.69 dB at 1 kHz, the offset -0.691).
    in::Audio a;
    a.rate = rate;
    a.channels.assign(2, std::vector<float>(static_cast<std::size_t>(frames(1.0))));
    for (std::size_t i = 0; i < a.channels[0].size(); ++i) {
        const auto v = static_cast<float>(0.1 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / rate));
        a.channels[0][i] = v;
        a.channels[1][i] = v;
    }
    CHECK(in::loudest_momentary_lufs(a) == Approx(-20.0).margin(0.2));
    CHECK(in::db_of_gain(in::peak(a)) == Approx(-20.0).margin(0.01));
    CHECK(in::side_to_mid_db(a) < -200.0); // the same in both: no side
    const in::Audio mono = in::to_mono(a);
    REQUIRE(mono.channel_count() == 1);
    // One channel of the two: 3 dB down.
    CHECK(in::loudest_momentary_lufs(mono) == Approx(-23.0).margin(0.2));
    a.channels[1].assign(a.channels[1].size(), 0.0f);
    CHECK(in::side_to_mid_db(a) == Approx(0.0).margin(0.01)); // left only: side = mid
    in::apply_gain(a, 0.5);
    CHECK(in::db_of_gain(in::peak(a)) == Approx(-26.02).margin(0.01));
    // A range shorter than a window reads as one window (its energy over 400 ms).
    const double short_read = in::loudest_momentary_lufs(a, 0, 4410);
    CHECK(short_read == Approx(in::loudest_momentary_lufs(a) - 10.0 * std::log10(4.0)).margin(0.3));
}

TEST_CASE("instrument dsp: a loop that stays whole at the zone's other keys", "[instruments][tools]")
{
    // A zone covering its root and a semitone either side: the engine plays
    // those keys from copies of the same length, so the loop's period count
    // times 2^(+-1/12) should be whole numbers too.
    const double hz = 146.83; // D3: 300.3 frames
    const in::Audio a = tone(hz, 4.0, [](double) { return 0.4; });
    in::LoopSearch s;
    s.region = {frames(0.3), frames(3.9)};
    s.min_length = frames(1.0);
    s.max_length = frames(2.5);
    s.crossfade = frames(0.1);
    s.latest_end = frames(3.5);
    const std::vector<double> ratios{std::exp2(-1.0 / 12.0), std::exp2(1.0 / 12.0)};
    const in::LoopFound plain = in::find_loop(a, s);
    s.period = rate / hz;
    s.ratios = ratios;
    const in::LoopFound whole = in::find_loop(a, s);
    REQUIRE(plain.ok);
    REQUIRE(whole.ok);
    const double plain_error = in::loop_phase_error(static_cast<double>(plain.end - plain.start), rate / hz, ratios);
    INFO("phase error at +-1 semitone: " << plain_error << " without the preference, " << whole.phase_error << " with it");
    CHECK(whole.phase_error < 0.1);
    CHECK(whole.phase_error == Approx(in::loop_phase_error(static_cast<double>(whole.end - whole.start), rate / hz, ratios)));
    CHECK(whole.correlation > 0.995); // still a whole number of periods at the root
    CHECK(in::loop_phase_error(17.0 * 100.0, 100.0, ratios) < 0.05); // 17 periods: 16.05 and 18.01
    CHECK(in::loop_phase_error(8.0 * 100.0, 100.0, ratios) > 0.4);   // 8: 7.55 and 8.48
}

TEST_CASE("instrument dsp: a spaced pair to mono, lined up so a note doesn't cancel", "[instruments][tools]")
{
    // R hears the tone 1.7 ms after L: at 294 Hz that is half a period, so a
    // plain sum all but cancels it.
    const double hz = 294.0;
    const auto delay = static_cast<std::size_t>(std::llround(rate / hz / 2.0));
    in::Audio a = tone(hz, 1.0, [](double) { return 0.5; }, false);
    std::vector<float> right(a.channels[0].size(), 0.0f);
    for (std::size_t i = delay; i < right.size(); ++i) {
        right[i] = a.channels[0][i - delay];
    }
    a.channels.push_back(right);
    const in::Audio plain = in::to_mono(a);
    in::MonoAlignment m;
    const in::Audio aligned = in::to_mono_aligned(a, 3.0, &m);
    CHECK(m.lag == static_cast<std::int64_t>(delay));
    CHECK(m.plain_correlation < 0.0);
    CHECK(m.correlation > 0.99);
    INFO("plain " << in::loudest_momentary_lufs(plain) << " LUFS, aligned " << in::loudest_momentary_lufs(aligned));
    // The plain sum keeps only the even harmonic (a period of it apart): 8.5 dB down.
    CHECK(in::loudest_momentary_lufs(aligned) - in::loudest_momentary_lufs(plain) > 6.0);
    CHECK(in::loudest_momentary_lufs(aligned) == Approx(in::loudest_momentary_lufs(in::to_mono(tone(hz, 1.0, [](double) { return 0.5; }, false)))).margin(0.3));
    // A mono sound stays as it is.
    const in::Audio one = tone(hz, 0.5, [](double) { return 0.5; }, false);
    CHECK(in::to_mono_aligned(one, 3.0).channels == one.channels);
}

TEST_CASE("instrument dsp: the fine pitch near an expected note", "[instruments][tools]")
{
    for (const double note : {33.0, 45.0, 69.0, 96.0, 108.0}) {
        for (const double cents : {-30.0, 0.0, 12.0}) {
            const double hz = in::note_hz(note) * std::exp2(cents / 1200.0);
            const in::Audio a = tone(hz, 0.4, [](double) { return 0.3; }, false);
            const auto got = in::pitch_cents_near(a.channels[0], rate, in::note_hz(note));
            INFO("note " << note << " at " << cents << " cents");
            REQUIRE(got.has_value());
            CHECK(*got == Approx(cents).margin(2.0));
        }
    }
    // Silence has none.
    const std::vector<float> silence(20000, 0.0f);
    CHECK_FALSE(in::pitch_cents_near(silence, rate, 440.0).has_value());
}

TEST_CASE("instrument dsp: the pitch of a struck sound by its partial, where autocorrelation can't tell", "[instruments][tools]")
{
    // A timpani-like strike: the principal tone at hz, its overtones at
    // 1.5, 1.98 and 2.44 x (not harmonic), each decaying.
    const auto strike = [](double hz) {
        in::Audio a;
        a.rate = rate;
        const auto n = static_cast<std::size_t>(frames(0.4));
        a.channels.assign(1, std::vector<float>(n, 0.0f));
        for (std::size_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            double v = 0.0;
            for (const auto& [ratio, level] :
                 {std::pair{1.0, 0.5}, std::pair{1.5, 0.45}, std::pair{1.98, 0.3}, std::pair{2.44, 0.25}}) {
                v += level * std::exp(-t * 3.0) * std::sin(2.0 * std::numbers::pi * hz * ratio * t);
            }
            a.channels[0][i] = static_cast<float>(v * 0.5);
        }
        return a;
    };
    for (const double note : {41.0, 47.0, 55.0}) {
        for (const double cents : {-46.0, 0.0, 25.0}) {
            const in::Audio a = strike(in::note_hz(note) * std::exp2(cents / 1200.0));
            const auto got = in::partial_cents_near(a.channels[0], rate, in::note_hz(note));
            INFO("note " << note << " at " << cents << " cents");
            REQUIRE(got.has_value());
            CHECK(*got == Approx(cents).margin(1.0));
        }
    }
    // The strongest partials, loudest first, with their levels.
    const in::Audio a = strike(100.0);
    const auto partials = in::strongest_partials(a.channels[0], rate, 4);
    REQUIRE(partials.size() == 4);
    CHECK(partials[0].hz == Approx(100.0).margin(0.5));
    CHECK(partials[0].db == 0.0);
    CHECK(partials[1].hz == Approx(150.0).margin(0.5));
    CHECK(partials[1].db == Approx(20.0 * std::log10(0.45 / 0.5)).margin(0.5));
    // Nothing near a note that isn't there (only partials 30 dB down: none at all).
    CHECK_FALSE(in::partial_cents_near(a.channels[0], rate, in::note_hz(80.0)).has_value());
    const std::vector<float> silence(20000, 0.0f);
    CHECK_FALSE(in::partial_cents_near(silence, rate, 440.0).has_value());
}

TEST_CASE("instrument dsp: a synthesized kick falls in pitch and dies away, the same every time", "[instruments][tools]")
{
    in::KickSettings s;
    s.start_hz = 180.0;
    s.end_hz = 50.0;
    s.sweep_ms = 30.0;
    s.decay_ms = 100.0;
    s.seconds = 1.0;
    const in::Audio a = in::synth_kick(s, rate);
    REQUIRE(a.channel_count() == 1);
    CHECK(a.frames() == frames(1.0));
    CHECK(in::peak(a) == Approx(1.0f));
    CHECK(a.channels[0] == in::synth_kick(s, rate).channels[0]); // deterministic
    // Its pitch: near start_hz at first, end_hz once the sweep is over.
    const auto at = [&](double from, double seconds) {
        return std::span<const float>(a.channels[0].data() + frames(from), static_cast<std::size_t>(frames(seconds)));
    };
    const auto early = in::strongest_partials(at(0.0, 0.02), rate, 1, 30.0, 400.0);
    const auto late = in::strongest_partials(at(0.2, 0.2), rate, 1, 30.0, 400.0);
    REQUIRE((!early.empty() && !late.empty()));
    CHECK(early.front().hz > 100.0);
    CHECK(late.front().hz == Approx(50.0).margin(3.0));
    // It dies away: under -60 dB well before its end (the trim's tail).
    in::TrimSettings t;
    const in::TrimResult r = in::find_trim(a, t);
    CHECK(r.tail_cut);
    CHECK(static_cast<double>(r.end) / rate < 0.9);
    // The click: more of it, more high end in the first milliseconds.
    in::KickSettings clicky = s;
    clicky.click = 0.8;
    const in::Audio b = in::synth_kick(clicky, rate);
    const auto highs = [](const in::Audio& x) {
        double e = 0.0;
        for (std::size_t i = 1; i < static_cast<std::size_t>(frames(0.005)); ++i) {
            const double d = x.channels[0][i] - x.channels[0][i - 1];
            e += d * d;
        }
        return e;
    };
    CHECK(highs(b) > 2.0 * highs(a));
}

// Issue #260: a one-pitch zone becomes a zone per key, each at its own root,
// sharing the zone's sample; round robins get a group per key.
TEST_CASE("pack builder one-pitch zones: a zone per key at its own root, sharing the sample", "[instruments]")
{
    std::vector<in::LaidZone> zones;
    zones.push_back({0, 2, 1, 0, true, 0});  // a bed across keys 0-2, root 1
    zones.push_back({60, 60, 60, 0, false, 0}); // a plain zone, kept
    zones.push_back({5, 6, 5, 7, true, 0});  // a round-robin group of two variations, keys 5-6
    zones.push_back({5, 6, 5, 7, true, 0});
    std::uint32_t next_group = 8;
    const auto laid = in::lay_out_one_pitch(zones, next_group);
    REQUIRE(laid.size() == 8);
    // In place: each narrowed to its root, its own sample.
    for (std::size_t k = 0; k < 4; ++k) {
        CHECK(laid[k].key_lo == laid[k].root);
        CHECK(laid[k].key_hi == laid[k].root);
        CHECK(laid[k].of == k);
    }
    CHECK(laid[0].root == 1);
    CHECK(laid[1].root == 60);
    CHECK(laid[2].group == 7);
    CHECK(laid[3].group == 7);
    // The other keys, appended: each at its own root, playing its zone's sample.
    CHECK((laid[4].root == 0 && laid[4].key_lo == 0 && laid[4].key_hi == 0 && laid[4].of == 0 && laid[4].group == 0));
    CHECK((laid[5].root == 2 && laid[5].key_lo == 2 && laid[5].key_hi == 2 && laid[5].of == 0 && laid[5].group == 0));
    // Key 6: both variations, in one new group of their own.
    CHECK((laid[6].root == 6 && laid[6].key_lo == 6 && laid[6].of == 2 && laid[6].group == 8));
    CHECK((laid[7].root == 6 && laid[7].key_hi == 6 && laid[7].of == 3 && laid[7].group == 8));
    CHECK(next_group == 9);
    // Keys 0-2: each played by exactly one zone, at its root.
    for (int key : {0, 1, 2}) {
        int n = 0;
        for (const auto& z : laid) {
            n += z.key_lo <= key && key <= z.key_hi ? 1 : 0;
            if (z.key_lo <= key && key <= z.key_hi) {
                CHECK(z.root == key);
            }
        }
        CHECK(n == 1);
    }
    // A root outside the zone's keys is refused.
    std::uint32_t g = 1;
    CHECK_THROWS((void)in::lay_out_one_pitch({{0, 2, 5, 0, true, 0}}, g));
}
