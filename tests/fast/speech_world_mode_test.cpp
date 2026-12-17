// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE WORLD (issue #420, ADR 0433 decision 17, ADR 0436), with
// synthetic voices (support/test_speech.hpp): a held note on the note's pitch,
// its vowel stretched over the note; a vowel said without voice sung voiced
// (issue #432); a held vowel's level steady (issue #433); CORRECT OFF
// follows the voice's own
// intonation; the pitch movement; REV; PHRASE LOOP; the key up; the voice
// limit; the analysis made off the audio thread and published by the engine,
// TUNE until then; the audio-thread guard. With a CLASSIC voice:
// speech_world_classic_test.cpp. The set round trip: speech_set_test.cpp.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/speech_world.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr int key = 57; // A3, 220 Hz
using Audio = std::vector<float>;

std::shared_ptr<const SpeechSound> world_sound(const std::shared_ptr<const SpeechAudio>& speech,
                                               SpeechWords words = SpeechWords::syllables, bool analysed = true)
{
    SpeechSettings s = pun::test::speech_settings("x", words);
    s.mode = SpeechMode::world;
    return SpeechSound::make(s, {{"x", speech, analysed ? SpeechWorld::analyse(*speech) : nullptr}});
}

SamplerZone zone_of(std::shared_ptr<const SpeechSound> sound)
{
    SamplerZone z;
    z.speech = std::move(sound);
    z.speech_controls.correct_ms = 0.0;
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Pool {
    VoicePool pool;
    SamplerZone zone;
    Audio out;
    std::uint32_t block = 64;

    explicit Pool(SamplerZone z, std::size_t voices = 8) : pool(voices, 8, 0), zone(std::move(z))
    {
        pool.prepare(rate);
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_loop(zone);
        pool.set_filter(zone);
        pool.set_osc(zone);
        pool.set_speech(zone);
        pool.set_fm(zone);
        pool.set_pitch_env(zone);
    }
    KeySource on(int note, std::uint32_t syllable = 0)
    {
        return pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f,
                            static_cast<std::int64_t>(out.size()), SpeechNote{0, syllable});
    }
    void off(int note) { pool.note_off(static_cast<std::uint8_t>(note), static_cast<std::int64_t>(out.size())); }
    void render(std::size_t frames)
    {
        const std::size_t to = out.size() + frames;
        while (out.size() < to) {
            const std::size_t at = out.size();
            const std::size_t n = std::min<std::size_t>(block, to - at);
            out.resize(at + n, 0.0f);
            Audio right(n, 0.0f);
            pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(n), static_cast<std::int64_t>(at));
        }
    }
};

// The pitch heard over 50 ms from `at`, in cents off `hz`: the strongest of
// its first harmonics, by its peak within 3 semitones.
double cents_at(const Audio& v, std::size_t at, double hz = osc_frequency(key))
{
    const auto w = std::span<const float>(v).subspan(at, 2400);
    int strongest = 1;
    for (int h = 2; h <= 3; ++h) {
        if (pun::test::dft_magnitude(w, rate, h * hz) > pun::test::dft_magnitude(w, rate, strongest * hz)) {
            strongest = h;
        }
    }
    const double wide = std::exp2(3.0 / 12.0);
    const double f = pun::test::peak_frequency(w, rate, strongest * hz / wide, strongest * hz * wide) / strongest;
    return pun::test::cents_between(f, hz);
}
std::vector<double> cents_over(const Audio& v, double from_s, double to_s)
{
    std::vector<double> out;
    for (auto at = static_cast<std::size_t>(from_s * rate); at + 2400 <= static_cast<std::size_t>(to_s * rate); at += 2400) {
        out.push_back(cents_at(v, at));
    }
    return out;
}
double mean_of(const std::vector<double>& c)
{
    double m = 0.0;
    for (const double x : c) {
        m += x;
    }
    return m / static_cast<double>(c.size());
}
double spread_of(const std::vector<double>& c)
{
    const double m = mean_of(c);
    double s = 0.0;
    for (const double x : c) {
        s += (x - m) * (x - m);
    }
    return std::sqrt(s / static_cast<double>(c.size()));
}
double rms_at(const Audio& v, double from_s, double to_s)
{
    const auto from = static_cast<std::size_t>(from_s * rate);
    return pun::test::rms(std::span<const float>(v).subspan(from, static_cast<std::size_t>(to_s * rate) - from));
}

} // namespace

