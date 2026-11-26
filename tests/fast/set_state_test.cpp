// SETS (issues #135, #136, ADR 0166): the engine's SetState, capture and
// restore (the tempo, each track's sounds), and the change counter behind
// the unsaved dot.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::ProjectSnapshot;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SetState;
using pun::engine::SetTrack;
using pun::engine::SoundSlot;

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Renders every waiting shape and analyses every waiting sound, on this thread.
void settle(Engine& engine)
{
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
}

std::shared_ptr<const Sample> stereo_sample(double rate, std::size_t frames)
{
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        l[i] = static_cast<float>(std::sin(0.03 * static_cast<double>(i))) * 0.7f;
        r[i] = static_cast<float>(std::cos(0.011 * static_cast<double>(i))) * 1.3f; // over full scale
    }
    return Sample::make_stereo(rate, l, r);
}

// A zone with every setting away from its default: A shaped (a source, a
// trim, bars mode, a loop), B as given.
SamplerZone rich_zone(std::shared_ptr<const Sample> a_source, std::shared_ptr<const Sample> b_sample)
{
    SamplerZone z;
    z.source = a_source;
    z.sample = a_source;
    z.shape.start = 1200;
    z.shape.end = 40000;
    z.shape.mode = pun::engine::TimeMode::speed;
    z.shape.speed = 1.25;
    z.shape.bars = 0.75;
    z.shape.seconds = 2.5;
    z.shape.tempo_bpm = 97.5;
    z.shape.beats_per_bar = 3;
    z.loop.on = true;
    z.loop.start = 9000;
    z.loop.end = 30000;
    z.loop.crossfade_ms = 23.5;
    z.root_key = 57;
    z.fine_tune_cents = -12.5;
    z.amp.attack_seconds = 0.004;
    z.amp.decay_seconds = 0.25;
    z.amp.sustain_level = 0.625f;
    z.amp.release_seconds = 0.125;
    z.filter.type = pun::engine::FilterType::low_pass;
    z.filter.cutoff_hz = 3100.0;
    z.filter.resonance = 0.375f;
    z.filter.env_octaves = 1.5;
    z.resampler = pun::engine::ResamplerKind::linear;
    z.may_play_uncached = false;
    z.direction = pun::engine::PlayDirection::reverse;
    z.tape.on = true;
    z.tape.length_seconds = 4.5;
    z.tape.rewind_seconds = 1.5;
    z.tape.mode = pun::engine::TapeMode::resume;
    z.b.sample = b_sample;
    z.b.root_key = 62;
    z.b.fine_tune_cents = 7.0;
    z.b.loop.crossfade_ms = 4.0;
    z.b.shape.speed = 2.0; // kept (the UI's last value), not applied: B isn't shaped
    z.b_offset_semitones = -5;
    z.balance = 0.3125f;
    return z;
}

void publish_zone(Engine& engine, std::size_t track, const SamplerZone& zone)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = zone;
    engine.publish(track, std::move(s));
}

// Plays the same notes on tracks 0 and 2 and returns the stereo output.
std::vector<float> play(Engine& engine)
{
    constexpr std::uint32_t block = 64;
    std::vector<float> out;
    std::vector<float> l(block), r(block);
    float* outputs[] = {l.data(), r.data()};
    const auto blocks = [&](int n) {
        for (int i = 0; i < n; ++i) {
            engine.render(outputs, 2, block);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
    };
    REQUIRE(engine.push_command(Command::make_note_on(62, 0.9f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(62, 0.8f, 0, 2)));
    blocks(300);
    REQUIRE(engine.push_command(Command::make_note_off(62, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_off(62, 0, 2)));
    blocks(100);
    return out;
}


void render_seconds(Engine& engine, double seconds)
{
    std::vector<float> l(256), r(256);
    float* outputs[] = {l.data(), r.data()};
    const int blocks = static_cast<int>(seconds * 48000.0 / 256.0) + 1;
    for (int b = 0; b < blocks; ++b) {
        engine.render(outputs, 2, 256);
    }
}

} // namespace

TEST_CASE("an empty set is 120 BPM in 4/4", "[sets]")
{
    Engine engine;
    const SetState s = engine.capture_set();
    CHECK(s.transport.tempo_bpm == 120.0);
    CHECK(s.transport.beats_per_bar == 4);
    CHECK(s.transport.beat_unit == 4);
    CHECK(s == SetState{});
}

TEST_CASE("a restored set's tempo is captured and played", "[sets]")
{
    Engine engine;
    engine.prepare(48000.0, 256);
    SetState s;
    s.transport.tempo_bpm = 133.37;
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_set() == s); // at once, before the audio thread takes it
    render_seconds(engine, 1.0);      // the tempo applies from the next beat
    CHECK(engine.tempo_bpm() == 133.37);
    CHECK(engine.capture_set() == s);
}

TEST_CASE("restoring a set clamps its values", "[sets]")
{
    Engine engine;
    SetState s;
    s.transport.tempo_bpm = 5000.0;
    s.transport.beats_per_bar = 0;
    s.transport.beat_unit = 6;
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_set().transport.tempo_bpm == pun::engine::set_tempo_max_bpm);

    pun::engine::clamp_set_state(s);
    CHECK(s.transport.tempo_bpm == pun::engine::set_tempo_max_bpm);
    CHECK(s.transport.beats_per_bar == 1);
    CHECK(s.transport.beat_unit == 4);

    SetState low;
    low.transport.tempo_bpm = std::numeric_limits<double>::quiet_NaN();
    low.transport.beats_per_bar = 99;
    low.transport.beat_unit = 0;
    pun::engine::clamp_set_state(low);
    CHECK(low.transport.tempo_bpm == 120.0);
    CHECK(low.transport.beats_per_bar == pun::engine::set_beats_per_bar_max);
    CHECK(low.transport.beat_unit == 1);
}

