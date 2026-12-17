// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// WORLD (issue #419, ADR 0433): a CLASSIC render analysed and sung again by
// the real-time voice keeps the pitch it is given, holds a vowel, sounds as
// loud as WORLD's own synthesis, and renders without allocating. A vowel said
// without voice is sung voiced (issue #432).

#include "support/realtime_stress.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/speech/speech.hpp>
#include <pun/world/world.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace w = pun::world;

namespace {

struct Spoken {
    pun::speech::Speech speech;
    w::Analysis analysis;
    std::shared_ptr<const w::VoiceData> data;
};

const Spoken& spoken()
{
    static const Spoken s = [] {
        Spoken r;
        const auto result = pun::speech::speak({"la", "en-us", 175});
        REQUIRE(result.ok());
        r.speech = result.speech;
        r.analysis = w::analyse(r.speech.audio.data(), r.speech.audio.size(), r.speech.sample_rate);
        r.data = w::prepare(r.analysis);
        return r;
    }();
    return s;
}

double frames_per_sample(const w::VoiceData& d)
{
    return 1000.0 / (d.frame_period_ms * d.sample_rate);
}

// Renders `samples` in blocks of 64: the position from `from` (analysis
// frames) moving `speed` frames per sample, at `hz`.
std::vector<float> sing(const w::VoiceData& d, std::size_t samples, double from, double speed, double hz)
{
    w::Voice voice(d.fft_size);
    voice.start(&d, 7);
    std::vector<float> out(samples, 0.0f);
    for (std::size_t at = 0; at < samples; at += 64) {
        const int n = static_cast<int>(std::min<std::size_t>(64, samples - at));
        const double p0 = from + speed * static_cast<double>(at);
        voice.render(out.data() + at, n, p0, p0 + speed * n, hz, hz);
    }
    return out;
}

// F0 of `audio` (DIO) over [from, to) seconds, voiced frames only, in cents
// off `hz`.
std::vector<double> cents_off(const std::vector<float>& audio, double rate, double from, double to, double hz)
{
    const w::Analysis a = w::analyse(audio.data(), audio.size(), rate);
    std::vector<double> c;
    for (std::size_t f = 0; f < a.frames(); ++f) {
        const double t = static_cast<double>(f) * a.frame_period_ms / 1000.0;
        if (t >= from && t < to && a.f0[f] > 0.0) {
            c.push_back(1200.0 * std::log2(a.f0[f] / hz));
        }
    }
    return c;
}

double median(std::vector<double> v)
{
    std::ranges::sort(v);
    return v.empty() ? 1e9 : v[v.size() / 2];
}

double rms(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    double s = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        s += static_cast<double>(v[i]) * v[i];
    }
    return std::sqrt(s / static_cast<double>(std::max<std::size_t>(1, to - from)));
}

} // namespace

TEST_CASE("WORLD analyses a CLASSIC render", "[speech][world]")
{
    const Spoken& s = spoken();
    const w::Analysis& a = s.analysis;
    CHECK(a.fft_size == 1024); // 22.05 kHz, F0 floor 71 Hz
    const double seconds = static_cast<double>(s.speech.audio.size()) / s.speech.sample_rate;
    CHECK(std::abs(static_cast<double>(a.frames()) - seconds * 200.0) < 3.0);
    REQUIRE(s.speech.syllables.size() == 1);
    const auto& y = s.speech.syllables[0];
    int voiced = 0;
    int frames = 0;
    for (std::size_t f = 0; f < a.frames(); ++f) {
        const double at = static_cast<double>(f) * 0.005 * s.speech.sample_rate;
        if (at >= static_cast<double>(y.vowel_start) && at < static_cast<double>(y.vowel_end)) {
            ++frames;
            voiced += a.f0[f] > 0.0 ? 1 : 0;
        }
    }
    CHECK(voiced > frames * 8 / 10);
    CHECK(s.data->frames() == a.frames());
}

