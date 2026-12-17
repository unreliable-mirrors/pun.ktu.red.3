// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Closing consonants end with the note (issue #415, ADR 0433 decision 5): in
// TUNE a clip note, whose length is known, starts its syllable's closing
// consonants before its end, so that they finish with it, and spreads its
// vowel's movement up to them. Live notes, ROBOT and PHRASE as before; REV's
// closing part is the reversed syllable's; a short note keeps 50 ms of vowel;
// the same every time; the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/speech_voice.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr int key = 57; // A3
constexpr std::size_t beat = 24000;      // frames at 120 BPM
constexpr std::size_t tick_frames = 25; // 960 ticks a beat
using Audio = std::vector<float>;

constexpr std::size_t ms(double m)
{
    return static_cast<std::size_t>(m * 48.0);
}

std::shared_ptr<const SpeechAudio> said(const char* text, const char* voice = "classic/silver")
{
    const auto r = pun::speech::render({voice, "en-us", 175, text});
    REQUIRE(r.ok());
    return r.speech;
}

SamplerZone zone_of(const std::shared_ptr<const SpeechAudio>& speech, SpeechMode mode = SpeechMode::tune,
                    bool reverse = false)
{
    SamplerZone zone;
    SpeechSettings s = pun::test::speech_settings("x");
    s.mode = mode;
    zone.speech = SpeechSound::make(s, {{"x", speech}});
    zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    zone.speech_controls.correct_ms = 0.0;
    zone.direction = reverse ? PlayDirection::reverse : PlayDirection::forward;
    return zone;
}

// One syllable in a VoicePool: `frames` of it, the key up at `up`, its
// length known to be `known` frames (0: a live note).
Audio played(const SamplerZone& zone, std::uint32_t syllable, std::size_t frames, std::size_t up, double known)
{
    VoicePool pool{4, 4, 1};
    pool.prepare(rate);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    pool.set_speech(zone);
    pool.set_direction(0, zone.direction);
    pool.note_length(known);
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, syllable}) == KeySource::speech);
    pool.note_length(0.0);
    Audio out(frames, 0.0f);
    Audio right(64);
    for (std::size_t at = 0; at < frames; at += 64) {
        if (at == up) {
            pool.note_off(static_cast<std::uint8_t>(key), static_cast<std::int64_t>(at));
        }
        pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(std::min<std::size_t>(64, frames - at)),
                    static_cast<std::int64_t>(at));
    }
    return out;
}

// The last frame from `from` on louder than -50 dB under the peak; `from`: none.
std::size_t last_sound(const Audio& v, std::size_t from = 0)
{
    const double floor = pun::test::peak(v) * 0.00316;
    std::size_t last = from;
    for (std::size_t i = from; i < v.size(); ++i) {
        if (std::abs(static_cast<double>(v[i])) > floor) {
            last = i;
        }
    }
    return last;
}

// The magnitudes of the note's harmonics up to 4.5 kHz over 40 ms from `at`, in dB.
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

// A note of `length` frames sung by the reader itself, as VoicePool's TUNE
// does, without its close: the frame its moving vowel arrives (goes round
// its late hold for the first time), and when end_with() would close it.
struct Arrival {
    double close_at = -1.0;
    double at = -1.0;
};
Arrival arrival(const SpeechAudio& speech, double length)
{
    static const SincTable table;
    const SincResampler r(table);
    const double step = speech.sample().sample_rate() / rate;
    SpeechReader reader;
    REQUIRE(reader.start(speech, SpeechWords::syllables, 0, rate));
    Arrival a;
    a.close_at = reader.end_with(length, step, rate);
    SpeechGrains g;
    double was = -1.0;
    for (std::int64_t i = 0; i < 96000 && !reader.done(); ++i) {
        if (i % SpeechGrains::control_frames == 0) {
            reader.sing(g, key, 1.0, 1.0, rate);
            g.blend(0.0, rate);
        }
        (void)reader.next_tuned(r, g, step);
        if (reader.position() < was) {
            a.at = static_cast<double>(i);
            break;
        }
        was = reader.position();
    }
    return a;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipNote note(ClipTick start, ClipTick length, std::uint8_t pitch = key)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

struct Run {
    Audio out;
    std::size_t start = 0; // the transport's start
};

// A clip of 4 beats launched at once and the transport started, rendered
// from then for `frames`.
Run clip_render(const SamplerZone& zone, const std::vector<ClipNote>& notes, std::size_t frames)
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = zone;
    engine.publish(0, std::move(s));
    ClipContents clip;
    clip.beats = 8;
    clip.text = "x";
    clip.notes = notes;
    const ClipId id = engine.clip_store().create(clip);
    Run run;
    std::int64_t played_at = -1;
    const auto go = [&](std::size_t n) {
        Audio right(128);
        for (std::size_t done = 0; done < n; done += 128) {
            const std::size_t at = run.out.size();
            run.out.resize(at + 128, 0.0f);
            float* outputs[2] = {run.out.data() + at, right.data()};
            engine.render(outputs, 2, 128);
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::transport && e.payload.transport.playing && played_at < 0) {
                    played_at = e.sample_time;
                }
            }
        }
    };
    go(beat);
    REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    while (played_at < 0) {
        go(128);
    }
    run.start = static_cast<std::size_t>(played_at);
    go(run.start + frames - run.out.size());
    run.out.resize(run.start + frames);
    return run;
}

} // namespace

