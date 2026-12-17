// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE TUNE: EARLY (issue #416, ADR 0433 decision 6): a clip note's
// syllable starts EARLY x its onset consonant before the note, so the vowel
// lands on it. Sung by the synthetic voice of support/test_speech.hpp (a hiss,
// then the vowel from 115 ms). Each note is found in a render by taking away
// the render without it (the voices add up), then where its copy in a render
// without EARLY lines up with it. A live note, ROBOT: as before. A note of
// the same pitch still sounding keeps its end (the lead is the gap); another
// pitch sounds on under the early one, from halfway between the two notes'
// starts. The first note of a loop pass leads across the loop; the
// transport's first note can't. The same every time; the audio-thread guard.
// The notes are long enough that their closing consonants, which end with
// them (issue #415), come after the vowel compared.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/speech_voice.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <vector>

using namespace pun::engine;
using pun::test::speech_settings;
using pun::test::sung_speech;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t beat = 24000;      // frames at 120 BPM
constexpr std::int64_t tick_frames = 25; // 960 ticks a beat
using Audio = std::vector<float>;

constexpr std::size_t ms(double m)
{
    return static_cast<std::size_t>(m * 48.0);
}

SamplerZone zone_of(double early, SpeechMode mode = SpeechMode::tune, double breath = 0.0)
{
    SamplerZone z;
    SpeechSettings s = speech_settings("x");
    s.mode = mode;
    z.speech = SpeechSound::make(s, {{"x", sung_speech(118.0)}});
    z.speech_controls.early = early;
    z.speech_controls.breath = breath;
    z.amp = pun::test::instant_envelope();
    return z;
}

// The syllable's onset as the engine reads it: frames from its start to its
// first voiced point, at the engine's rate.
std::int64_t onset_frames()
{
    const auto speech = sung_speech(118.0);
    SpeechReader r;
    REQUIRE(r.start(*speech, SpeechWords::syllables, 0, rate));
    return std::llround(r.unvoiced_lead() * rate / speech->sample().sample_rate());
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipNote note(ClipTick start, ClipTick length, std::uint8_t pitch = 52)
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

// A clip of `beats` launched at once and the transport started, rendered
// from then for `frames`. `relaunch_at` (frames from the start, > 0): the
// clip launched again there, on the next bar.
Run render(const SamplerZone& zone, const std::vector<ClipNote>& notes, std::size_t frames, std::uint32_t beats = 4,
           std::size_t relaunch_at = 0)
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = zone;
    engine.publish(0, std::move(s));
    ClipContents clip;
    clip.beats = beats;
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
    if (relaunch_at > 0) {
        go(run.start + relaunch_at - run.out.size());
        REQUIRE(engine.launch_clip(0, id, LaunchQuantize::bar));
    }
    go(run.start + frames - run.out.size());
    run.out.resize(run.start + frames);
    return run;
}

Audio minus(const Audio& a, const Audio& b)
{
    REQUIRE(a.size() == b.size());
    Audio d(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        d[i] = a[i] - b[i];
    }
    return d;
}

// How many frames earlier `early` says what `plain` says round `at` (its
// window [at, at + 100 ms) lined up best), searched over 0-250 ms.
std::int64_t lead_of(const Audio& early, const Audio& plain, std::size_t at)
{
    double best = std::numeric_limits<double>::max();
    std::int64_t lead = -1;
    for (std::size_t s = 0; s <= ms(250) && s <= at; ++s) {
        double sum = 0.0;
        for (std::size_t i = at; i < at + ms(100); ++i) {
            const double d = static_cast<double>(early[i - s]) - plain[i];
            sum += d * d;
            if (sum >= best) {
                break;
            }
        }
        if (sum < best) {
            best = sum;
            lead = static_cast<std::int64_t>(s);
        }
    }
    // It lines up: nearly nothing left of it.
    double energy = 0.0;
    for (std::size_t i = at; i < at + ms(100); ++i) {
        energy += static_cast<double>(plain[i]) * plain[i];
    }
    CHECK(energy > 0.0);
    CHECK(best < energy * 1e-6);
    return lead;
}