TEST_CASE("WORLD fills the pitch of a vowel it found unvoiced", "[speech][world]")
{
    const Spoken& s = spoken();
    const auto& y = s.speech.syllables[0];
    // 60 ms of noise in the middle of the vowel, as loud as the vowel: a
    // breathy or creaky stretch the tracker calls unvoiced.
    std::vector<float> audio = s.speech.audio;
    double power = 0.0;
    for (std::size_t i = y.vowel_start; i < y.vowel_end; ++i) {
        power += static_cast<double>(audio[i]) * audio[i];
    }
    const double level = std::sqrt(power / static_cast<double>(y.vowel_end - y.vowel_start)) * std::sqrt(3.0);
    const std::size_t middle = (y.vowel_start + y.vowel_end) / 2;
    const auto half = static_cast<std::size_t>(0.03 * s.speech.sample_rate);
    std::uint32_t noise = 12345;
    for (std::size_t i = middle - half; i < middle + half; ++i) {
        noise = noise * 1664525u + 1013904223u;
        audio[i] = static_cast<float>(level * (static_cast<double>(noise) / 2147483648.0 - 1.0));
    }
    const auto unvoiced_in_vowel = [&](const w::Analysis& a) {
        int n = 0;
        for (std::size_t f = 0; f < a.frames(); ++f) {
            const double at = static_cast<double>(f) * 0.005 * s.speech.sample_rate;
            n += at >= static_cast<double>(y.vowel_start) && at < static_cast<double>(y.vowel_end) && a.f0[f] <= 0.0;
        }
        return n;
    };
    const w::Analysis plain = w::analyse(audio.data(), audio.size(), s.speech.sample_rate);
    CHECK(unvoiced_in_vowel(plain) >= 4);
    w::AnalysisOptions options;
    options.voiced_spans = {{y.vowel_start, y.vowel_end}};
    const w::Analysis filled = w::analyse(audio.data(), audio.size(), s.speech.sample_rate, options);
    CHECK(unvoiced_in_vowel(filled) == 0);
    // Outside the vowel, nothing changes.
    for (std::size_t f = 0; f < filled.frames(); ++f) {
        const double at = static_cast<double>(f) * 0.005 * s.speech.sample_rate;
        if (at < static_cast<double>(y.vowel_start) - 220.0 || at >= static_cast<double>(y.vowel_end) + 220.0) {
            CHECK(filled.f0[f] == plain.f0[f]);
        }
    }
}

TEST_CASE("WORLD sings a vowel said without voice voiced, the voiced ones as they were", "[speech][world][devoiced]")
{
    // Issue #432: only the whispered vowel's frames change.
    const std::array<pun::test::Formants, 3> vowels{pun::test::vowel_a, pun::test::vowel_i, pun::test::vowel_i};
    const auto speech = pun::test::sung_speech(150.0, 0.0, 0.0, vowels, 1);
    const pun::engine::Sample& s = speech->sample();
    const auto span = [](std::size_t i) {
        const auto at = i * static_cast<std::size_t>(pun::test::sung_frames);
        return std::pair<std::size_t, std::size_t>{at + static_cast<std::size_t>(pun::test::sung_vowel_from),
                                                   at + static_cast<std::size_t>(pun::test::sung_vowel_to)};
    };
    w::AnalysisOptions voiced_only;
    voiced_only.voiced_spans = {span(0), span(1)};
    w::AnalysisOptions all = voiced_only;
    all.voiced_spans.push_back(span(2));
    const auto frames = static_cast<std::size_t>(s.frames());
    const w::Analysis before = w::analyse(s.channel(0), frames, s.sample_rate(), voiced_only);
    const w::Analysis after = w::analyse(s.channel(0), frames, s.sample_rate(), all);
    REQUIRE(before.frames() == after.frames());
    const auto bins = static_cast<std::size_t>(after.bins());
    const double per_frame = s.sample_rate() * 0.005;
    // Its power below 1.5 kHz, and the share of all its power that is aperiodic.
    const auto low_db = [&](const w::Analysis& a, std::size_t f) {
        double e = 0.0;
        for (std::size_t k = 0; k < bins * 1500 / 12000; ++k) {
            e += a.envelope[f * bins + k];
        }
        return 10.0 * std::log10(e + 1e-30);
    };
    const auto aperiodic_share = [&](const w::Analysis& a, std::size_t f) {
        double all_power = 0.0;
        double aperiodic = 0.0;
        for (std::size_t k = 0; k < bins; ++k) {
            const double e = a.envelope[f * bins + k];
            const double r = a.aperiodicity[f * bins + k];
            all_power += e;
            aperiodic += e * r * r;
        }
        return aperiodic / all_power;
    };
    std::size_t whispered = 0;
    std::size_t sung = 0;
    double envelope_off = 0.0;     // the voiced vowels', at most
    double aperiodicity_off = 0.0; // D4C adds a little noise of its own
    for (std::size_t f = 0; f < after.frames(); ++f) {
        const double at = static_cast<double>(f) * per_frame;
        if (at >= static_cast<double>(span(2).first) + per_frame && at < static_cast<double>(span(2).second) - per_frame) {
            ++whispered;
            // Before: a hiss, D4C's unvoiced; now voiced, its power below
            // 1.5 kHz a vowel's.
            sung += before.aperiodicity[f * bins] > 0.999 && after.f0[f] > 0.0 && aperiodic_share(after, f) < 0.15 &&
                            low_db(after, f) > low_db(before, f) + 20.0
                        ? 1
                        : 0;
            continue;
        }
        if (at < static_cast<double>(span(1).second) + per_frame) {
            CHECK(after.f0[f] == before.f0[f]);
            for (std::size_t k = 0; k < bins; ++k) {
                const double e = after.envelope[f * bins + k];
                const double b = before.envelope[f * bins + k];
                envelope_off = std::max(envelope_off, std::abs(e - b) / std::max(b, 1e-20));
                aperiodicity_off = std::max(aperiodicity_off, static_cast<double>(std::abs(
                                                                  after.aperiodicity[f * bins + k] - before.aperiodicity[f * bins + k])));
            }
        }
    }
    REQUIRE(whispered > 50);
    CHECK(sung == whispered);
    INFO("envelope off " << envelope_off << ", aperiodicity off " << aperiodicity_off);
    CHECK(envelope_off < 1e-6);
    CHECK(aperiodicity_off < 0.05);
}