TEST_CASE("speech closing: a clip note's closing consonants end with the note", "[speech][tune][clips]")
{
    for (const char* voice : {"classic/silver", "classic/flint"}) {
        for (const char* text : {"cat", "light"}) {
            CAPTURE(voice, text);
            const auto speech = said(text, voice);
            // A 1 s note at beat 1.
            const Run run = clip_render(zone_of(speech), {note(960, 1920)}, 4 * beat);
            const std::size_t on = run.start + beat;
            const std::size_t off = on + 2 * beat;
            const std::size_t end = last_sound(run.out, on);
            const auto after = static_cast<double>(end) - static_cast<double>(off);
            CAPTURE(after / 48.0);
            CHECK(end <= off + ms(10));
            CHECK(end + ms(25) >= off);
            // The consonant is heard before the end: the last 30 ms aren't silent.
            CHECK(pun::test::rms(std::span<const float>(run.out).subspan(off - ms(30), ms(30))) > 1.0e-4);
        }
    }
}

TEST_CASE("speech closing: live notes, ROBOT and PHRASE say them after the key up, as before", "[speech][tune][clips]")
{
    const auto speech = said("cat");
    const std::size_t up = 48000;
    // Live: the consonants after the key up.
    const Audio live = played(zone_of(speech), 0, 96000, up, 0.0);
    const auto live_after = static_cast<double>(last_sound(live)) - static_cast<double>(up);
    CAPTURE(live_after / 48.0);
    CHECK(last_sound(live) > up + ms(30));
    // Known: ended with the note.
    const Audio known = played(zone_of(speech), 0, 96000, up, static_cast<double>(up));
    CHECK(last_sound(known) <= up + ms(10));
    // ROBOT: known or not, the same.
    const SamplerZone robot = zone_of(speech, SpeechMode::robot);
    const Audio robot_live = played(robot, 0, 96000, up, 0.0);
    CHECK((played(robot, 0, 96000, up, static_cast<double>(up)) == robot_live));
    CHECK(last_sound(robot_live) > up + ms(30));
    // PHRASE: the same.
    SamplerZone phrase = zone_of(speech);
    SpeechSettings s = pun::test::speech_settings("x");
    s.words = SpeechWords::phrase;
    phrase.speech = SpeechSound::make(s, {{"x", speech}});
    CHECK((played(phrase, 0, 96000, 12000, 12000.0) == played(phrase, 0, 96000, 12000, 0.0)));
}

TEST_CASE("speech closing: the vowel moves over the note, up to the consonants", "[speech][tune][clips]")
{
    for (const char* voice : {"classic/silver", "classic/flint"}) {
        CAPTURE(voice);
        const auto speech = said("light", voice);
        REQUIRE(speech->move(0).on());
        const std::size_t up = 72000; // 1.5 s
        const Audio known = played(zone_of(speech), 0, 96000, up, static_cast<double>(up));
        const Audio live = played(zone_of(speech), 0, 96000, up, 0.0);
        // Where the vowel comes to rest: a long live note's at 1.3 s.
        const std::vector<double> rest = shape(live, ms(1300));
        if (std::string_view(voice) == "classic/silver") {
            // Live notes arrive at 0.8 s and go round; the known one still
            // moves from 0.9 to 1.3 s (Flint's vowel moves at most 6 times as
            // slowly as it is said: it has arrived either way).
            const double moving = apart_db(shape(known, ms(900)), shape(known, ms(1300)));
            const double resting = apart_db(shape(live, ms(900)), rest);
            CAPTURE(moving, resting);
            CHECK(moving > resting + 2.0);
        }
        // The way ends where the consonants begin (within what the most and
        // least stretch allow): notes of 0.6, 1 and 1.5 s.
        const double step = speech->sample().sample_rate() / rate;
        const SpeechMove& m = speech->move(0);
        const double to_move = (m.from - static_cast<double>(speech->syllables()[0].start)) / step;
        const double way = (m.hold.end - m.from) / step;
        for (const double length : {28800.0, 48000.0, 72000.0}) {
            CAPTURE(length);
            const Arrival a = arrival(*speech, length);
            const double wanted = std::clamp(a.close_at - to_move, way, way * SpeechReader::most_stretch) + to_move;
            CAPTURE(a.close_at, a.at, wanted, to_move, way);
            CHECK(std::abs(a.at - wanted) < 0.005 * rate);
            CHECK(a.close_at < length);
        }
    }
}