TEST_CASE("speech world: the analysis has every syllable's vowel, its sounding part inside it", "[speech][world]")
{
    const auto speech = pun::test::sung_speech(150.0);
    const auto world = SpeechWorld::analyse(*speech);
    REQUIRE(world->usable());
    const SpeechWorld::Vowel& v = world->vowel(0);
    CHECK(v.on());
    CHECK(v.from >= static_cast<double>(pun::test::sung_vowel_from));
    CHECK(v.to <= static_cast<double>(pun::test::sung_vowel_to));
    CHECK(v.to - v.from > 0.8 * static_cast<double>(pun::test::sung_vowel_to - pun::test::sung_vowel_from));
    CHECK(v.steady_from >= v.from);
    CHECK(v.steady_to <= v.to);
    // Its middle: the voice's own pitch, 150 Hz (D3 + 2 cents).
    CHECK(std::abs(world->middle(0) - (69.0 + 12.0 * std::log2(150.0 / 440.0))) < 0.2);
    // About 1.6 MB per second of speech at 5 ms frames.
    const double seconds = static_cast<double>(speech->sample().frames()) / speech->sample().sample_rate();
    INFO("bytes per second: " << static_cast<double>(world->bytes()) / seconds);
    CHECK(static_cast<double>(world->bytes()) / seconds < 2.0e6);
    // A rate WORLD's voices don't take: not usable (its notes sing as TUNE).
    const auto fast = SpeechAudio::make(Sample::make_mono(48000.0, std::vector<float>(48000, 0.1f)), {});
    CHECK_FALSE(SpeechWorld::analyse(*fast)->usable());
}

TEST_CASE("speech world: a held note on its pitch, the vowel stretched over it", "[speech][world]")
{
    Pool p(zone_of(world_sound(pun::test::sung_speech(150.0))));
    REQUIRE(p.on(key) == KeySource::speech);
    REQUIRE(p.pool.info(0).speech_world);
    p.render(static_cast<std::size_t>(1.6 * rate));
    // The syllable is 600 ms; the vowel holds on as long as the key.
    CHECK(p.pool.active_voices() == 1);
    CHECK(p.pool.info(0).vowel_held);
    const auto c = cents_over(p.out, 0.25, 1.55);
    INFO("mean " << mean_of(c) << " sd " << spread_of(c));
    CHECK(std::abs(mean_of(c)) < 5.0);
    CHECK(spread_of(c) < 5.0);
    // As loud at the end as early on: the vowel, not the silence after it.
    CHECK(rms_at(p.out, 1.3, 1.5) > 0.5 * rms_at(p.out, 0.25, 0.45));
    // The key up: the closing hiss, then the voice ends by itself.
    p.off(key);
    p.render(static_cast<std::size_t>(0.2 * rate));
    CHECK(p.pool.active_voices() == 0);
}

TEST_CASE("speech world: a vowel said without voice sings at the note's pitch, voiced", "[speech][world][devoiced]")
{
    // Issue #432 (ADR 0454): "a", "i", then an "i" whispered (Japanese
    // devoices i and u: shi, su, tsu), a hiss with no pulses.
    const std::array<pun::test::Formants, 3> vowels{pun::test::vowel_a, pun::test::vowel_i, pun::test::vowel_i};
    const auto speech = pun::test::sung_speech(150.0, 0.0, 0.0, vowels, 1);
    const auto sing = [&](std::uint32_t syllable) {
        Pool p(zone_of(world_sound(speech)));
        REQUIRE(p.on(key, syllable) == KeySource::speech);
        REQUIRE(p.pool.info(0).speech_world);
        p.render(static_cast<std::size_t>(1.2 * rate));
        return p.out;
    };
    const Audio voiced = sing(1);
    const Audio whispered = sing(2);
    // On the note, steadily: a pitch, not a hiss.
    const auto c = cents_over(whispered, 0.25, 1.15);
    INFO("mean " << mean_of(c) << " sd " << spread_of(c));
    CHECK(std::abs(mean_of(c)) < 5.0);
    CHECK(spread_of(c) < 5.0);
    // About as loud as the voiced "i".
    const double level = rms_at(whispered, 0.3, 1.1) / rms_at(voiced, 0.3, 1.1);
    INFO("level " << 20.0 * std::log10(level) << " dB");
    CHECK(level > 0.5);
    CHECK(level < 2.0);
    // Still an "i": its second formant (2250 Hz) over the "a"'s (1250 Hz).
    const auto w = std::span<const float>(whispered).subspan(static_cast<std::size_t>(0.5 * rate), 4800);
    const double hz = osc_frequency(key);
    CHECK(pun::test::dft_magnitude(w, rate, 10.0 * hz) > 2.0 * pun::test::dft_magnitude(w, rate, 6.0 * hz));
}

