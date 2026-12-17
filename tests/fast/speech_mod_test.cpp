// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH: WORDS and DIRECTION as modulation targets (issue #423, ADR 0434
// decisions 5-6). WORDS is stepped (the position's third: SYLLABLES, PHRASE,
// PHRASE LOOP), DIRECTION a toggle (the upper half REV); the setting sits in
// the middle of its part and a modulator offsets it; both are taken at each
// note on, so a sounding note keeps what it started with.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
using Audio = std::vector<float>;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechWords words, PlayDirection direction)
{
    SamplerZone z;
    SpeechSettings s = pun::test::speech_settings("x", words);
    s.mode = SpeechMode::tune;
    z.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    z.speech_controls.correct_ms = SpeechControls::max_correct_ms;
    z.amp = pun::test::instant_envelope();
    z.direction = direction;
    return z;
}

// The pool alone, its modulation one frame set by hand (as the engine sets it).
struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    ZoneModFrame frame;
    std::int64_t now = 0;

    explicit Pool(SamplerZone z) : zone(std::move(z))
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
        pool.set_direction(0, zone.direction);
    }
    void modulate(float words, float direction)
    {
        frame.speech_words = words;
        frame.speech_direction = direction;
        pool.set_modulation(0, &frame, 1, now, 32, false);
    }
    // A note on `note`; the voice it started.
    VoiceInfo on(int note)
    {
        REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, now,
                             SpeechNote{0, 1}) == KeySource::speech);
        return newest();
    }
    void off(int note) { pool.note_off(0, static_cast<std::uint8_t>(note), now); }
    VoiceInfo newest() const
    {
        VoiceInfo best;
        for (std::size_t i = 0; i < pool.voice_count(); ++i) {
            const VoiceInfo v = pool.info(i);
            if (v.stage != AmpEnvelope::Stage::idle && v.source == KeySource::speech &&
                (best.stage == AmpEnvelope::Stage::idle || v.start_time >= best.start_time)) {
                best = v;
            }
        }
        return best;
    }
    void render(std::size_t frames)
    {
        Audio left(64);
        Audio right(64);
        for (std::size_t done = 0; done < frames; done += 64) {
            pool.render(left.data(), right.data(), 64, now);
            now += 64;
        }
    }
};

enum class Said { syllables, phrase, loop };
Said said(const VoiceInfo& v)
{
    return v.syllable >= 0 ? Said::syllables : v.speech_loops ? Said::loop : Said::phrase;
}

} // namespace

TEST_CASE("speech mod: WORDS and DIRECTION positions, thirds and halves round the setting", "[speech][modulation]")
{
    // The setting in the middle of its part; an offset of 0 gives it back.
    CHECK(speech_words_unit(0) == 1.0f / 6.0f);
    CHECK(speech_words_unit(1) == 0.5f);
    CHECK(speech_words_unit(2) == 5.0f / 6.0f);
    for (int w = 0; w < 3; ++w) {
        CHECK(speech_words_of_unit(speech_words_unit(w)) == w);
        CHECK(speech_words_moved(w, 0.0f) == w);
    }
    CHECK(speech_words_of_unit(0.0f) == 0);
    CHECK(speech_words_of_unit(0.33f) == 0);
    CHECK(speech_words_of_unit(0.34f) == 1);
    CHECK(speech_words_of_unit(0.66f) == 1);
    CHECK(speech_words_of_unit(0.67f) == 2);
    CHECK(speech_words_of_unit(1.0f) == 2);
    // From SYLLABLES (1/6): +0.2 is PHRASE, +0.6 PHRASE LOOP, -1 stays (clamped).
    CHECK(speech_words_moved(0, 0.2f) == 1);
    CHECK(speech_words_moved(0, 0.6f) == 2);
    CHECK(speech_words_moved(0, -1.0f) == 0);
    CHECK(speech_words_moved(2, -0.2f) == 1);
    CHECK(speech_words_moved(2, -0.6f) == 0);
    // DIRECTION: FWD 1/4, REV 3/4; +/-0.25 flips it.
    CHECK_FALSE(speech_reverse_moved(false, 0.2f));
    CHECK(speech_reverse_moved(false, 0.25f));
    CHECK(speech_reverse_moved(true, -0.2f));
    CHECK_FALSE(speech_reverse_moved(true, -0.3f));
    CHECK(speech_reverse_moved(true, 1.0f));
    CHECK_FALSE(speech_reverse_moved(false, -1.0f));
    // The registry: slot A, 0..1 linear.
    CHECK(sound_address(0, SoundParam::speech_words).slot == sound_slot_a);
    CHECK(sound_address(0, SoundParam::speech_direction).slot == sound_slot_a);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::speech_words), 0.5f) == 0.5f);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::speech_direction), 0.75f) == 0.75f);
    CHECK(ModParamIndex(4).valid(sound_address(3, SoundParam::speech_direction)));
}

