// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issues #135-#137, ADR 0166): the engine's SetState, capture and
// restore (the tempo, each track's sounds, the mixer and FX), and the
// change counter behind the unsaved dot.

#include "support/realtime_stress.hpp"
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
    z.filter.envelope.attack_seconds = 0.03; // the filter envelope (ADR 0174)
    z.filter.envelope.decay_seconds = 0.7;
    z.filter.envelope.sustain_level = 0.2f;
    z.filter.envelope.release_seconds = 1.25;
    z.filter.env_velocity = 0.75f;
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

// ---- the mixer and FX (issue #137) ------------------------------------------

namespace {

using pun::engine::CompParam;
using pun::engine::DelayParam;
using pun::engine::EffectType;
using pun::engine::LimitParam;
using pun::engine::MidiFxType;
using pun::engine::ReverbParam;
using pun::engine::SendTap;
using pun::engine::SetChannel;

constexpr float minus_inf = -std::numeric_limits<float>::infinity();

// Every mixer and FX setting away from its default, through the setters
// (tracks 1 and 3), and the set state that holds the same.
SetState edit_mixer(Engine& e)
{
    using pun::engine::DistortionEffect;
    using pun::engine::TremoloEffect;
    SetState s;
    s.channels.resize(3);
    SetChannel& c = s.channels[0];

    REQUIRE(e.set_track_level(0, -3.5f));
    REQUIRE(e.set_track_pan(0, -0.25f));
    REQUIRE(e.set_track_mute(0, true));
    c.level_db = -3.5f;
    c.pan = -0.25f;
    c.mute = true;
    REQUIRE(e.set_track_send(0, 0, -6.0f));
    REQUIRE(e.set_track_send_tap(0, 0, SendTap::pre));
    REQUIRE(e.set_track_send(0, 1, -12.25f));
    c.sends[0] = {-6.0f, SendTap::pre};
    c.sends[1] = {-12.25f, SendTap::post};
    REQUIRE(e.set_track_comp_on(0, true));
    REQUIRE(e.set_track_comp_auto_makeup(0, true));
    const float comp[] = {-24.0f, 6.0f, 3.0f, 250.0f, 2.0f, 4.0f};
    for (std::size_t i = 0; i < pun::engine::comp_param_count; ++i) {
        REQUIRE(e.set_track_comp_param(0, static_cast<CompParam>(i), comp[i]));
        c.comp.params[i] = comp[i];
    }
    c.comp.on = true;
    c.comp.auto_makeup = true;

    // TRACK FX: TREMOLO in slot 1, OFF, its Mix and two parameters; slot 2
    // empty; DISTORTION in slot 3; the chain BYPASSed.
    REQUIRE(e.set_track_fx(0, 0, EffectType::tremolo));
    REQUIRE(e.set_track_fx_on(0, 0, false));
    REQUIRE(e.set_track_fx_mix(0, 0, 0.75f));
    REQUIRE(e.set_track_fx_param(0, 0, TremoloEffect::depth, 0.8f));
    REQUIRE(e.set_track_fx_param(0, 0, TremoloEffect::free_hz, 7.5f));
    REQUIRE(e.set_track_fx(0, 2, EffectType::distortion));
    REQUIRE(e.set_track_fx_param(0, 2, DistortionEffect::drive, 20.0f));
    REQUIRE(e.set_track_fx_bypass(0, true));
    c.fx.slots[0] = {EffectType::tremolo, false, 0.75f, pun::engine::default_effect_params(EffectType::tremolo).values};
    c.fx.slots[0].params[TremoloEffect::depth] = 0.8f;
    c.fx.slots[0].params[TremoloEffect::free_hz] = 7.5f;
    c.fx.slots[2] = {EffectType::distortion, true, 1.0f,
                     pun::engine::default_effect_params(EffectType::distortion).values};
    c.fx.slots[2].params[DistortionEffect::drive] = 20.0f;
    c.fx.bypass = true;

    // MIDI FX: ARP in slot 2, OFF, a parameter; the chain BYPASSed.
    REQUIRE(e.set_track_midi_fx(0, 1, MidiFxType::arp));
    REQUIRE(e.set_track_midi_fx_on(0, 1, false));
    REQUIRE(e.set_track_midi_fx_param(0, 1, pun::engine::ArpMidiEffect::octaves, 3.0f));
    REQUIRE(e.set_track_midi_fx_bypass(0, true));
    c.midi_fx.slots[1] = {MidiFxType::arp, false, pun::engine::default_midi_fx_params(MidiFxType::arp).values};
    c.midi_fx.slots[1].params[pun::engine::ArpMidiEffect::octaves] = 3.0f;
    c.midi_fx.bypass = true;

    // Track 3: its fader all the way down, a send up.
    REQUIRE(e.set_track_level(2, minus_inf));
    REQUIRE(e.set_track_send(2, 0, 3.0f));
    s.channels[2].level_db = minus_inf;
    s.channels[2].sends[0].amount_db = 3.0f;

    // The returns.
    REQUIRE(e.set_return_level(0, -2.0f));
    REQUIRE(e.set_return_level(1, minus_inf));
    s.returns.level_db = {-2.0f, minus_inf};
    e.set_return_delay_on(false);
    REQUIRE(e.set_return_delay_param(DelayParam::time_mode, 1.0f));
    REQUIRE(e.set_return_delay_param(DelayParam::free_ms, 500.0f));
    REQUIRE(e.set_return_delay_param(DelayParam::feedback, 0.5f));
    REQUIRE(e.set_return_delay_param(DelayParam::ping_pong, 1.0f));
    s.returns.delay_on = false;
    s.returns.delay[static_cast<std::size_t>(DelayParam::time_mode)] = 1.0f;
    s.returns.delay[static_cast<std::size_t>(DelayParam::free_ms)] = 500.0f;
    s.returns.delay[static_cast<std::size_t>(DelayParam::feedback)] = 0.5f;
    s.returns.delay[static_cast<std::size_t>(DelayParam::ping_pong)] = 1.0f;
    e.set_return_reverb_on(false);
    REQUIRE(e.set_return_reverb_param(ReverbParam::size, 0.7f));
    REQUIRE(e.set_return_reverb_param(ReverbParam::freeze, 1.0f));
    s.returns.reverb_on = false;
    s.returns.reverb[static_cast<std::size_t>(ReverbParam::size)] = 0.7f;
    s.returns.reverb[static_cast<std::size_t>(ReverbParam::freeze)] = 1.0f;

    // The master.
    e.set_master_comp_on(true);
    e.set_master_comp_auto_makeup(true);
    REQUIRE(e.set_master_comp_param(CompParam::threshold, -10.0f));
    s.master.comp.on = true;
    s.master.comp.auto_makeup = true;
    s.master.comp.params[static_cast<std::size_t>(CompParam::threshold)] = -10.0f;
    e.set_master_limit_on(false);
    e.set_master_limit_true_peak(false);
    REQUIRE(e.set_master_limit_param(LimitParam::ceiling, -1.0f));
    REQUIRE(e.set_master_limit_param(LimitParam::release, 100.0f));
    REQUIRE(e.set_master_limit_param(LimitParam::lookahead, 2.0f));
    s.master.limit_on = false;
    s.master.limit_true_peak = false;
    s.master.limit = {-1.0f, 100.0f, 2.0f};
    REQUIRE(e.set_master_level_db(-4.0f));
    s.master.level_db = -4.0f;
    return s;
}

} // namespace

