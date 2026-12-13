// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// DUPLICATE a track (issue #232, ADR 0268): Engine::duplicate_track copies
// the sound, the MIDI FX and TRACK FX chains, the channel, the input source
// and monitor into another track, every clip of the original's as an
// independent clip, the modulation assignments retargeted (as many as
// fit); the copy starts MUTED and, if the original plays, plays its copy of
// the clip in sync. Refusals, and the audio thread's part under the guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::size_t src = 2;
constexpr std::size_t dst = 9;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void settle(Engine& engine)
{
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
}

void render(Engine& engine, std::int64_t frames)
{
    std::vector<float> l(block), r(block);
    float* out[] = {l.data(), r.data()};
    for (std::int64_t done = 0; done < frames; done += block) {
        engine.render(out, 2, block);
        Event e;
        while (engine.pop_event(e)) { // the queue never fills
        }
    }
}

void publish(Engine& engine, std::size_t track, const SamplerZone& zone)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = zone;
    engine.publish(track, std::move(s));
}

// A sound with A an oscillator and B a sample, every shared setting away
// from its default.
SamplerZone rich_zone()
{
    SamplerZone z;
    z.osc.wave = OscWave::saw;
    z.osc.oct = -1;
    z.osc.cents = 7.0;
    z.b.sample = pun::test::sine_sample(220.0, rate, 1.0);
    z.b.root_key = 57;
    z.b.fine_tune_cents = -3.0;
    z.amp.attack_seconds = 0.004;
    z.amp.decay_seconds = 0.25;
    z.amp.sustain_level = 0.625f;
    z.amp.release_seconds = 0.125;
    z.filter.type = FilterType::low_pass;
    z.filter.cutoff_hz = 3100.0;
    z.filter.resonance = 0.375f;
    z.fm.amount = 1.5;
    z.fm.ratio = 2.0;
    z.tape.on = true;
    z.tape.length_seconds = 3.0;
    z.b_offset_semitones = -5;
    z.balance = 0.3125f;
    return z;
}

// An oscillator that plays the same samples for the same notes, whichever
// voice it gets.
SamplerZone osc_zone()
{
    SamplerZone z;
    z.osc.wave = OscWave::saw;
    z.amp.attack_seconds = 0.002;
    z.amp.decay_seconds = 0.1;
    z.amp.sustain_level = 0.5f;
    z.amp.release_seconds = 0.05;
    z.filter.type = FilterType::low_pass;
    z.filter.cutoff_hz = 2400.0;
    return z;
}

ClipContents notes_clip(std::uint8_t pitch, ClipTick first, std::uint32_t bars = 1)
{
    ClipContents c;
    c.beats = bars * 4;
    for (ClipTick t = first; t < c.length_ticks(); t += ticks_per_beat) {
        ClipNote n;
        n.pitch = pitch;
        n.start = t;
        n.length = ticks_per_beat / 2;
        n.velocity = static_cast<std::uint8_t>(80 + (t / ticks_per_beat) % 40);
        c.notes.push_back(n);
        pitch = static_cast<std::uint8_t>(pitch + 3);
    }
    return c;
}

// Two tracks' output (their share of MAIN, after their channels) per
// block, into room made beforehand (the tap runs on the audio thread).
struct Stems {
    static constexpr std::size_t room = std::size_t{1} << 19; // ~11 s
    std::vector<float> src_left;
    std::vector<float> dst_left;
    Stems()
    {
        src_left.reserve(room);
        dst_left.reserve(room);
    }
    static void tap(void* context, std::size_t source, const float* l, const float* /*r*/, std::uint32_t frames,
                    float /*gain*/) noexcept
    {
        auto& s = *static_cast<Stems*>(context);
        std::vector<float>* v = source == src ? &s.src_left : source == dst ? &s.dst_left : nullptr;
        if (v == nullptr || v->size() + frames > room) {
            return;
        }
        if (l != nullptr) {
            v->insert(v->end(), l, l + frames);
        } else {
            v->insert(v->end(), frames, 0.0f);
        }
    }
};

float peak(const std::vector<float>& v, std::size_t from = 0)
{
    float p = 0.0f;
    for (std::size_t i = from; i < v.size(); ++i) {
        p = std::max(p, std::abs(v[i]));
    }
    return p;
}