TEST_CASE("a change to set state bumps the set revision", "[sets]")
{
    Engine engine;
    const auto r0 = engine.set_revision();

    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    const auto r1 = engine.set_revision();
    CHECK(r1 != r0);

    // The same tempo again, or one the clock refuses: no change.
    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(0.0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(std::numeric_limits<double>::quiet_NaN())));
    CHECK(engine.set_revision() == r1);

    // Other commands are not set state.
    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    CHECK(engine.set_revision() == r1);

    // A restore that changes the tempo bumps it; one that changes nothing doesn't.
    SetState s;
    s.transport.tempo_bpm = 90.0;
    REQUIRE(engine.restore_set(s));
    const auto r2 = engine.set_revision();
    CHECK(r2 != r1);
    REQUIRE(engine.restore_set(s));
    CHECK(engine.set_revision() == r2);
}

TEST_CASE("a set holds each track's sounds and settings, and restores them", "[sets]")
{
    const auto source = stereo_sample(44100.0, 48000);
    const auto given = pun::test::sine_sample(330.0, 48000.0, 0.5, 0.4);
    Engine original(manual_config());
    original.prepare(48000.0, 64);
    SamplerZone zone0 = rich_zone(source, given);
    publish_zone(original, 0, zone0);
    // Track 3: A as given, B the same source as track 1's A (shared).
    SamplerZone zone2;
    zone2.sample = given;
    zone2.root_key = 50;
    zone2.b.source = source;
    zone2.b.sample = source;
    zone2.b.shape.mode = pun::engine::TimeMode::seconds;
    zone2.b.shape.seconds = 0.8;
    publish_zone(original, 2, zone2);
    settle(original);
    REQUIRE(original.set_root(0, 62, 0.0, SoundSlot::a)); // a root by hand on track 1's A
    settle(original);

    const SetState s = original.capture_set();
    REQUIRE(s.tracks.size() == 3); // trailing empty tracks left out
    CHECK(s.tracks[1].empty());
    const SetTrack& t0 = s.tracks[0];
    // A capture copies pointers, never audio.
    CHECK(t0.a.audio == source);
    CHECK(t0.a.shaped);
    CHECK(t0.b.audio == given);
    CHECK_FALSE(t0.b.shaped);
    CHECK(s.tracks[2].b.audio == source);
    CHECK(s.tracks[2].b.shaped);
    // Every field as published, the root by hand with it.
    SetTrack expected = pun::engine::set_track_of(zone0);
    expected.a.root_by_hand = true;
    expected.a.hand_pitch = 62.0;
    expected.a.hand_semitones = original.shape_status(0, SoundSlot::a).playing.semitones;
    CHECK(expected.a.hand_semitones != 0.0);
    CHECK(t0 == expected);
    CHECK(t0.a.shape == zone0.shape);
    CHECK(t0.a.loop == zone0.loop);
    CHECK(t0.amp == zone0.amp);
    CHECK(t0.filter == zone0.filter);
    CHECK(t0.tape == zone0.tape);
    CHECK(t0.b_offset_semitones == -5);
    CHECK(t0.balance == 0.3125f);
    CHECK(t0.direction == pun::engine::PlayDirection::reverse);
    CHECK(t0.resampler == pun::engine::ResamplerKind::linear);
    CHECK_FALSE(t0.may_play_uncached);
    CHECK(t0.b.shape.speed == 2.0);
    CHECK(s.tracks[2] == pun::engine::set_track_of(zone2));

    // Into another engine: the same set, the same samples (pointers), the
    // root by hand and the detected roots worked out again.
    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(s));
    CHECK(restored.capture_set() == s);
    settle(restored);
    const SetState back = restored.capture_set();
    CHECK(back == s);
    CHECK(back.tracks[0].a.audio == source);
    CHECK(back.tracks[2].b.audio == source);
    const auto zone = restored.track_zone(0);
    REQUIRE(zone.has_value());
    CHECK(zone->shape == zone0.shape);
    CHECK(restored.key_status(0, SoundSlot::a).origin == pun::engine::RootOrigin::by_hand);
    CHECK(restored.key_status(0, SoundSlot::a).root_note == original.key_status(0, SoundSlot::a).root_note);
    CHECK(restored.key_status(2, SoundSlot::b).origin == original.key_status(2, SoundSlot::b).origin);
    CHECK(restored.key_status(2, SoundSlot::b).root_note == original.key_status(2, SoundSlot::b).root_note);
    CHECK(restored.playing_sound(0, SoundSlot::a) != nullptr);
    CHECK(restored.shape_status(0, SoundSlot::a).up_to_date);

    // Restoring an empty set empties every track.
    REQUIRE(restored.restore_set(SetState{}));
    CHECK(restored.capture_set() == SetState{});
    CHECK(restored.capture_set().tracks.empty());
}