TEST_CASE("a set holds every mixer and FX setting, and restores them", "[sets]")
{
    Engine original(manual_config());
    original.prepare(48000.0, 64);
    const SetState expected = edit_mixer(original);
    const SetState s = original.capture_set();
    REQUIRE(s.channels.size() == 3); // trailing default channels left out
    CHECK(s.channels[1].empty());
    CHECK(s.channels[0].comp == expected.channels[0].comp);
    CHECK(s.channels[0].fx == expected.channels[0].fx);
    CHECK(s.channels[0].midi_fx == expected.channels[0].midi_fx);
    CHECK(s.channels[0] == expected.channels[0]);
    CHECK(s.channels[2] == expected.channels[2]);
    CHECK(s.returns == expected.returns);
    CHECK(s.master == expected.master);
    CHECK(s == expected);

    // Into another engine, and back to the defaults.
    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(s));
    CHECK(restored.capture_set() == s);
    CHECK(restored.track_channel(2).level_db == minus_inf);
    CHECK(restored.track_fx(0).slots[0].type == EffectType::tremolo);
    CHECK(restored.track_fx(0).slots[1].type == EffectType::none);
    CHECK(restored.track_midi_fx(0).slots[1].type == MidiFxType::arp);
    CHECK_FALSE(restored.return_delay_status().on);
    CHECK_FALSE(restored.master_limit().on);
    REQUIRE(restored.restore_set(SetState{}));
    CHECK(restored.capture_set() == SetState{});
    CHECK(restored.capture_set().channels.empty());

    // A slot of another type gets a new effect, then the set's settings.
    SetState other = s;
    other.channels[0].fx.slots[0].type = EffectType::bitcrusher;
    other.channels[0].fx.slots[0].params = pun::engine::default_effect_params(EffectType::bitcrusher).values;
    other.channels[0].fx.slots[0].params[0] = 6.0f;
    REQUIRE(original.restore_set(other));
    CHECK(original.capture_set() == other);
}