// Renders until the track plays `clip` (at most two bars).
bool render_until_playing(Engine& engine, std::size_t track, ClipId clip)
{
    for (int i = 0; i < 2 * 4 * 24000 / static_cast<int>(block) + 2; ++i) {
        if (engine.track_clip(track).playing == clip) {
            return true;
        }
        render(engine, block);
    }
    return engine.track_clip(track).playing == clip;
}

} // namespace

TEST_CASE("duplicate_track: the sound, chains, channel, source and monitor are copied", "[duplicate][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish(engine, src, rich_zone());
    REQUIRE(engine.set_track_midi_fx(src, 0, MidiFxType::arp));
    REQUIRE(engine.set_track_midi_fx_param(src, 0, ArpMidiEffect::octaves, 2.0f));
    REQUIRE(engine.set_track_midi_fx(src, 1, MidiFxType::glide));
    REQUIRE(engine.set_track_midi_fx_param(src, 1, GlideMidiEffect::time, 140.0f));
    REQUIRE(engine.set_track_midi_fx_on(src, 0, false));
    REQUIRE(engine.set_track_fx(src, 0, EffectType::distortion));
    REQUIRE(engine.set_track_fx(src, 3, EffectType::delay));
    REQUIRE(engine.set_track_fx_param(src, 3, DelayEffect::feedback, 0.45f));
    REQUIRE(engine.set_track_fx_mix(src, 3, 0.3f));
    REQUIRE(engine.set_track_fx_on(src, 0, false));
    REQUIRE(engine.set_track_fx(src, 7, EffectType::eq));
    REQUIRE(engine.set_track_comp_on(src, true));
    REQUIRE(engine.set_track_comp_param(src, CompParam::threshold, -18.0f));
    REQUIRE(engine.set_track_level(src, -4.5f));
    REQUIRE(engine.set_track_pan(src, 0.25f));
    REQUIRE(engine.set_track_solo(src, true));
    REQUIRE(engine.set_track_cue(src, true));
    REQUIRE(engine.set_track_source(src, TrackSource::stereo(2)));
    REQUIRE(engine.set_track_monitor(src, true));
    REQUIRE(engine.set_take_length(src, 2).fits);
    render(engine, 4 * block);
    settle(engine);

    // dst held something else: none of it stays.
    publish(engine, dst, osc_zone());
    REQUIRE(engine.set_track_fx(dst, 1, EffectType::reverb));
    REQUIRE(engine.set_track_cue(dst, true));
    render(engine, 2 * block);

    const SetTrack sound = engine.capture_track(src);
    const SetChannel channel = engine.capture_channel(src);
    const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
    CHECK(r.ok);
    CHECK(r.error == Engine::DuplicateError::none);
    CHECK(r.clips_copied == 0);
    CHECK(r.playing == no_clip);
    settle(engine);
    render(engine, 4 * block);

    CHECK(engine.capture_track(dst) == sound);
    CHECK(engine.capture_track(src) == sound); // the original is untouched
    SetChannel want = channel;
    want.mute = true;   // starts MUTED
    want.solo = false;  // SOLO isn't copied
    CHECK(engine.capture_channel(dst) == want);
    CHECK(engine.capture_channel(src) == channel);
    CHECK_FALSE(engine.track_cue(dst)); // nor CUE (dst's own went too)
    CHECK(engine.track_cue(src));
    CHECK(engine.track_status(dst).source == TrackSource::stereo(2));
    CHECK(engine.track_status(dst).monitor);
    CHECK(engine.take_length(dst) == 2);
    // Each slot got its own effect, with the settings.
    const FxChainStatus fx = engine.track_fx(dst);
    CHECK(fx.slots[3].type == EffectType::delay);
    // The audio of B is the same sample in memory (not copied).
    CHECK(engine.capture_track(dst).b.audio == sound.b.audio);
}