TEST_CASE("speech closing: a short note keeps 50 ms of vowel, its consonants their length", "[speech][tune][clips]")
{
    const auto speech = said("cat");
    SpeechReader r;
    REQUIRE(r.start(*speech, SpeechWords::syllables, 0, rate));
    const double step = speech->sample().sample_rate() / rate;
    const SpeechSyllable& s = speech->syllables()[0];
    const double onset = static_cast<double>(s.vowel_start - s.start) / step;
    const double closing = static_cast<double>(s.end - s.vowel_end) / step + rate * 0.010;
    // Too short for 50 ms of vowel and the consonants: the close at 50 ms of
    // vowel, the consonants running on past the note's end.
    const double short_note = onset + 0.030 * rate;
    SpeechReader shorter = r;
    CHECK(std::abs(shorter.end_with(short_note, step, rate) - (onset + 0.050 * rate)) < 1.0);
    // Long enough: the close the consonants' length before the end.
    SpeechReader longer = r;
    CHECK(std::abs(longer.end_with(48000.0, step, rate) - (48000.0 - closing)) < 1.5);
    // Rendered: a note of the onset and 100 ms ends with its consonant,
    // a little after; the vowel is heard 50 ms at least.
    const auto up = static_cast<std::size_t>(std::llround((onset + 0.1 * rate) / 64.0)) * 64;
    const Audio known = played(zone_of(speech), 0, 48000, up, static_cast<double>(up));
    const auto spill = static_cast<double>(last_sound(known)) - static_cast<double>(up);
    CAPTURE(spill / 48.0, closing / 48.0);
    CHECK(last_sound(known) <= up + static_cast<std::size_t>(closing));
    CHECK(pun::test::rms(std::span<const float>(known).subspan(static_cast<std::size_t>(onset) + ms(10), ms(40))) > 1.0e-3);
}

TEST_CASE("speech closing: REV ends the reversed syllable's trailing part with the note", "[speech][tune][clips]")
{
    const auto speech = said("light");
    const std::size_t up = 48000;
    const Audio known = played(zone_of(speech, SpeechMode::tune, true), 0, 96000, up, static_cast<double>(up));
    const Audio live = played(zone_of(speech, SpeechMode::tune, true), 0, 96000, up, 0.0);
    const auto after = static_cast<double>(last_sound(known)) - static_cast<double>(up);
    CAPTURE(after / 48.0);
    CHECK(last_sound(known) <= up + ms(10));
    CHECK(last_sound(known) + ms(25) >= up);
    CHECK(last_sound(live) > up + ms(30));
}

TEST_CASE("speech closing: the same every time", "[speech][tune][clips]")
{
    const auto speech = said("cat");
    const std::vector<ClipNote> notes{note(0, 960), note(1920, 480, 60), note(2880, 300, 55)};
    const Run a = clip_render(zone_of(speech), notes, 4 * beat);
    CHECK(pun::test::peak(a.out) > 0.05);
    CHECK((clip_render(zone_of(speech), notes, 4 * beat).out == a.out));
}

TEST_CASE("speech closing: doesn't allocate or lock on the audio thread", "[speech][tune][clips][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        const auto speech = said("cat light");
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(speech);
        snapshot->zone.speech_controls.early = 1.0;
        snapshot->zone.b = sound_of(zone_of(speech, SpeechMode::tune, true), SoundSlot::a);
        engine.publish(0, std::move(snapshot));
        ClipContents clip;
        clip.beats = 4;
        clip.text = "x";
        clip.notes = {note(0, 960), note(960, 240, 60), note(1440, 1200, 55), note(2880, 60), note(3000, 900, 62)};
        const ClipId id = engine.clip_store().create(clip);
        REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int i = 0; i < 400; ++i) {
            float* outputs[2] = {left.data(), right.data()};
            engine.render(outputs, 2, 512);
            loudest = std::max(loudest, pun::test::peak(left));
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