TEST_CASE("restoring a set clamps its mixer and FX values", "[sets]")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    SetState s;
    s.channels.resize(2);
    SetChannel& c = s.channels[0];
    c.level_db = 20.0f;
    c.pan = nan;
    c.sends[0].amount_db = nan;
    c.sends[1].amount_db = 30.0f;
    c.sends[1].tap = static_cast<SendTap>(7);
    c.comp.params[static_cast<std::size_t>(CompParam::threshold)] = -100.0f;
    c.comp.params[static_cast<std::size_t>(CompParam::ratio)] = nan;
    c.fx.slots[0] = {static_cast<EffectType>(99), true, 0.5f, {}}; // a type this build doesn't know
    c.fx.slots[1] = {EffectType::filter, true, 4.0f, pun::engine::default_effect_params(EffectType::filter).values};
    c.fx.slots[1].params[1] = std::numeric_limits<float>::infinity();
    c.fx.slots[2].on = false; // an empty slot holds the defaults
    c.midi_fx.slots[3] = {static_cast<MidiFxType>(42), false, {}};
    s.channels[1].pan = -3.0f;
    s.returns.level_db[0] = 9.0f;
    s.returns.delay[static_cast<std::size_t>(DelayParam::division)] = 2.6f;
    s.returns.delay[static_cast<std::size_t>(DelayParam::feedback)] = 2.0f;
    s.returns.reverb[static_cast<std::size_t>(ReverbParam::freeze)] = 0.7f;
    s.returns.reverb[static_cast<std::size_t>(ReverbParam::decay)] = nan;
    s.master.level_db = 3.0f;
    s.master.limit[static_cast<std::size_t>(LimitParam::ceiling)] = 5.0f;

    Engine engine;
    REQUIRE(engine.restore_set(s));
    pun::engine::clamp_set_state(s);
    CHECK(engine.capture_set() == s);

    CHECK(c.level_db == pun::engine::track_level_max_db);
    CHECK(c.pan == 0.0f);
    CHECK(c.sends[0].amount_db == minus_inf);
    CHECK(c.sends[1].amount_db == pun::engine::send_max_db);
    CHECK(c.sends[1].tap == SendTap::post);
    CHECK(c.comp.params[static_cast<std::size_t>(CompParam::threshold)] == -60.0f);
    CHECK(c.comp.params[static_cast<std::size_t>(CompParam::ratio)] == 4.0f);
    CHECK(c.fx.slots[0] == pun::engine::SetFxSlot{});
    CHECK(c.fx.slots[1].type == EffectType::filter);
    CHECK(c.fx.slots[1].mix == 1.0f);
    CHECK(c.fx.slots[1].params[1] == pun::engine::default_effect_params(EffectType::filter).values[1]);
    CHECK(c.fx.slots[2] == pun::engine::SetFxSlot{});
    CHECK(c.midi_fx.slots[3] == pun::engine::SetMidiFxSlot{});
    CHECK(s.channels[1].pan == -1.0f);
    CHECK(s.returns.level_db[0] == pun::engine::track_level_max_db);
    CHECK(s.returns.delay[static_cast<std::size_t>(DelayParam::division)] == 3.0f);
    CHECK(s.returns.delay[static_cast<std::size_t>(DelayParam::feedback)] == pun::engine::ReturnDelay::max_feedback);
    CHECK(s.returns.reverb[static_cast<std::size_t>(ReverbParam::freeze)] == 1.0f);
    CHECK(s.returns.reverb[static_cast<std::size_t>(ReverbParam::decay)] == 2.0f);
    CHECK(s.master.level_db == 0.0f);
    CHECK(s.master.limit[static_cast<std::size_t>(LimitParam::ceiling)] == 0.0f);

    SetState many;
    many.channels.resize(pun::engine::set_tracks_max + 3);
    pun::engine::clamp_set_state(many);
    CHECK(many.channels.size() == pun::engine::set_tracks_max);
}