TEST_CASE("duplicate_track: every scene's clip becomes an independent clip", "[duplicate][engine][clips]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish(engine, src, osc_zone());
    ClipStore& store = engine.clip_store();
    const ClipId a = store.create(notes_clip(60, 0));
    const ClipId b = store.create(notes_clip(48, ticks_per_beat, 2));
    const ClipId other = store.create(notes_clip(72, 0));
    REQUIRE(engine.set_clip_linked(a, true)); // a LINKED original: its copy is still its own
    SceneContents s1;
    s1.slots.assign(engine.track_count(), no_clip);
    s1.slots[src] = a;
    s1.slots[0] = other;
    SceneContents s2 = s1;
    s2.slots[0] = no_clip;
    SceneContents s3 = s1;
    s3.slots[src] = b;
    SceneContents s4 = s1;
    s4.slots[src] = no_clip;
    const SceneId id1 = engine.create_scene(s1);
    const SceneId id2 = engine.create_scene(s2);
    const SceneId id3 = engine.create_scene(s3);
    const SceneId id4 = engine.create_scene(s4);
    render(engine, block);

    const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
    REQUIRE(r.ok);
    CHECK(r.clips_copied == 2);
    CHECK(r.scene_slots == 3);
    const auto slot = [&](SceneId s, std::size_t t) { return engine.scene_store().get(s)->slot(t); };
    const ClipId a2 = slot(id1, dst);
    const ClipId b2 = slot(id3, dst);
    CHECK(slot(id2, dst) == a2); // two of src's slots sharing a clip share its copy
    CHECK(slot(id4, dst) == no_clip);
    REQUIRE(a2 != no_clip);
    REQUIRE(b2 != no_clip);
    CHECK(a2 != a);
    CHECK(b2 != b);
    CHECK(a2 != b2);
    // The originals' slots and the other track's are as they were.
    CHECK(slot(id1, src) == a);
    CHECK(slot(id3, src) == b);
    CHECK(slot(id1, 0) == other);
    // The same notes, a copy's name, not LINKED, no undo history of its own.
    const auto copy_a = store.get(a2);
    const auto copy_b = store.get(b2);
    CHECK(copy_a->notes().size() == store.get(a)->notes().size());
    CHECK(std::equal(copy_a->notes().begin(), copy_a->notes().end(), store.get(a)->notes().begin()));
    CHECK(copy_b->contents().notes == store.get(b)->contents().notes);
    CHECK(copy_b->contents().beats == 8);
    CHECK(copy_a->name() == store.get(a)->name() + " 2");
    CHECK(copy_b->name() == store.get(b)->name() + " 2");
    CHECK_FALSE(engine.clip_linked(a2));
    CHECK(engine.clip_linked(a));
    CHECK(engine.clip_history().undo_count(a2) == 0);

    // Editing one never changes the other, either way round.
    ClipContents edited = copy_a->contents();
    edited.notes.pop_back();
    const ClipEditResult e1 = engine.edit_clip_contents(a2, edited);
    CHECK(e1.clip == a2);
    CHECK(store.get(a2)->notes().size() + 1 == store.get(a)->notes().size());
    ClipContents edited_b = store.get(b)->contents();
    edited_b.notes.clear();
    (void)engine.edit_clip_contents(b, edited_b); // the original itself (no track)
    CHECK(store.get(b)->notes().empty());
    CHECK(store.get(b2)->contents().notes == copy_b->contents().notes);
    CHECK_FALSE(store.get(b2)->notes().empty());
}