bool silent(std::span<const float> v)
{
    return std::all_of(v.begin(), v.end(), [](float x) { return x == 0.0f; });
}

std::span<const float> part(const Audio& v, std::size_t from, std::size_t to)
{
    return std::span(v).subspan(from, to - from);
}

} // namespace

TEST_CASE("speech early: a clip note's vowel lands on the note, its consonant before; half at 50 %",
          "[speech][tune][early][engine][clips]")
{
    const std::int64_t v = onset_frames();
    REQUIRE(v > static_cast<std::int64_t>(ms(100)));
    REQUIRE(v < static_cast<std::int64_t>(ms(200)));
    const std::vector<ClipNote> notes{note(960, 720)}; // beat 1
    const Run plain = render(zone_of(0.0), notes, 3 * beat);
    const Run full = render(zone_of(1.0), notes, 3 * beat);
    const Run half = render(zone_of(0.5), notes, 3 * beat);
    REQUIRE(plain.start == full.start);
    REQUIRE(pun::test::peak(plain.out) > 0.05);
    // Where the note's vowel is without EARLY: its onset after the note.
    const std::size_t at = plain.start + beat + static_cast<std::size_t>(v);
    const std::int64_t lead = lead_of(full.out, plain.out, at);
    CHECK(std::abs(lead - v) <= static_cast<std::int64_t>(ms(5)));
    CHECK(std::abs(lead_of(half.out, plain.out, at) - v / 2) <= static_cast<std::int64_t>(ms(5)));
    // The consonant before the note; nothing before it without EARLY.
    const std::size_t on = plain.start + beat;
    CHECK(silent(part(plain.out, plain.start, on)));
    CHECK(pun::test::rms(part(full.out, on - static_cast<std::size_t>(lead) + ms(5), on)) > 0.0);
    CHECK(silent(part(full.out, plain.start, on - static_cast<std::size_t>(lead) - ms(1))));
}

TEST_CASE("speech early: a note still sounding before it", "[speech][tune][early][engine][clips]")
{
    const std::int64_t v = onset_frames();
    // B on its own in each render: the render without it taken away.
    const auto b_lead = [&](std::vector<ClipNote> before, ClipNote b) {
        std::vector<ClipNote> with = before;
        with.push_back(b);
        const Audio early = minus(render(zone_of(1.0), with, 3 * beat).out, render(zone_of(1.0), before, 3 * beat).out);
        const Run plain = render(zone_of(0.0), {b}, 3 * beat);
        return lead_of(early, plain.out, plain.start + static_cast<std::size_t>(b.start) * static_cast<std::size_t>(tick_frames) +
                                             static_cast<std::size_t>(v));
    };
    const auto near = [](std::int64_t a, std::int64_t b) { return std::abs(a - b) <= static_cast<std::int64_t>(ms(1)); };
    // Another pitch right up to it: B sounds under its end, all of its lead.
    CHECK(near(b_lead({note(960, 960, 55)}, note(1920, 720)), v));
    // The same pitch: its end is kept. Back to back: no lead at all; a gap
    // of 48 ticks (25 ms): that much.
    CHECK(b_lead({note(960, 960)}, note(1920, 720)) == 0);
    CHECK(near(b_lead({note(960, 912)}, note(1920, 720)), 48 * tick_frames));
    // Another pitch 96 ticks (50 ms) before: from halfway.
    CHECK(near(b_lead({note(1824, 480, 55)}, note(1920, 720)), 48 * tick_frames));
}