TEST_CASE("speech mod: a note on takes the modulated WORDS and DIRECTION; a sounding note keeps its own",
          "[speech][modulation]")
{
    const auto tones = pun::test::tone_speech(3);
    Pool p(zone_of(tones, SpeechWords::syllables, PlayDirection::forward));
    // Unmodulated: the setting.
    VoiceInfo v = p.on(60);
    CHECK(said(v) == Said::syllables);
    CHECK_FALSE(v.speech_reversed);
    p.render(2400);
    // The offsets move the next note: PHRASE LOOP, REV.
    p.modulate(0.6f, 0.4f);
    v = p.on(62);
    CHECK(said(v) == Said::loop);
    CHECK(v.speech_reversed);
    p.render(2400);
    // PHRASE, FWD (the DIRECTION offset not far enough).
    p.modulate(0.3f, 0.2f);
    v = p.on(64);
    CHECK(said(v) == Said::phrase);
    CHECK_FALSE(v.speech_reversed);
    // The first two notes, still sounding, keep what they took.
    p.render(2400);
    p.modulate(0.0f, 0.0f);
    p.render(2400);
    int checked = 0;
    for (std::size_t i = 0; i < p.pool.voice_count(); ++i) {
        const VoiceInfo x = p.pool.info(i);
        if (x.stage == AmpEnvelope::Stage::idle || x.source != KeySource::speech) {
            continue;
        }
        CAPTURE(static_cast<int>(x.note));
        if (x.note == 60) {
            CHECK(said(x) == Said::syllables);
            CHECK_FALSE(x.speech_reversed);
        } else if (x.note == 62) {
            CHECK(said(x) == Said::loop);
            CHECK(x.speech_reversed);
        } else {
            CHECK(said(x) == Said::phrase);
        }
        ++checked;
    }
    CHECK(checked == 3);
    // Back to the setting at the next note on.
    CHECK(said(p.on(65)) == Said::syllables);
    // A REV setting moved down past the middle: FWD; P-P reads FWD, and +0.25 is REV.
    Pool r(zone_of(tones, SpeechWords::phrase, PlayDirection::reverse));
    CHECK(r.on(60).speech_reversed);
    r.modulate(0.0f, -0.3f);
    CHECK_FALSE(r.on(62).speech_reversed);
    Pool pp(zone_of(tones, SpeechWords::phrase, PlayDirection::ping_pong));
    CHECK_FALSE(pp.on(60).speech_reversed);
    pp.modulate(0.0f, 0.25f);
    CHECK(pp.on(62).speech_reversed);
}

namespace {

struct Rig {
    std::unique_ptr<Engine> engine;
    Audio left = Audio(256);
    Audio right = Audio(256);

    explicit Rig(SamplerZone zone, ViolationHandler handler = nullptr, void* context = nullptr)
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.violation_handler = handler;
        config.violation_context = context;
        engine = std::make_unique<Engine>(config);
        engine->prepare(rate, 256);
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = std::move(zone);
        engine->publish(0, std::move(snapshot));
        run(4);
    }
    void run(int blocks)
    {
        for (int i = 0; i < blocks; ++i) {
            float* outputs[2] = {left.data(), right.data()};
            engine->render(outputs, 2, 256);
            Event e{};
            while (engine->pop_event(e)) {
            }
        }
    }
    // The published readout of the assignment on `target`.
    std::optional<ModAssignmentReadout> readout(const ModAddress& target) const
    {
        for (const ModAssignmentReadout& r : engine->mod_readout().list()) {
            if (r.target == target) {
                return r;
            }
        }
        return std::nullopt;
    }
    // The voice of the last note on `note`.
    std::optional<VoiceInfo> voice(int note) const
    {
        std::optional<VoiceInfo> best;
        const VoicePool& pool = engine->voices();
        for (std::size_t i = 0; i < pool.voice_count(); ++i) {
            const VoiceInfo v = pool.info(i);
            if (v.stage != AmpEnvelope::Stage::idle && v.source == KeySource::speech && v.note == note &&
                (!best || v.start_time >= best->start_time)) {
                best = v;
            }
        }
        return best;
    }
};