TEST_CASE("duplicate_track: modulation is retargeted while slots last", "[duplicate][engine][modulation]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish(engine, src, osc_zone());
    REQUIRE(engine.set_track_fx(src, 2, EffectType::delay));
    for (std::size_t m = 0; m < modulator_count; ++m) {
        REQUIRE(engine.set_modulator(m, default_modulator_settings(ModType::lfo)) == ModResult::ok);
    }
    const ModAssignment level{0, channel_address(src, ChannelParam::level), 0.0f, -0.5f, false};
    const ModAssignment cutoff{1, sound_address(src, SoundParam::cutoff), -0.25f, 0.5f, false};
    const ModAssignment fx{2, track_fx_address(src, 2, DelayEffect::feedback), 0.0f, 0.3f, false};
    const ModAssignment sel{3, channel_address(src, ChannelParam::pan), 0.0f, 0.4f, true}; // SEL: not src's
    const ModAssignment elsewhere{4, channel_address(5, ChannelParam::level), 0.0f, 0.2f, false};
    for (const ModAssignment& a : {level, cutoff, fx, sel, elsewhere}) {
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    }
    render(engine, block);

    SECTION("every one fits")
    {
        const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
        CHECK(r.ok);
        CHECK(r.mod_copied == 3);
        CHECK(r.mod_dropped.empty());
        const std::span<const ModAssignment> list = engine.modulation().assignments();
        CHECK(list.size() == 8);
        for (ModAssignment a : {level, cutoff, fx}) {
            CHECK(std::find(list.begin(), list.end(), a) != list.end()); // the original's stay
            a.target.track = static_cast<std::uint8_t>(dst);
            CHECK(std::find(list.begin(), list.end(), a) != list.end());
        }
        for (ModAssignment a : {sel, elsewhere}) {
            a.target.track = static_cast<std::uint8_t>(dst);
            CHECK(std::find(list.begin(), list.end(), a) == list.end());
        }
        render(engine, 4 * block);
        CHECK(engine.modulation().assignments().size() == 8);
    }
    SECTION("the 256 run out: the rest are reported")
    {
        // Fill the table to 254 with assignments to other tracks' channels.
        const auto count = [&] { return engine.modulation().assignments().size(); };
        for (std::size_t t = 0; t < engine.track_count() && count() < mod_assignment_capacity - 2; ++t) {
            if (t == src || t == dst || t == 5) {
                continue;
            }
            for (std::size_t m = 0; m < modulator_count && count() < mod_assignment_capacity - 2; ++m) {
                for (const ChannelParam p : {ChannelParam::level, ChannelParam::pan}) {
                    if (count() < mod_assignment_capacity - 2) {
                        const ModAssignment a{static_cast<std::uint8_t>(m), channel_address(t, p), 0.0f, 0.1f, false};
                        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
                    }
                }
            }
            render(engine, block);
        }
        REQUIRE(engine.modulation().assignments().size() == mod_assignment_capacity - 2);
        const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
        CHECK(r.ok);
        CHECK(r.mod_copied == 2);
        REQUIRE(r.mod_dropped.size() == 1);
        CHECK(r.mod_dropped[0] == fx); // in the table's order: the last of src's, as it is (targeting src)
        CHECK(engine.modulation().assignments().size() == mod_assignment_capacity);
    }
}

TEST_CASE("duplicate_track: the copy starts muted, in sync with the original", "[duplicate][engine][clips]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    Stems stems;
    engine.set_stem_tap(StemTap{&Stems::tap, &stems});
    publish(engine, src, osc_zone());
    REQUIRE(engine.set_track_fx(src, 0, EffectType::distortion));
    REQUIRE(engine.set_track_fx(src, 1, EffectType::delay));
    REQUIRE(engine.set_track_comp_on(src, true));
    REQUIRE(engine.set_track_pan(src, -0.3f));
    // Notes from the clip's second beat on: none sounds when dst joins.
    const ClipId clip = engine.clip_store().create(notes_clip(55, ticks_per_beat));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(src, clip));
    REQUIRE(render_until_playing(engine, src, clip));
    REQUIRE(engine.track_clip(src).origin_beat <= engine.transport_beat_position());

    const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
    REQUIRE(r.ok);
    CHECK(r.clips_copied == 1);
    REQUIRE(r.playing != no_clip);
    render(engine, block);
    // dst plays its copy from where src is, muted.
    CHECK(engine.track_clip(dst).playing == r.playing);
    CHECK(engine.track_clip(dst).origin_beat == engine.track_clip(src).origin_beat);
    CHECK(engine.capture_channel(dst).mute);

    SECTION("muted: nothing of it is heard")
    {
        const std::size_t from = stems.dst_left.size();
        render(engine, 4 * 24000); // two bars: every note of the clip, twice
        CHECK(peak(stems.src_left, from) > 0.05f);
        CHECK(peak(stems.dst_left, from) == 0.0f);
    }
    SECTION("unmuted: it plays what src plays, sample for sample")
    {
        REQUIRE(engine.set_track_mute(dst, false));
        render(engine, 16 * block); // the unmute's ramp (20 ms) ends before the clip's first note
        const std::size_t from = stems.dst_left.size();
        render(engine, 4 * 24000); // two bars
        REQUIRE(stems.dst_left.size() == stems.src_left.size());
        CHECK(peak(stems.src_left, from) > 0.05f);
        float diff = 0.0f;
        for (std::size_t i = from; i < stems.src_left.size(); ++i) {
            diff = std::max(diff, std::abs(stems.src_left[i] - stems.dst_left[i]));
        }
        CHECK(diff == 0.0f);
    }
    SECTION("src stops: dst plays on until stopped itself")
    {
        REQUIRE(engine.stop_clip(src));
        render(engine, block);
        CHECK(engine.track_clip(src).playing == no_clip);
        CHECK(engine.track_clip(dst).playing == r.playing);
    }
}