TEST_CASE("a restored set's mixer and FX render as the original's do", "[sets]")
{
    using pun::engine::DistortionEffect;
    using pun::engine::TremoloEffect;
    const auto given = pun::test::sine_sample(330.0, 48000.0, 0.5, 0.4);
    SamplerZone zone;
    zone.sample = given;
    zone.root_key = 62;
    zone.amp = pun::test::instant_envelope();
    zone.amp.release_seconds = 0.05;

    Engine original(manual_config());
    original.prepare(48000.0, 64);
    publish_zone(original, 0, zone);
    publish_zone(original, 2, zone);
    // Track 1: Level, Pan, both sends (B PRE), the compressor, two effects
    // and a chord; track 3: a filter and an offset; the returns and master
    // all in play.
    REQUIRE(original.set_track_level(0, -3.0f));
    REQUIRE(original.set_track_pan(0, 0.4f));
    REQUIRE(original.set_track_send(0, 0, -6.0f));
    REQUIRE(original.set_track_send(0, 1, -10.0f));
    REQUIRE(original.set_track_send_tap(0, 1, SendTap::pre));
    REQUIRE(original.set_track_comp_on(0, true));
    REQUIRE(original.set_track_comp_param(0, CompParam::threshold, -30.0f));
    REQUIRE(original.set_track_fx(0, 0, EffectType::distortion));
    REQUIRE(original.set_track_fx_param(0, 0, DistortionEffect::drive, 18.0f));
    REQUIRE(original.set_track_fx_mix(0, 0, 0.6f));
    REQUIRE(original.set_track_fx(0, 1, EffectType::tremolo));
    REQUIRE(original.set_track_fx_param(0, 1, TremoloEffect::depth, 0.9f));
    REQUIRE(original.set_track_midi_fx(0, 0, MidiFxType::chord));
    REQUIRE(original.set_track_fx(2, 3, EffectType::filter));
    REQUIRE(original.set_track_midi_fx(2, 0, MidiFxType::offset));
    REQUIRE(original.set_track_midi_fx_param(2, 0, pun::engine::OffsetMidiEffect::offset, -5.0f));
    REQUIRE(original.set_track_send(2, 1, 0.0f));
    REQUIRE(original.set_return_level(0, -1.5f));
    REQUIRE(original.set_return_delay_param(DelayParam::feedback, 0.6f));
    REQUIRE(original.set_return_reverb_param(ReverbParam::decay, 4.0f));
    original.set_master_comp_on(true);
    REQUIRE(original.set_master_comp_param(CompParam::threshold, -20.0f));
    REQUIRE(original.set_master_limit_param(LimitParam::lookahead, 2.0f));
    REQUIRE(original.set_master_level_db(-1.0f));
    settle(original);

    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(original.capture_set()));
    settle(restored);
    CHECK(restored.capture_set() == original.capture_set());

    // Exact: both engines take their settings up at the first block.
    const auto a = play(original);
    const auto b = play(restored);
    REQUIRE(a.size() == b.size());
    double peak = 0.0;
    for (const float v : a) {
        peak = std::max(peak, static_cast<double>(std::abs(v)));
    }
    CHECK(peak > 0.05); // it plays
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

