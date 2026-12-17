// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE WORLD (issue #420, ADR 0436) with a CLASSIC voice: a held
// note on the note within a few cents, as loud as TUNE; its vowel moves over
// the note (a diphthong's glide spread over it), then holds where it has
// arrived. The synthetic voices' tests: speech_world_mode_test.cpp.

#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/oscillator.hpp>
#include <pun/engine/speech_world.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr int key = 57; // A3, 220 Hz
using Audio = std::vector<float>;

std::shared_ptr<const SpeechAudio> said(const char* text)
{
    const auto r = pun::speech::render({"classic/silver", "en-us", 175, text});
    REQUIRE(r.ok());
    return r.speech;
}

// `seconds` of the first syllable held on `key`, in `mode`, CORRECT at once.
Audio sung(const std::shared_ptr<const SpeechAudio>& speech, SpeechMode mode, double seconds)
{
    SpeechSettings s = pun::test::speech_settings("x");
    s.mode = mode;
    SamplerZone z;
    z.speech = SpeechSound::make(s, {{"x", speech, SpeechWorld::analyse(*speech)}});
    z.speech_controls.correct_ms = 0.0;
    z.amp = pun::test::instant_envelope();
    VoicePool pool(4, 4, 0);
    pool.prepare(rate);
    pool.set_envelope(z);
    pool.set_osc(z);
    pool.set_speech(z);
    REQUIRE(pool.note_on(0, z, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, 0}) == KeySource::speech);
    CHECK(pool.info(0).speech_world == (mode == SpeechMode::world));
    Audio out(static_cast<std::size_t>(seconds * rate), 0.0f);
    Audio right(out.size(), 0.0f);
    for (std::size_t at = 0; at < out.size(); at += 256) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(256, out.size() - at));
        pool.render(out.data() + at, right.data() + at, n, static_cast<std::int64_t>(at));
    }
    return out;
}

double cents_at(const Audio& v, std::size_t at)
{
    const double hz = osc_frequency(key);
    const auto w = std::span<const float>(v).subspan(at, 2400);
    int strongest = 1;
    for (int h = 2; h <= 4; ++h) {
        if (pun::test::dft_magnitude(w, rate, h * hz) > pun::test::dft_magnitude(w, rate, strongest * hz)) {
            strongest = h;
        }
    }
    const double f = pun::test::peak_frequency(w, rate, strongest * hz * 0.94, strongest * hz * 1.06) / strongest;
    return pun::test::cents_between(f, hz);
}

// The note's harmonics up to 4.5 kHz over 40 ms from `at`, in dB.
std::vector<double> shape(const Audio& v, std::size_t at)
{
    const auto w = std::span<const float>(v).subspan(at, 1920);
    const double hz = osc_frequency(key);
    std::vector<double> out;
    for (int h = 1; h * hz < 4500.0; ++h) {
        out.push_back(20.0 * std::log10(pun::test::dft_magnitude(w, rate, h * hz) + 1.0e-6));
    }
    return out;
}
// The mean of the harmonics' differences in dB, the overall level taken off.
double apart_db(const std::vector<double>& a, const std::vector<double>& b)
{
    double mean = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        mean += a[i] - b[i];
    }
    mean /= static_cast<double>(a.size());
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += std::abs(a[i] - b[i] - mean);
    }
    return sum / static_cast<double>(a.size());
}

std::size_t at(double seconds)
{
    return static_cast<std::size_t>(seconds * rate);
}

} // namespace

TEST_CASE("speech world classic: a held note on the note within a few cents, as loud as TUNE", "[speech][world]")
{
    const auto speech = said("home");
    const Audio world = sung(speech, SpeechMode::world, 1.6);
    std::vector<double> c;
    for (double t = 0.25; t < 1.5; t += 0.05) {
        c.push_back(cents_at(world, at(t)));
    }
    double mean = 0.0;
    double worst = 0.0;
    for (const double x : c) {
        mean += x / static_cast<double>(c.size());
        worst = std::max(worst, std::abs(x));
    }
    INFO("mean " << mean << " worst " << worst);
    CHECK(std::abs(mean) < 3.0);
    CHECK(worst < 8.0);
    // Its loudness against TUNE's on the same note.
    const Audio tune = sung(speech, SpeechMode::tune, 1.6);
    const double w = pun::test::rms(std::span<const float>(world).subspan(at(0.2), at(1.2)));
    const double t = pun::test::rms(std::span<const float>(tune).subspan(at(0.2), at(1.2)));
    INFO("WORLD / TUNE: " << 20.0 * std::log10(w / t) << " dB");
    CHECK(std::abs(20.0 * std::log10(w / t)) < 4.0);
}

TEST_CASE("speech world classic: the vowel moves over a held note, then holds where it arrived", "[speech][world]")
{
    const Audio v = sung(said("light"), SpeechMode::world, 1.6);
    const double moved = apart_db(shape(v, at(0.15)), shape(v, at(0.75)));
    const double held = apart_db(shape(v, at(1.2)), shape(v, at(1.45)));
    INFO("moved " << moved << " dB, held " << held << " dB");
    CHECK(moved > 2.5);
    CHECK(held < 1.5);
    CHECK(pun::test::rms(std::span<const float>(v).subspan(at(1.3), at(0.2))) >
          0.3 * pun::test::rms(std::span<const float>(v).subspan(at(0.2), at(0.2))));
}

namespace {

// "cat" in WORLD in a pool, its key up at 1 s, its length known (a clip's
// note, issue #415) or not (live).
Audio closed(const std::shared_ptr<const SpeechAudio>& speech, bool known)
{
    SpeechSettings s = pun::test::speech_settings("x");
    s.mode = SpeechMode::world;
    SamplerZone z;
    z.speech = SpeechSound::make(s, {{"x", speech, SpeechWorld::analyse(*speech)}});
    z.speech_controls.correct_ms = 0.0;
    z.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    VoicePool pool(4, 4, 1);
    pool.prepare(rate);
    pool.set_envelope(z);
    pool.set_speech(z);
    pool.note_length(known ? rate : 0.0);
    REQUIRE(pool.note_on(0, z, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, 0}) == KeySource::speech);
    pool.note_length(0.0);
    CHECK(pool.info(0).speech_world);
    Audio out(at(1.5), 0.0f);
    Audio right(64);
    for (std::size_t f = 0; f < out.size(); f += 64) {
        if (f == at(1.0)) {
            pool.note_off(static_cast<std::uint8_t>(key), static_cast<std::int64_t>(f));
        }
        pool.render(out.data() + f, right.data(), 64, static_cast<std::int64_t>(f));
    }
    return out;
}

std::size_t last_sound(const Audio& v)
{
    const double floor = pun::test::peak(v) * 0.00316; // -50 dB
    std::size_t last = 0;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (std::abs(static_cast<double>(v[i])) > floor) {
            last = i;
        }
    }
    return last;
}

} // namespace

TEST_CASE("speech world classic: a clip note's closing consonants end with the note, a live one's after it",
          "[speech][world][clips]")
{
    // Issue #415 (ADR 0448) in WORLD.
    const auto speech = said("cat");
    const std::size_t off = at(1.0);
    const std::size_t clip = last_sound(closed(speech, true));
    const std::size_t live = last_sound(closed(speech, false));
    INFO("clip ends " << (static_cast<double>(clip) - static_cast<double>(off)) / 48.0 << " ms from the note's end, live "
                      << (static_cast<double>(live) - static_cast<double>(off)) / 48.0 << " ms");
    CHECK(clip <= off + at(0.010));
    CHECK(clip + at(0.025) >= off);
    CHECK(live > off + at(0.020));
}