ModulatorSettings saw_lfo(float hz)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::saw);
    s.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    s.values[at(LfoSetting::free_hz)] = hz;
    return s;
}

} // namespace

TEST_CASE("speech mod: an LFO on WORDS steps the note ons through SYLLABLES, PHRASE and PHRASE LOOP across its cycle",
          "[speech][modulation]")
{
    // PHRASE (1/2) and a rising SAW over -1/2..+1/2: the position is the
    // LFO's value, so a cycle goes SYLLABLES, PHRASE, PHRASE LOOP, and again.
    Rig rig(zone_of(pun::test::tone_speech(3), SpeechWords::phrase, PlayDirection::forward));
    REQUIRE(rig.engine->set_modulator(0, saw_lfo(1.0f)) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = sound_address(0, SoundParam::speech_words);
    a.from = -0.5f;
    a.to = 0.5f;
    REQUIRE(rig.engine->assign_modulation(a) == ModResult::ok);
    rig.run(2);
    // 24 notes over 2 s (two cycles), one every 1/12 s (about 16 blocks).
    std::vector<Said> modes;
    for (int n = 0; n < 24; ++n) {
        const int note = 48 + n;
        REQUIRE(rig.engine->push_command(Command::make_note_on(static_cast<std::uint8_t>(note), 0.8f)));
        rig.run(1);
        const auto v = rig.voice(note);
        REQUIRE(v.has_value());
        modes.push_back(said(*v));
        rig.run(14);
        REQUIRE(rig.engine->push_command(Command::make_note_off(static_cast<std::uint8_t>(note))));
        rig.run(1);
    }
    // Every mode is reached, each cycle in order, and the change comes at
    // most twice per mode per cycle (the wrap back to SYLLABLES).
    std::array<int, 3> count{};
    int changes = 0;
    for (std::size_t i = 0; i < modes.size(); ++i) {
        ++count[static_cast<std::size_t>(modes[i])];
        if (i > 0 && modes[i] != modes[i - 1]) {
            ++changes;
            const bool up = static_cast<int>(modes[i]) == static_cast<int>(modes[i - 1]) + 1;
            const bool wrap = modes[i] == Said::syllables && modes[i - 1] == Said::loop;
            CHECK((up || wrap));
        }
    }
    CHECK(count[0] >= 6);
    CHECK(count[1] >= 6);
    CHECK(count[2] >= 6);
    CHECK(changes >= 5);
    CHECK(changes <= 6);
}

TEST_CASE("speech mod: DIRECTION toggled by a modulator gives REV notes; a held note doesn't turn", "[speech][modulation]")
{
    Rig rig(zone_of(pun::test::tone_speech(3), SpeechWords::phrase_loop, PlayDirection::forward));
    ModulatorSettings macro = default_modulator_settings(ModType::macro);
    macro.values[at(MacroSetting::value)] = 0.0f;
    macro.values[at(MacroSetting::smoothing_ms)] = 0.0f;
    REQUIRE(rig.engine->set_modulator(0, macro) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = sound_address(0, SoundParam::speech_direction);
    a.from = 0.0f;
    a.to = 0.5f; // FWD (1/4) to 3/4: REV from the MACRO's half
    REQUIRE(rig.engine->assign_modulation(a) == ModResult::ok);
    rig.run(2);
    REQUIRE(rig.engine->push_command(Command::make_note_on(60, 0.8f)));
    rig.run(2);
    REQUIRE(rig.voice(60).has_value());
    CHECK_FALSE(rig.voice(60)->speech_reversed);
    // The MACRO up: the next note is REV; the held one stays FWD.
    macro.values[at(MacroSetting::value)] = 1.0f;
    REQUIRE(rig.engine->set_modulator(0, macro) == ModResult::ok);
    rig.run(4);
    REQUIRE(rig.engine->push_command(Command::make_note_on(64, 0.8f)));
    rig.run(4);
    REQUIRE(rig.voice(64).has_value());
    CHECK(rig.voice(64)->speech_reversed);
    REQUIRE(rig.voice(60).has_value());
    CHECK_FALSE(rig.voice(60)->speech_reversed);
    // Down again: the next is FWD, the REV one held stays REV.
    macro.values[at(MacroSetting::value)] = 0.0f;
    REQUIRE(rig.engine->set_modulator(0, macro) == ModResult::ok);
    rig.run(4);
    REQUIRE(rig.engine->push_command(Command::make_note_on(67, 0.8f)));
    rig.run(4);
    CHECK_FALSE(rig.voice(67)->speech_reversed);
    CHECK(rig.voice(64)->speech_reversed);
    // The readout's base: FWD sits at 1/4.
    rig.run(20);
    const auto r = rig.readout(sound_address(0, SoundParam::speech_direction));
    REQUIRE(r.has_value());
    CHECK(r->active);
    CHECK(r->base == 0.25f);
}

TEST_CASE("speech mod: on a sample sound WORDS and DIRECTION are no parameter; its direction is its own",
          "[speech][modulation]")
{
    SamplerZone z;
    z.sample = pun::test::sine_sample(440.0, rate, 1.0);
    z.amp = pun::test::instant_envelope();
    Rig rig(std::move(z));
    ModulatorSettings macro = default_modulator_settings(ModType::macro);
    macro.values[at(MacroSetting::value)] = 1.0f;
    macro.values[at(MacroSetting::smoothing_ms)] = 0.0f;
    REQUIRE(rig.engine->set_modulator(0, macro) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = sound_address(0, SoundParam::speech_direction);
    a.from = 0.0f;
    a.to = 1.0f;
    REQUIRE(rig.engine->assign_modulation(a) == ModResult::ok); // kept, does nothing
    rig.run(20);
    const auto r = rig.readout(sound_address(0, SoundParam::speech_direction));
    REQUIRE(r.has_value());
    CHECK_FALSE(r->active); // not a parameter of a sample sound
    REQUIRE(rig.engine->push_command(Command::make_note_on(60, 0.8f)));
    rig.run(4);
    const VoicePool& pool = rig.engine->voices();
    bool found = false;
    for (std::size_t i = 0; i < pool.voice_count(); ++i) {
        const VoiceInfo v = pool.info(i);
        if (v.stage != AmpEnvelope::Stage::idle) {
            found = true;
            CHECK(v.rate > 0.0); // forward, as set
        }
    }
    CHECK(found);
}

TEST_CASE("speech mod: modulated WORDS and DIRECTION don't allocate or lock on the audio thread",
          "[speech][modulation][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        Rig rig(zone_of(pun::test::sung_speech(118.0, 2.0, -2.0), SpeechWords::syllables, PlayDirection::forward),
                &pun::test::ViolationLog::record, &log);
        REQUIRE(rig.engine->set_modulator(0, saw_lfo(3.0f)) == ModResult::ok);
        REQUIRE(rig.engine->set_modulator(1, saw_lfo(1.3f)) == ModResult::ok);
        for (const auto& [m, p] : {std::pair{0, SoundParam::speech_words}, std::pair{1, SoundParam::speech_direction}}) {
            ModAssignment a;
            a.modulator = static_cast<std::uint8_t>(m);
            a.target = sound_address(0, p);
            a.from = -0.5f;
            a.to = 0.5f;
            REQUIRE(rig.engine->assign_modulation(a) == ModResult::ok);
        }
        double loudest = 0.0;
        bool reversed = false;
        bool forward = false;
        for (int round = 0; round < 12; ++round) {
            const auto key = static_cast<std::uint8_t>(45 + round * 2);
            REQUIRE(rig.engine->push_command(Command::make_note_on(key, 0.8f)));
            for (int i = 0; i < 20; ++i) {
                rig.run(1);
                loudest = std::max(loudest, pun::test::peak(rig.left));
            }
            if (const auto v = rig.voice(key)) {
                (v->speech_reversed ? reversed : forward) = true;
            }
            REQUIRE(rig.engine->push_command(Command::make_note_off(key)));
            rig.run(6);
        }
        CHECK(loudest > 0.05);
        CHECK(reversed);
        CHECK(forward);
        CHECK(log.total() == 0);
    }
}