TEST_CASE("speech world: a held vowel's level stays steady once it has arrived", "[speech][world][steady]")
{
    // Issue #433 (ADR 0454): a vowel that swells (from -10 dB to its loudest
    // over 40 % of it) and fades (to -5 dB), held 2 s: its level, from the
    // vowel's rise on, stays within 3 dB, instead of following the spoken
    // envelope stretched over the note.
    const auto plain = pun::test::sung_speech(150.0);
    std::vector<float> audio(plain->sample().channel(0), plain->sample().channel(0) + plain->sample().frames());
    const auto from = static_cast<double>(pun::test::sung_vowel_from);
    const auto length = static_cast<double>(pun::test::sung_vowel_to) - from;
    for (std::int64_t i = pun::test::sung_vowel_from; i < pun::test::sung_vowel_to; ++i) {
        const double along = (static_cast<double>(i) - from) / length;
        const double g = along < 0.4 ? 0.3 + 0.7 * along / 0.4 : 1.0 - 0.45 * (along - 0.4) / 0.6;
        audio[static_cast<std::size_t>(i)] = static_cast<float>(audio[static_cast<std::size_t>(i)] * g);
    }
    std::vector<SpeechSyllable> marks(plain->syllables().begin(), plain->syllables().end());
    const auto speech = SpeechAudio::make(Sample::make_mono(plain->sample().sample_rate(), audio), marks);
    Pool p(zone_of(world_sound(speech)));
    REQUIRE(p.on(key) == KeySource::speech);
    REQUIRE(p.pool.info(0).speech_world);
    p.render(static_cast<std::size_t>(2.1 * rate));
    std::vector<double> levels;
    for (double t = 0.2; t + 0.05 <= 2.05; t += 0.05) {
        levels.push_back(20.0 * std::log10(rms_at(p.out, t, t + 0.05)));
    }
    std::vector<double> sorted = levels;
    std::ranges::sort(sorted);
    const double middle = sorted[sorted.size() / 2];
    const auto [low, high] = std::ranges::minmax(levels);
    INFO("level " << low - middle << " to " << high - middle << " dB around the middle");
    CHECK(low > middle - 3.0);
    CHECK(high < middle + 3.0);
}

TEST_CASE("speech world: CORRECT OFF follows the voice's own intonation; 0 ms is flat on the note", "[speech][world]")
{
    // The voice falls from 2 semitones above its middle to 2 below.
    const auto speech = pun::test::sung_speech(150.0, 2.0, -2.0);
    for (const bool off : {false, true}) {
        CAPTURE(off);
        SamplerZone z = zone_of(world_sound(speech));
        z.speech_controls.correct_ms = off ? SpeechControls::max_correct_ms : 0.0;
        Pool p(z);
        REQUIRE(p.on(key) == KeySource::speech);
        p.render(static_cast<std::size_t>(1.2 * rate));
        const double early = cents_at(p.out, static_cast<std::size_t>(0.20 * rate));
        const double late = cents_at(p.out, static_cast<std::size_t>(0.85 * rate));
        INFO("early " << early << " late " << late);
        if (off) {
            CHECK(early - late > 200.0); // falling, as the voice does
        } else {
            CHECK(std::abs(early) < 8.0);
            CHECK(std::abs(late) < 8.0);
        }
    }
}

TEST_CASE("speech world: VIBRATO moves the note sung", "[speech][world]")
{
    for (const double vibrato : {0.0, 60.0}) {
        CAPTURE(vibrato);
        SamplerZone z = zone_of(world_sound(pun::test::sung_speech(150.0)));
        z.speech_controls.vibrato = vibrato;
        z.speech_controls.vib_delay_ms = 0.0;
        Pool p(z);
        REQUIRE(p.on(key) == KeySource::speech);
        p.render(static_cast<std::size_t>(1.4 * rate));
        std::vector<double> c;
        for (auto at = static_cast<std::size_t>(0.45 * rate); at + 2400 <= static_cast<std::size_t>(1.35 * rate);
             at += 480) {
            c.push_back(cents_at(p.out, at));
        }
        INFO("sd " << spread_of(c));
        if (vibrato > 0.0) {
            CHECK(spread_of(c) > 20.0);
        } else {
            CHECK(spread_of(c) < 5.0);
        }
    }
}