TEST_CASE("edits to the mixer and FX bump the set revision; the same value again doesn't", "[sets]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    auto rev = engine.set_revision();
    const auto bumped = [&] {
        const auto now = engine.set_revision();
        const bool changed = now != rev;
        rev = now;
        return changed;
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // Each setter: a change bumps; the same value, a refused one, or one
    // that clamps to the value already there doesn't.
    REQUIRE(engine.set_track_level(1, -6.0f));
    CHECK(bumped());
    REQUIRE(engine.set_track_level(1, -6.0f));
    CHECK_FALSE(engine.set_track_level(1, nan));
    CHECK_FALSE(engine.set_track_level(99, 0.0f));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_level(1, minus_inf));
    CHECK(bumped());
    REQUIRE(engine.set_track_level(1, minus_inf));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_pan(1, 0.5f));
    CHECK(bumped());
    REQUIRE(engine.set_track_pan(1, 0.5f));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_mute(1, true));
    CHECK(bumped());
    REQUIRE(engine.set_track_mute(1, true));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_solo(1, true)); // issue #176
    CHECK(bumped());
    REQUIRE(engine.set_track_solo(1, true));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_solo(1, false));
    CHECK(bumped());
    CHECK_FALSE(engine.set_track_solo(99, true));
    CHECK_FALSE(bumped());

    REQUIRE(engine.set_track_send(1, 1, -3.0f));
    CHECK(bumped());
    REQUIRE(engine.set_track_send(1, 1, -3.0f));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_send_tap(1, 1, SendTap::pre));
    CHECK(bumped());
    REQUIRE(engine.set_track_send_tap(1, 1, SendTap::pre));
    CHECK_FALSE(bumped());

    REQUIRE(engine.set_track_comp_on(1, true));
    CHECK(bumped());
    REQUIRE(engine.set_track_comp_on(1, true));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_comp_auto_makeup(1, true));
    CHECK(bumped());
    REQUIRE(engine.set_track_comp_param(1, CompParam::threshold, -100.0f)); // clamps to -60
    CHECK(bumped());
    REQUIRE(engine.set_track_comp_param(1, CompParam::threshold, -90.0f)); // -60 again
    CHECK_FALSE(bumped());

    REQUIRE(engine.set_track_fx(1, 0, EffectType::tremolo));
    CHECK(bumped());
    REQUIRE(engine.set_track_fx_on(1, 0, true)); // a new effect is ON
    REQUIRE(engine.set_track_fx_mix(1, 0, 1.0f));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_fx_mix(1, 0, 0.5f));
    CHECK(bumped());
    REQUIRE(engine.set_track_fx_param(1, 0, 4, 0.25f));
    CHECK(bumped());
    REQUIRE(engine.set_track_fx_param(1, 0, 4, 0.25f));
    CHECK_FALSE(engine.set_track_fx_param(1, 2, 4, 0.25f)); // an empty slot: refused
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_fx_bypass(1, true));
    CHECK(bumped());
    REQUIRE(engine.set_track_fx_bypass(1, true));
    CHECK_FALSE(bumped());
    REQUIRE(engine.move_track_fx(1, 0, +1));
    CHECK(bumped());
    REQUIRE(engine.duplicate_track_fx(1, 1));
    CHECK(bumped());
    REQUIRE(engine.remove_track_fx(1, 2));
    CHECK(bumped());
    REQUIRE(engine.set_track_fx_on(1, 1, false));
    CHECK(bumped());

    REQUIRE(engine.set_track_midi_fx(1, 0, MidiFxType::offset));
    CHECK(bumped());
    REQUIRE(engine.set_track_midi_fx_param(1, 0, 0, 7.0f));
    CHECK(bumped());
    REQUIRE(engine.set_track_midi_fx_param(1, 0, 0, 7.0f));
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_track_midi_fx_on(1, 0, false));
    CHECK(bumped());
    REQUIRE(engine.set_track_midi_fx_bypass(1, false));
    CHECK_FALSE(bumped());
    REQUIRE(engine.move_track_midi_fx(1, 0, +1));
    CHECK(bumped());
    REQUIRE(engine.remove_track_midi_fx(1, 1));
    CHECK(bumped());

    REQUIRE(engine.set_return_level(1, -4.0f));
    CHECK(bumped());
    REQUIRE(engine.set_return_level(1, -4.0f));
    CHECK_FALSE(bumped());
    engine.set_return_delay_on(false);
    CHECK(bumped());
    engine.set_return_delay_on(false);
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_return_delay_param(DelayParam::division, 1.0f));
    CHECK(bumped());
    REQUIRE(engine.set_return_delay_param(DelayParam::division, 1.2f)); // rounds to 1
    CHECK_FALSE(bumped());
    engine.set_return_reverb_on(false);
    CHECK(bumped());
    REQUIRE(engine.set_return_reverb_param(ReverbParam::width, 0.5f));
    CHECK(bumped());
    CHECK_FALSE(engine.set_return_reverb_param(ReverbParam::width, nan));
    CHECK_FALSE(bumped());

    engine.set_master_comp_on(true);
    CHECK(bumped());
    engine.set_master_comp_auto_makeup(true);
    CHECK(bumped());
    REQUIRE(engine.set_master_comp_param(CompParam::knee, 12.0f));
    CHECK(bumped());
    engine.set_master_limit_on(true); // ON already
    CHECK_FALSE(bumped());
    engine.set_master_limit_true_peak(false);
    CHECK(bumped());
    REQUIRE(engine.set_master_limit_param(LimitParam::release, 80.0f));
    CHECK(bumped());
    REQUIRE(engine.set_master_level_db(-2.0f));
    CHECK(bumped());
    REQUIRE(engine.set_master_level_db(-2.0f));
    CHECK_FALSE(bumped());

    // Playing (meters, gain reduction, the effects running) changes nothing.
    SamplerZone zone;
    zone.sample = pun::test::sine_sample(220.0, 48000.0, 0.5, 0.5);
    publish_zone(engine, 0, zone);
    publish_zone(engine, 2, zone);
    CHECK(bumped());
    play(engine);
    CHECK_FALSE(bumped());

    // Restoring what the engine holds changes nothing; restoring another set does.
    REQUIRE(engine.restore_set(engine.capture_set()));
    CHECK_FALSE(bumped());
    SetState other = engine.capture_set();
    other.channels[1].pan = -0.5f;
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
    other.master.level_db = -3.0f;
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
}