TEST_CASE("restoring a set clamps its tracks' values", "[sets]")
{
    SetState s;
    s.tracks.resize(1);
    SetTrack& t = s.tracks[0];
    t.a.shaped = true; // no audio: not shaped
    t.a.root_by_hand = true;
    t.a.hand_pitch = 300.0;
    t.b.audio = pun::test::dc_sample(0.5f, 100);
    t.b.root_by_hand = true; // not shaped: no root by hand
    t.b.hand_pitch = 70.0;
    t.b.shape.speed = 100.0;
    t.b.loop.crossfade_ms = std::numeric_limits<double>::quiet_NaN();
    t.b.root_key = 200;
    t.amp.sustain_level = 3.0f;
    t.amp.attack_seconds = -1.0;
    t.filter.cutoff_hz = 1.0e9;
    t.filter.resonance = std::numeric_limits<float>::infinity();
    t.tape.length_seconds = 1000.0;
    t.b_offset_semitones = 99;
    t.balance = -2.0f;
    pun::engine::clamp_set_state(s);
    CHECK_FALSE(t.a.shaped);
    CHECK_FALSE(t.a.root_by_hand);
    CHECK(t.a.hand_pitch == 60.0);
    CHECK_FALSE(t.b.root_by_hand);
    CHECK(t.b.shape.speed == pun::engine::SoundShape::max_speed);
    CHECK(t.b.loop.crossfade_ms == pun::engine::ZoneLoop::default_crossfade_ms);
    CHECK(t.b.root_key == 127);
    CHECK(t.amp.sustain_level == 1.0f);
    CHECK(t.amp.attack_seconds == 0.0);
    CHECK(t.filter.cutoff_hz == pun::engine::FilterSettings::max_cutoff_hz);
    CHECK(t.filter.resonance == 0.0f);
    CHECK(t.tape.length_seconds == pun::engine::TapeLength::max_length_seconds);
    CHECK(t.b_offset_semitones == SamplerZone::max_b_offset);
    CHECK(t.balance == 0.0f);

    SetState many;
    many.tracks.resize(pun::engine::set_tracks_max + 10);
    pun::engine::clamp_set_state(many);
    CHECK(many.tracks.size() == pun::engine::set_tracks_max);
}