TEST_CASE("speech world: REV reads the syllable backwards, from its end into its vowel", "[speech][world][direction]")
{
    for (const bool rev : {false, true}) {
        CAPTURE(rev);
        SamplerZone z = zone_of(world_sound(pun::test::sung_speech(150.0)));
        z.direction = rev ? PlayDirection::reverse : PlayDirection::forward;
        Pool p(z);
        REQUIRE(p.on(key) == KeySource::speech);
        p.render(static_cast<std::size_t>(0.05 * rate));
        const VoiceInfo early = p.pool.info(0);
        p.render(static_cast<std::size_t>(0.4 * rate));
        const VoiceInfo later = p.pool.info(0);
        REQUIRE(later.speech_world);
        CHECK(later.speech_reversed == rev);
        if (rev) {
            CHECK(later.position < early.position);
            CHECK(early.position > static_cast<double>(pun::test::sung_vowel_to)); // in the closing hiss
        } else {
            CHECK(later.position > early.position);
        }
        CHECK(later.vowel_held); // stretched, either way
        CHECK(std::abs(mean_of(cents_over(p.out, 0.25, 0.45))) < 8.0);
    }
}

TEST_CASE("speech world: PHRASE LOOP says the text again for as long as the note is held", "[speech][world][phrase-loop]")
{
    const std::array<pun::test::Formants, 2> vowels{pun::test::vowel_a, pun::test::vowel_i};
    const auto speech = pun::test::sung_speech(150.0, 0.0, 0.0, vowels);
    const double phrase = static_cast<double>(speech->sample().frames()) / pun::test::speech_rate;
    Pool p(zone_of(world_sound(speech, SpeechWords::phrase_loop)));
    REQUIRE(p.on(key) == KeySource::speech);
    double lowest = 1.0e9;
    double last = -1.0;
    bool went_round = false;
    for (int i = 0; i < 30; ++i) {
        p.render(static_cast<std::size_t>(phrase * 3.0 / 30.0 * rate));
        const VoiceInfo v = p.pool.info(0);
        REQUIRE(v.speech_world);
        CHECK(v.speech_loops);
        went_round = went_round || v.position < last;
        last = v.position;
        lowest = std::min(lowest, v.position);
    }
    CHECK(went_round);
    CHECK(p.pool.active_voices() == 1);
    // Sung on every round: the vowels of the third as loud as the first's.
    const double first = rms_at(p.out, 0.15, 0.5);
    const double third = rms_at(p.out, 2.0 * phrase + 0.15, 2.0 * phrase + 0.5);
    INFO("first " << first << " third " << third);
    CHECK(third > 0.7 * first);
    // The key up releases it.
    p.off(key);
    p.render(4800);
    CHECK(p.pool.active_voices() == 0);
}

TEST_CASE("speech world: at most 32 WORLD voices; past them the oldest fades out, past the reserve TUNE",
          "[speech][world][voices]")
{
    Pool p(zone_of(world_sound(pun::test::sung_speech(150.0))), 64);
    for (int i = 0; i < 32; ++i) {
        REQUIRE(p.on(36 + i) == KeySource::speech);
        p.render(64);
    }
    CHECK(p.pool.world_sounding() == 32);
    CHECK(p.pool.world_steals() == 0);
    const std::int64_t first_start = p.pool.info(0).start_time;
    // The 33rd: the oldest WORLD voice fades out, the new note is WORLD.
    REQUIRE(p.on(80) == KeySource::speech);
    CHECK(p.pool.world_sounding() == 32);
    CHECK(p.pool.world_steals() == 1);
    p.render(static_cast<std::size_t>(0.01 * rate));
    CHECK(p.pool.active_voices() == 32);
    std::size_t world = 0;
    for (std::size_t s = 0; s < p.pool.voice_count(); ++s) {
        const VoiceInfo v = p.pool.info(s);
        if (v.stage != AmpEnvelope::Stage::idle) {
            CHECK(v.start_time != first_start); // the oldest has gone
            world += v.speech_world ? 1 : 0;
        }
    }
    CHECK(world == 32);
    // More than the reserve at once: those notes sing as TUNE.
    for (std::size_t i = 0; i < VoicePool::world_reserve + 1; ++i) {
        REQUIRE(p.on(20 + static_cast<int>(i)) == KeySource::speech);
    }
    CHECK(p.pool.world_fallbacks() == 1);
    CHECK(p.pool.world_sounding() == 32);
    p.render(static_cast<std::size_t>(0.01 * rate));
    CHECK(p.pool.active_voices() == 33);
    CHECK(p.pool.world_sounding() == 32);
}