TEST_CASE("resetting tracks while they play doesn't allocate or lock on the audio thread (issue 172)",
          "[sets][tracks][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        std::vector<float> left(512), right(512);
        float* outputs[] = {left.data(), right.data()};
        const auto run = [&](int blocks) {
            for (int b = 0; b < blocks; ++b) {
                engine.render(outputs, 2, 512);
                pun::engine::Event e{};
                while (engine.pop_event(e)) {
                }
            }
        };
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        for (int round = 0; round < 4; ++round) {
            // Every track busy: a sound, notes, effects, a compressor, a
            // clip and modulation; then reset each between blocks.
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f, 9600), 60,
                                                              pun::test::instant_envelope()));
                REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
                REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::distortion));
                REQUIRE(engine.set_track_midi_fx(t, 0, pun::engine::MidiFxType::arp));
                REQUIRE(engine.set_track_comp_on(t, true));
                REQUIRE(engine.set_track_cue(t, true));
                REQUIRE(engine.play_clip(t, engine.clip_store().create({})));
                (void)engine.assign_modulation(
                    {0, pun::engine::channel_address(t, pun::engine::ChannelParam::level), 0.0f, 0.5f, false});
            }
            auto lfo = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
            REQUIRE(engine.set_modulator(0, lfo) == pun::engine::ModResult::ok);
            run(10);
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                CHECK(engine.reset_track(t));
                run(1);
            }
            run(10);
            CHECK(engine.modulation().assignments().empty());
        }
        CHECK(log.total() == 0);
        for (const float v : left) {
            REQUIRE(std::isfinite(v));
        }
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}