TEST_CASE("duplicate_track: a launch waiting on src waits on dst", "[duplicate][engine][clips]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish(engine, src, osc_zone());
    const ClipId first = engine.clip_store().create(notes_clip(55, 0));
    const ClipId next = engine.clip_store().create(notes_clip(60, 0));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(src, first));
    REQUIRE(render_until_playing(engine, src, first));
    render(engine, 4 * block);
    REQUIRE(engine.launch_clip(src, next, LaunchQuantize::bar));
    render(engine, block);
    REQUIRE(engine.track_clip(src).pending == next);

    const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst);
    REQUIRE(r.ok);
    CHECK(r.clips_copied == 2);
    render(engine, block);
    const TrackClip d = engine.track_clip(dst);
    CHECK(d.playing == r.playing);
    REQUIRE(d.pending != no_clip);
    CHECK(d.pending != next);
    CHECK(engine.clip_store().get(d.pending)->contents().notes == engine.clip_store().get(next)->contents().notes);
    // At the bar line both move on together.
    REQUIRE(render_until_playing(engine, src, next));
    CHECK(engine.track_clip(dst).playing == d.pending);
    CHECK(engine.track_clip(dst).origin_beat == engine.track_clip(src).origin_beat);
}

TEST_CASE("duplicate_track: refusals change nothing", "[duplicate][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    publish(engine, src, osc_zone());
    const std::size_t n = engine.track_count();
    const auto refused = [&](std::size_t s, std::size_t d, Engine::DuplicateError e) {
        const SetTrack before = engine.capture_track(d < n ? d : 0);
        const Engine::DuplicateTrackResult r = engine.duplicate_track(s, d);
        CHECK_FALSE(r.ok);
        CHECK(r.error == e);
        CHECK(engine.capture_track(d < n ? d : 0) == before);
    };
    refused(src, n, Engine::DuplicateError::out_of_range);
    refused(n, dst, Engine::DuplicateError::out_of_range);
    refused(src, src, Engine::DuplicateError::same_track);

    // dst with a REC pass armed isn't free.
    REQUIRE(engine.press_rec(dst));
    render(engine, block);
    REQUIRE(engine.rec_status(dst).phase != RecPhase::idle);
    refused(src, dst, Engine::DuplicateError::dst_recording);
    // Into another track it goes.
    const Engine::DuplicateTrackResult r = engine.duplicate_track(src, dst + 1);
    CHECK(r.ok);
    CHECK(engine.capture_track(dst + 1) == engine.capture_track(src));
}

TEST_CASE("duplicate_track: duplicating while every track plays doesn't allocate or lock",
          "[duplicate][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        const std::size_t half = engine.track_count() / 2;
        std::vector<ClipId> clips;
        for (std::size_t t = 0; t < half; ++t) {
            publish(engine, t, osc_zone());
            REQUIRE(engine.set_track_fx(t, 0, EffectType::delay));
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::arp));
            clips.push_back(engine.clip_store().create(notes_clip(static_cast<std::uint8_t>(48 + t), 0)));
            REQUIRE(engine.assign_modulation(
                        ModAssignment{static_cast<std::uint8_t>(t), channel_address(t, ChannelParam::level), 0.0f,
                                      -0.3f, false}) == ModResult::ok);
        }
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        for (std::size_t t = 0; t < half; ++t) {
            REQUIRE(engine.launch_clip(t, clips[t], t % 2 == 0 ? LaunchQuantize::immediate : LaunchQuantize::bar));
        }
        render(engine, 24000);
        for (int round = 0; round < 6; ++round) {
            for (std::size_t t = 0; t < half; ++t) {
                const Engine::DuplicateTrackResult r = engine.duplicate_track(t, half + t);
                REQUIRE(r.ok);
                if (round % 2 == 1) {
                    (void)engine.set_track_mute(half + t, false);
                }
                if (round == 3 && t % 3 == 0) {
                    REQUIRE(engine.launch_clip(t, clips[(t + 1) % half], LaunchQuantize::beat));
                }
                render(engine, block);
            }
            render(engine, 12000);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