TEST_CASE("speech early: a loop pass's first note leads across the loop; the same every time; a relaunch",
          "[speech][tune][early][engine][clips]")
{
    const std::int64_t v = onset_frames();
    const std::vector<ClipNote> notes{note(0, 720), note(960, 720, 55)};
    const Run plain = render(zone_of(0.0), notes, 5 * beat, 2);
    const Run early = render(zone_of(1.0), notes, 5 * beat, 2);
    const auto at = [&](std::size_t frame) { return plain.start + frame + static_cast<std::size_t>(v); };
    // The transport's first note: at it (nothing before the transport).
    CHECK(lead_of(early.out, plain.out, at(0)) == 0);
    // The second note, and the next pass's first: early.
    CHECK(std::abs(lead_of(early.out, plain.out, at(beat)) - v) <= static_cast<std::int64_t>(ms(1)));
    CHECK(std::abs(lead_of(early.out, plain.out, at(2 * beat)) - v) <= static_cast<std::int64_t>(ms(1)));
    CHECK(pun::test::rms(part(early.out, plain.start + 2 * beat - ms(50), plain.start + 2 * beat)) > 0.0);
    CHECK((render(zone_of(1.0), notes, 5 * beat, 2).out == early.out));
    // Launched again (on the next bar): the same every time, and the note
    // at the bar it lands on starts there (a launch waiting: no lead).
    const Run again = render(zone_of(1.0), notes, 7 * beat, 2, 2 * beat + ms(100));
    CHECK((render(zone_of(1.0), notes, 7 * beat, 2, 2 * beat + ms(100)).out == again.out));
    const Run again_plain = render(zone_of(0.0), notes, 7 * beat, 2, 2 * beat + ms(100));
    CHECK(lead_of(again.out, again_plain.out, at(4 * beat)) == 0);
    CHECK(std::abs(lead_of(again.out, again_plain.out, at(5 * beat)) - v) <= static_cast<std::int64_t>(ms(1)));
}

TEST_CASE("speech early: live notes and ROBOT as before", "[speech][tune][robot][early][engine]")
{
    // A live note: at the note.
    const auto live = [](const SamplerZone& z) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        auto s = std::make_unique<ProjectSnapshot>();
        s->zone = z;
        engine.publish(0, std::move(s));
        Audio out;
        Audio right(128);
        for (int i = 0; i < 400; ++i) {
            if (i == 4) {
                REQUIRE(engine.push_command(Command::make_note_on(52, 1.0f)));
            }
            if (i == 200) {
                REQUIRE(engine.push_command(Command::make_note_off(52)));
            }
            const std::size_t at = out.size();
            out.resize(at + 128, 0.0f);
            float* outputs[2] = {out.data() + at, right.data()};
            engine.render(outputs, 2, 128);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        return out;
    };
    const Audio plain = live(zone_of(0.0));
    CHECK(pun::test::peak(plain) > 0.05);
    CHECK((live(zone_of(1.0)) == plain));
    // ROBOT: a clip's notes at the note.
    const std::vector<ClipNote> notes{note(960, 480)};
    const Run robot = render(zone_of(0.0, SpeechMode::robot), notes, 3 * beat);
    CHECK(pun::test::peak(robot.out) > 0.01);
    CHECK((render(zone_of(1.0, SpeechMode::robot), notes, 3 * beat).out == robot.out));
}

TEST_CASE("speech early: doesn't allocate or lock on the audio thread", "[speech][tune][early][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(1.0, SpeechMode::tune, 1.0);
        snapshot->zone.b = sound_of(zone_of(0.5), SoundSlot::a);
        engine.publish(0, std::move(snapshot));
        ClipContents clip;
        clip.beats = 4;
        clip.text = "x";
        clip.notes = {note(0, 480), note(960, 960, 55), note(1920, 480), note(2520, 480, 57), note(3700, 100)};
        const ClipId id = engine.clip_store().create(clip);
        REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 40; ++round) {
            if (round == 20) {
                REQUIRE(engine.launch_clip(0, id, LaunchQuantize::beat));
            }
            for (int i = 0; i < 12; ++i) {
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                loudest = std::max(loudest, pun::test::peak(left));
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