TEST_CASE("sets compare their samples by content, and missing tracks as empty ones", "[sets]")
{
    const auto a = pun::test::dc_sample(0.25f, 64);
    const auto same = pun::test::dc_sample(0.25f, 64);
    const auto other = pun::test::dc_sample(0.5f, 64);
    CHECK(pun::engine::same_audio(a, a));
    CHECK(pun::engine::same_audio(a, same));
    CHECK_FALSE(pun::engine::same_audio(a, other));
    CHECK_FALSE(pun::engine::same_audio(a, nullptr));
    CHECK_FALSE(pun::engine::same_audio(a, pun::test::dc_sample(0.25f, 64, 44100.0)));
    CHECK_FALSE(pun::engine::same_audio(a, pun::test::dc_sample(0.25f, 65)));

    SetState x;
    x.tracks.resize(3);
    CHECK(x == SetState{});
    x.tracks[2].a.audio = a;
    CHECK_FALSE(x == SetState{});
    SetState y = x;
    y.tracks[2].a.audio = same;
    CHECK(x == y);
}

TEST_CASE("a restored set renders as the original does", "[sets]")
{
    const auto source = stereo_sample(48000.0, 48000);
    const auto given = pun::test::sine_sample(330.0, 48000.0, 0.5, 0.4);
    SamplerZone zone0 = rich_zone(source, given);
    // Every sound at its root, so no key needs the pitch cache.
    zone0.b_offset_semitones = 0;
    zone0.b.fine_tune_cents = 0.0;
    zone0.direction = pun::engine::PlayDirection::forward;
    SamplerZone zone2;
    zone2.sample = given;
    zone2.root_key = 62;
    zone2.amp = pun::test::instant_envelope();
    zone2.b.source = source;
    zone2.b.sample = source;
    zone2.b.shape.speed = 0.8;

    Engine original(manual_config());
    original.prepare(48000.0, 64);
    publish_zone(original, 0, zone0);
    publish_zone(original, 2, zone2);
    settle(original);
    REQUIRE(original.set_root(0, 62, 0.0, SoundSlot::a));
    REQUIRE(original.set_root(2, 62, 0.0, SoundSlot::b));
    settle(original);

    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(original.capture_set()));
    settle(restored);

    const auto a = play(original);
    const auto b = play(restored);
    REQUIRE(a.size() == b.size());
    double peak = 0.0;
    for (const float v : a) {
        peak = std::max(peak, static_cast<double>(std::abs(v)));
    }
    CHECK(peak > 0.1); // it plays
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

TEST_CASE("edits to a track's sounds bump the set revision; derived changes don't", "[sets]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    const auto source = stereo_sample(48000.0, 24000);
    SamplerZone zone;
    zone.source = source;
    zone.sample = source;
    zone.shape.speed = 1.5;

    auto rev = engine.set_revision();
    const auto bumped = [&] {
        const auto now = engine.set_revision();
        const bool changed = now != rev;
        rev = now;
        return changed;
    };

    publish_zone(engine, 1, zone);
    CHECK(bumped());
    // The render and the key detection landing are derived: no change.
    settle(engine);
    CHECK_FALSE(bumped());
    // The same zone again (a new snapshot): no change.
    publish_zone(engine, 1, zone);
    CHECK_FALSE(bumped());
    // A copy of the published zone (as the UI publishes an edit): no change.
    publish_zone(engine, 1, *engine.track_zone(1));
    CHECK_FALSE(bumped());

    // Each kind of setting.
    zone.shape.end = 12000;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.loop.on = true;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.amp.release_seconds = 0.5;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.filter.type = pun::engine::FilterType::high_pass;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.tape.on = true;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.balance = 0.9f;
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    zone.b.sample = pun::test::dc_sample(0.1f, 100);
    publish_zone(engine, 1, zone);
    CHECK(bumped());
    // A new sample with the same audio is the same set.
    zone.b.sample = pun::test::dc_sample(0.1f, 100);
    publish_zone(engine, 1, zone);
    CHECK_FALSE(bumped());
    settle(engine);
    CHECK_FALSE(bumped());

    // The root by hand.
    REQUIRE(engine.set_root(1, 64, 0.0, SoundSlot::a));
    CHECK(bumped());
    REQUIRE(engine.set_root(1, 64, 0.0, SoundSlot::a)); // the same root: no change
    CHECK_FALSE(bumped());
    REQUIRE(engine.nudge_root(1, 1, SoundSlot::a));
    CHECK(bumped());
    REQUIRE(engine.clear_root(1, SoundSlot::a));
    CHECK(bumped());

    // Restoring what the engine holds changes nothing; clearing the track does.
    REQUIRE(engine.restore_set(engine.capture_set()));
    CHECK_FALSE(bumped());
    REQUIRE(engine.clear_track_sound(1));
    CHECK(bumped());
    REQUIRE(engine.clear_track_sound(1));
    CHECK_FALSE(bumped());
}