TEST_CASE("speech world: a WORLD sound's renders are analysed off the audio thread, TUNE until then",
          "[speech][world][engine]")
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    engine.prepare(rate, 512);
    const auto speech = pun::test::sung_speech(150.0);
    auto snapshot = std::make_unique<ProjectSnapshot>();
    snapshot->zone = zone_of(world_sound(speech, SpeechWords::syllables, false));
    engine.publish(0, std::move(snapshot));
    CHECK(engine.world_waiting() == 1);
    CHECK(engine.track_zone(0)->speech->find_world(0) == nullptr);
    CHECK(engine.analyse_world_next());
    CHECK_FALSE(engine.analyse_world_next());
    CHECK(engine.world_waiting() == 0);
    const auto zone = engine.track_zone(0);
    REQUIRE(zone);
    REQUIRE(zone->speech->find_world(0) != nullptr);
    CHECK(zone->speech->find_world(0)->usable());

    // Another MODE drops it; WORLD again asks for it again.
    SpeechSettings s = zone->speech->settings();
    s.mode = SpeechMode::tune;
    const auto tune = SpeechSound::with_settings(zone->speech, s);
    CHECK(tune->renders()[0].world == nullptr);
    CHECK(tune->renders()[0].speech == speech);
    s.mode = SpeechMode::world;
    CHECK(SpeechSound::with_settings(tune, s)->unanalysed() == 1);
}

TEST_CASE("speech world: notes before the analysis sing as TUNE, after it as WORLD", "[speech][world]")
{
    const auto speech = pun::test::sung_speech(150.0);
    Pool before(zone_of(world_sound(speech, SpeechWords::syllables, false)));
    REQUIRE(before.on(key) == KeySource::speech);
    CHECK_FALSE(before.pool.info(0).speech_world);
    before.render(4800);
    CHECK(pun::test::peak(before.out) > 0.01);
    Pool after(zone_of(world_sound(speech)));
    REQUIRE(after.on(key) == KeySource::speech);
    CHECK(after.pool.info(0).speech_world);
}

TEST_CASE("speech world: WORLD voices don't allocate or lock on the audio thread",
          "[speech][world][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        const std::array<pun::test::Formants, 2> vowels{pun::test::vowel_a, pun::test::vowel_i};
        const auto speech = pun::test::sung_speech(150.0, 2.0, -2.0, vowels);
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 12; ++round) {
            if (round % 4 == 0) { // WORDS, REV, BLEND and VIBRATO moved while notes sound
                auto snapshot = std::make_unique<ProjectSnapshot>();
                snapshot->zone = zone_of(world_sound(speech, round == 4 ? SpeechWords::phrase_loop : SpeechWords::syllables));
                snapshot->zone.amp = AmpEnvelopeSettings{};
                snapshot->zone.speech_controls.correct_ms = 40.0;
                snapshot->zone.speech_controls.vibrato = 30.0;
                snapshot->zone.speech_controls.bright = 0.5;
                snapshot->zone.speech_controls.blend = round == 8 ? 0.4 : 0.0;
                snapshot->zone.direction = round == 8 ? PlayDirection::reverse : PlayDirection::forward;
                engine.publish(0, std::move(snapshot));
            }
            for (int n = 0; n < 6; ++n) { // a chord of six WORLD voices
                REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(45 + n * 4 + round), 0.8f)));
            }
            for (int i = 0; i < 40; ++i) { // ~0.4 s: through the stretched vowel
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                loudest = std::max(loudest, pun::test::peak(left));
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
            for (int n = 0; n < 6; ++n) {
                REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(45 + n * 4 + round))));
            }
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