TEST_CASE("WORLD resynthesis sings the pitch it is given", "[speech][world]")
{
    const Spoken& s = spoken();
    const w::VoiceData& d = *s.data;
    const double rate = d.sample_rate;
    const auto& y = s.speech.syllables[0];
    const double v0 = static_cast<double>(y.vowel_start) / rate;
    const double v1 = static_cast<double>(y.vowel_end) / rate;
    for (const double hz : {165.0, 220.0, 330.0}) {
        // At spoken speed: the vowel's steady part on the note.
        const std::vector<float> out = sing(d, s.speech.audio.size(), 0.0, frames_per_sample(d), hz);
        const std::vector<double> c = cents_off(out, rate, v0 + 0.03, v1 - 0.03, hz);
        INFO(hz << " Hz: " << c.size() << " voiced frames, median " << median(c) << " cents");
        REQUIRE(c.size() >= 5);
        CHECK(std::abs(median(c)) < 15.0);
        const auto near = std::ranges::count_if(c, [](double v) { return std::abs(v) < 30.0; });
        CHECK(near * 10 >= static_cast<std::ptrdiff_t>(c.size()) * 9);
    }
}

TEST_CASE("WORLD resynthesis holds a vowel as long as asked", "[speech][world]")
{
    const Spoken& s = spoken();
    const w::VoiceData& d = *s.data;
    const auto& y = s.speech.syllables[0];
    const double middle = static_cast<double>(y.vowel_start + y.vowel_end) / 2.0 / d.sample_rate * 200.0;
    // One second on one spot of the vowel, slowly moving: a held note.
    const auto n = static_cast<std::size_t>(d.sample_rate);
    const std::vector<float> out = sing(d, n, middle - 2.0, 4.0 / static_cast<double>(n), 262.0);
    const std::vector<double> c = cents_off(out, d.sample_rate, 0.1, 0.9, 262.0);
    REQUIRE(c.size() > 140); // 160 frames: nearly all voiced
    CHECK(std::abs(median(c)) < 10.0);
    // As loud at the end as after the start: no fading or dropping out.
    const double early = rms(out, n / 10, n / 3);
    const double late = rms(out, 2 * n / 3, 9 * n / 10);
    CHECK(early > 1e-3);
    CHECK(late > early * 0.7);
    CHECK(late < early * 1.4);
}

TEST_CASE("WORLD voice is as loud as WORLD's own synthesis", "[speech][world]")
{
    const Spoken& s = spoken();
    const w::VoiceData& d = *s.data;
    const std::size_t n = s.speech.audio.size();
    std::vector<double> sung = s.analysis.f0;
    for (double& f : sung) {
        f = f > 0.0 ? 200.0 : 0.0;
    }
    const std::vector<float> reference = w::synthesise(s.analysis, sung, n);
    const std::vector<float> voice = sing(d, n, 0.0, frames_per_sample(d), 200.0);
    const auto& y = s.speech.syllables[0];
    const double ratio = rms(voice, y.vowel_start, y.vowel_end) / rms(reference, y.vowel_start, y.vowel_end);
    INFO("voice / WORLD: " << 20.0 * std::log10(ratio) << " dB");
    CHECK(std::abs(20.0 * std::log10(ratio)) < 1.5);
}

#if PUN_RT_GUARD_ENABLED

TEST_CASE("WORLD voice renders without allocating or locking", "[speech][world][rt-guard]")
{
    const Spoken& s = spoken();
    const w::VoiceData& d = *s.data;
    w::Voice voice(d.fft_size);
    std::vector<float> out(256, 0.0f);
    pun::test::ViolationLog log;
    pun::engine::AudioThreadGuard guard(&pun::test::ViolationLog::record, &log);
    {
        pun::engine::AudioThreadScope scope(guard);
        voice.start(&d, 3);
        double position = 0.0;
        for (int block = 0; block < 100; ++block) {
            voice.render(out.data(), 256, position, position + 3.0, 180.0, 240.0);
            position += 3.0;
        }
    }
    CHECK(voice.pulses() > 100);
    CHECK(log.total() == 0);
}

#endif
