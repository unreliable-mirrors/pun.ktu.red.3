// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SEL (issue #118, ADR 0064, 0135, 0146): a SEL target follows the selected
// track, by slot, in the per-track domains (sound, MIDI FX, TRACK FX,
// channel, track compressor); the global domains ignore it. A note-driven
// source's note_track can be SEL (mod_note_track_selected). The selection
// is taken once per block, at its start: a change is heard from the first
// frame of the next block, as a pinned assignment moved there would be.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/track_channel.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

// ---- The matrix alone --------------------------------------------------------

struct NoteAt {
    std::int64_t frame = 0; // absolute
    std::uint32_t track = 0;
    std::uint8_t pitch = 60;
    float velocity = 1.0f;
    bool on = true;
};

ModRequest set_modulator(std::uint8_t m, const ModulatorSettings& s)
{
    ModRequest r;
    r.op = ModOp::set_modulator;
    r.modulator = m;
    r.settings = s;
    return r;
}

ModRequest assign(std::uint8_t m, const ModAddress& target, float depth, bool sel)
{
    ModRequest r;
    r.op = ModOp::assign;
    r.modulator = m;
    r.assignment.modulator = m;
    r.assignment.target = target;
    r.assignment.from = 0.0f;
    r.assignment.to = depth;
    r.assignment.follow_selected = sel;
    return r;
}

ModulatorSettings macro(float value)
{
    ModulatorSettings s = default_modulator_settings(ModType::macro);
    s.values[static_cast<std::size_t>(MacroSetting::value)] = value;
    s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
    return s;
}

template <class E>
void set(ModulatorSettings& s, E setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

// Three tracks; M1 read through a pinned UNI depth-1 assignment on track 2's
// Pan (nothing else there), so its offsets are M1's output.
struct Rig {
    ModMatrix matrix;
    std::size_t probe = 0;
    std::int64_t frame = 0;
    std::int64_t switched = -1; // the first block start on the second selection

    explicit Rig(const ModulatorSettings& m1)
    {
        matrix.init(3);
        ModBank bank;
        const ModParamIndex index(3);
        REQUIRE(bank.apply(set_modulator(0, m1), index) == ModResult::ok);
        REQUIRE(bank.apply(assign(0, channel_address(2, ChannelParam::pan), 1.0f, false), index) == ModResult::ok);
        matrix.prepare(rate, 512, bank);
        probe = matrix.index().channel(2, ChannelParam::pan);
    }

    // Renders `total` frames in blocks of `sizes` (cycled), the notes and
    // pressures at their frames; the selection is `first` for blocks
    // starting before `at`, then `second`. Each sub-block's value.
    std::vector<float> run(std::int64_t total, const std::vector<std::uint32_t>& sizes, const std::vector<NoteAt>& notes,
                           std::size_t first, std::size_t second, std::int64_t at,
                           const std::vector<std::pair<std::int64_t, std::uint32_t>>& pressures = {})
    {
        std::vector<float> out;
        const std::int64_t end = frame + total;
        std::size_t next_note = 0;
        std::size_t next_pressure = 0;
        for (std::size_t b = 0; frame < end; ++b) {
            const auto frames = static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[b % sizes.size()], end - frame));
            const bool later = frame >= at;
            if (later && switched < 0) {
                switched = frame;
            }
            matrix.begin_block(frames, later ? second : first);
            GridState g;
            g.tempo_bpm = g.next_tempo_bpm = 120.0;
            g.beat_position = static_cast<double>(frame) * 2.0 / rate;
            matrix.set_time(0, g);
            while (next_pressure < pressures.size() && pressures[next_pressure].first < frame + frames) {
                const auto f = static_cast<std::uint32_t>(pressures[next_pressure].first - frame);
                matrix.advance(f);
                matrix.pressure(pressures[next_pressure++].second, 0.5f, f);
            }
            while (next_note < notes.size() && notes[next_note].frame < frame + frames) {
                const NoteAt& n = notes[next_note++];
                const auto f = static_cast<std::uint32_t>(n.frame - frame);
                matrix.advance(f);
                matrix.note(ModNote{n.track, n.pitch, n.velocity, n.on}, f);
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(probe);
            REQUIRE(o != nullptr);
            out.insert(out.end(), o, o + matrix.sub_blocks());
            matrix.end_block();
            frame += frames;
        }
        return out;
    }
};

const std::vector<std::vector<std::uint32_t>> block_sizes{{512}, {77}, {32, 500, 13, 128}};

// The value of the sub-block holding absolute frame `frame` in a Rig::run
// result rendered in blocks of `sizes`.
float value_at(const std::vector<float>& got, const std::vector<std::uint32_t>& sizes, std::int64_t frame)
{
    std::size_t k = 0;
    std::int64_t f = 0;
    for (std::size_t b = 0; f + sizes[b % sizes.size()] <= frame; ++b) {
        const std::uint32_t n = sizes[b % sizes.size()];
        k += (n + mod_sub_block - 1) / mod_sub_block;
        f += n;
    }
    return got[k + static_cast<std::size_t>(frame - f) / mod_sub_block];
}

// ---- Through the engine -----------------------------------------------------

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60, pun::test::instant_envelope(), 0.0,
                                       1.0f);
}

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

void render(Engine& engine, Stereo& out, std::size_t blocks, std::uint32_t frames)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.left.size();
        out.left.resize(at + frames);
        out.right.resize(at + frames);
        float* outputs[] = {out.left.data() + at, out.right.data() + at};
        engine.render(nullptr, 0, outputs, 2, frames);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

// Track 0 plays DC 0.5, track 1 DC 0.25 (both at 0 dB, centred), the returns
// pass through and the limiter is off: MAIN = 0.5 x gain 0 + 0.25 x gain 1.
std::unique_ptr<Engine> two_tracks()
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_delay_on(false);
    engine->set_return_reverb_on(false);
    engine->set_master_limit_on(false);
    engine->prepare(rate, 512);
    engine->publish(0, dc_instrument(0.5f));
    engine->publish(1, dc_instrument(0.25f));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    return engine;
}

ModAssignment channel(std::uint8_t m, std::size_t track, ChannelParam p, float depth, bool sel)
{
    ModAssignment a;
    a.modulator = m;
    a.target = channel_address(track, p);
    a.from = 0.0f;
    a.to = depth;
    a.follow_selected = sel;
    return a;
}

} // namespace

TEST_CASE("sel: a SEL target follows the selection by slot in the per-track domains; the global ones ignore it",
          "[modulation][sel]")
{
    ModMatrix matrix;
    matrix.init(3);
    ModBank bank;
    const ModParamIndex index(3);
    REQUIRE(bank.apply(set_modulator(0, macro(1.0f)), index) == ModResult::ok);
    REQUIRE(bank.apply(set_modulator(1, macro(0.5f)), index) == ModResult::ok);
    // Every SEL target is stored with track 0 (where it was assigned); the
    // selection replaces the track only.
    REQUIRE(bank.apply(assign(0, channel_address(0, ChannelParam::level), 0.5f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, sound_address(0, SoundParam::cutoff), 0.25f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, track_fx_address(0, 1, 2), 0.125f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, midi_fx_address(0, 1, 0), 0.0625f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, track_comp_address(0, 0), 0.375f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, return_address(0, return_level_param), 0.3f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, master_address(0, 0), 0.2f, true), index) == ModResult::ok);
    REQUIRE(bank.apply(assign(0, modulator_setting_address(1, 0), 0.1f, true), index) == ModResult::ok);
    // A pinned one beside it stays on its track.
    REQUIRE(bank.apply(assign(0, channel_address(0, ChannelParam::pan), 0.7f, false), index) == ModResult::ok);
    matrix.prepare(rate, 512, bank);
    const ModParamIndex& ix = matrix.index();

    for (const std::size_t selected : {std::size_t{0}, std::size_t{2}, std::size_t{1}, std::size_t{0}}) {
        matrix.begin_block(128, selected);
        matrix.advance(128);
        for (std::size_t t = 0; t < 3; ++t) {
            const bool on = t == selected;
            const auto check = [&](std::size_t dense, float depth) {
                const float* o = matrix.offsets(dense);
                if (on) {
                    REQUIRE(o != nullptr);
                    CHECK(o[0] == depth);
                    CHECK(o[3] == depth);
                } else {
                    CHECK(o == nullptr);
                }
            };
            check(ix.channel(t, ChannelParam::level), 0.5f);
            check(ix.sound(t, SoundParam::cutoff), 0.25f);
            check(ix.track_fx(t, 1, 2), 0.125f);
            check(ix.midi_fx(t, 1, 0), 0.0625f);
            check(ix.track_comp(t, 0), 0.375f);
            // The same slot and parameter only.
            CHECK(matrix.offsets(ix.track_fx(t, 0, 2)) == nullptr);
            CHECK(matrix.offsets(ix.track_fx(t, 1, 1)) == nullptr);
            CHECK(matrix.offsets(ix.sound(t, SoundParam::resonance)) == nullptr);
            // Pinned: track 0 whatever is selected.
            const float* pan = matrix.offsets(ix.channel(t, ChannelParam::pan));
            if (t == 0) {
                REQUIRE(pan != nullptr);
                CHECK(pan[0] == 0.7f);
            } else {
                CHECK(pan == nullptr);
            }
        }
        // Global: as assigned, whatever is selected.
        const float* ret = matrix.offsets(ix.returns(0, return_level_param));
        const float* master = matrix.offsets(ix.master(0, 0));
        const float* setting = matrix.offsets(ix.modulator(1, 0));
        REQUIRE(ret != nullptr);
        REQUIRE(master != nullptr);
        REQUIRE(setting != nullptr);
        CHECK(ret[0] == 0.3f);
        CHECK(master[0] == 0.2f);
        CHECK(setting[0] == 0.1f);
        CHECK(matrix.offsets(ix.returns(1, return_level_param)) == nullptr);
        matrix.end_block();
    }
}

TEST_CASE("sel: a SEL Level follows a selection change; the old track glides back to its base", "[modulation][sel][engine]")
{
    // M1 at 1 pulls the selected track's Level to the bottom (-inf).
    auto e = two_tracks();
    REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
    REQUIRE(e->assign_modulation(channel(0, 0, ChannelParam::level, -1.0f, true)) == ModResult::ok);
    REQUIRE(e->select_track(0));
    Stereo out;
    render(*e, out, 20, 128);
    CHECK(out.left.back() == Approx(0.25f).epsilon(1e-6)); // track 1 alone
    CHECK(out.right.back() == Approx(0.25f).epsilon(1e-6));

    // Track 1 selected: track 0 glides back to 0 dB, track 1 down to silence,
    // each through the channel's 20 ms smoothing (no jump).
    REQUIRE(e->select_track(1));
    const std::size_t from = out.left.size();
    render(*e, out, 20, 128);
    float worst = 0.0f;
    for (std::size_t i = from; i < out.left.size(); ++i) {
        worst = std::max(worst, std::abs(out.left[i] - out.left[i - 1]));
    }
    CHECK(worst < 0.01f); // 0.75 of change over 960 frames would be ~0.0008 a frame
    CHECK(out.left[from + 480] > 0.25f);                  // under way
    CHECK(out.left.back() == Approx(0.5f).epsilon(1e-6)); // track 0 alone, at its base

    // Removing the assignment gives both bases back.
    REQUIRE(e->remove_modulation(0, channel_address(0, ChannelParam::level), true) == ModResult::ok);
    render(*e, out, 20, 128);
    CHECK(out.left.back() == Approx(0.75f).epsilon(1e-6));
}

TEST_CASE("sel: a selection change is heard from the next block's first frame, as a pinned assignment moved there, "
          "at any block size",
          "[modulation][sel][engine]")
{
    const std::vector<std::vector<std::uint32_t>> splits{{512}, {77}, {32, 500, 13, 128}};
    for (const auto& sizes : splits) {
        // An LFO on Level and on Pan: SEL in one engine, pinned and moved in the other.
        ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
        set(lfo, LfoSetting::rate_mode, static_cast<float>(LfoRateMode::free));
        set(lfo, LfoSetting::free_hz, 7.0f);
        auto sel = two_tracks();
        auto pinned = two_tracks();
        for (Engine* x : {sel.get(), pinned.get()}) {
            REQUIRE(x->set_modulator(0, lfo) == ModResult::ok);
            REQUIRE(x->select_track(0));
        }
        REQUIRE(sel->assign_modulation(channel(0, 0, ChannelParam::level, 0.4f, true)) == ModResult::ok);
        REQUIRE(sel->assign_modulation(channel(0, 0, ChannelParam::pan, -0.3f, true)) == ModResult::ok);
        REQUIRE(pinned->assign_modulation(channel(0, 0, ChannelParam::level, 0.4f, false)) == ModResult::ok);
        REQUIRE(pinned->assign_modulation(channel(0, 0, ChannelParam::pan, -0.3f, false)) == ModResult::ok);
        Stereo a;
        Stereo b;
        std::size_t block = 0;
        const auto step = [&](std::size_t blocks) {
            for (std::size_t i = 0; i < blocks; ++i, ++block) {
                const std::uint32_t n = sizes[block % sizes.size()];
                render(*sel, a, 1, n);
                render(*pinned, b, 1, n);
            }
        };
        step(40);
        // The selection moves to track 1; the pinned pair moves there at the
        // same block's start.
        REQUIRE(sel->select_track(1));
        REQUIRE(pinned->remove_modulation(0, channel_address(0, ChannelParam::level)) == ModResult::ok);
        REQUIRE(pinned->remove_modulation(0, channel_address(0, ChannelParam::pan)) == ModResult::ok);
        REQUIRE(pinned->assign_modulation(channel(0, 1, ChannelParam::level, 0.4f, false)) == ModResult::ok);
        REQUIRE(pinned->assign_modulation(channel(0, 1, ChannelParam::pan, -0.3f, false)) == ModResult::ok);
        step(40);
        // The selection itself changes nothing without a SEL assignment.
        REQUIRE(pinned->select_track(0));
        step(10);
        CHECK(a.left == b.left);
        CHECK(a.right == b.right);
        CHECK(a.left.back() != a.left[a.left.size() - 300]); // it moves
    }
}

TEST_CASE("sel: rendering is unchanged by the selection without SEL assignments", "[modulation][sel][engine]")
{
    // An LFO on track 0's Level, pinned, a NOTE and an ENV on fixed tracks;
    // one engine's selection moves about, the other's stays.
    ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
    set(lfo, LfoSetting::rate_mode, static_cast<float>(LfoRateMode::free));
    set(lfo, LfoSetting::free_hz, 3.0f);
    ModulatorSettings env = default_modulator_settings(ModType::env);
    set(env, EnvSetting::note_track, 1.0f);
    auto a = two_tracks();
    auto b = two_tracks();
    for (Engine* x : {a.get(), b.get()}) {
        REQUIRE(x->set_modulator(0, lfo) == ModResult::ok);
        REQUIRE(x->set_modulator(1, env) == ModResult::ok);
        REQUIRE(x->assign_modulation(channel(0, 0, ChannelParam::level, 0.4f, false)) == ModResult::ok);
        REQUIRE(x->assign_modulation(channel(1, 0, ChannelParam::pan, 0.4f, false)) == ModResult::ok);
    }
    Stereo oa;
    Stereo ob;
    for (int round = 0; round < 12; ++round) {
        REQUIRE(b->select_track(static_cast<std::size_t>(round % 3)));
        if (round == 4) {
            for (Engine* x : {a.get(), b.get()}) {
                REQUIRE(x->push_command(Command::make_note_on(60, 0.8f, 0, 1)));
            }
        }
        render(*a, oa, 3, 77);
        render(*b, ob, 3, 77);
    }
    CHECK(oa.left == ob.left);
    CHECK(oa.right == ob.right);
}

TEST_CASE("sel: an ENV on SEL hears the selected track's notes; a selection change releases it",
          "[modulation][sel][env]")
{
    ModulatorSettings s = default_modulator_settings(ModType::env);
    set(s, EnvSetting::attack_ms, 10.0f);
    set(s, EnvSetting::decay_ms, 100.0f);
    set(s, EnvSetting::sustain, 0.5f);
    set(s, EnvSetting::release_ms, 50.0f);
    for (const auto& sizes : block_sizes) {
        // SEL: track 0, then track 1 from the first block at or after 4096.
        ModulatorSettings sel = s;
        set(sel, EnvSetting::note_track, static_cast<float>(mod_note_track_selected));
        Rig a(sel);
        const std::vector<float> got = a.run(16000, sizes,
                                             {{100, 0}, {1000, 1, 62}, {6000, 0, 60, 0.0f, false}, {9000, 1, 64}},
                                             0, 1, 4096);
        // The same with track 0 pinned: its note let go where the selection
        // moved, the new track's note on track 0.
        const std::int64_t at = a.switched;
        Rig b(s);
        const std::vector<float> want =
            b.run(16000, sizes, {{100, 0}, {1000, 1, 62}, {at, 0, 60, 0.0f, false}, {9000, 0, 64}}, 0, 0, 0);
        CHECK(got == want);
        // Held before, released after, triggered again by track 1.
        CHECK(value_at(got, sizes, 4000) == Approx(0.51f).margin(0.01f)); // near the sustain
        CHECK(value_at(got, sizes, at + 2600) == 0.0f); // released over 50 ms
        CHECK(value_at(got, sizes, 9000 + 600) > 0.5f);
    }
}

TEST_CASE("sel: a NOTE on SEL follows the selected track's notes; HOLD keeps, FALL falls on a selection change",
          "[modulation][sel][note]")
{
    const auto release = GENERATE(NoteRelease::hold, NoteRelease::fall);
    ModulatorSettings s = default_modulator_settings(ModType::note);
    set(s, NoteSetting::release, static_cast<float>(release));
    set(s, NoteSetting::glide_ms, 5.0f);
    for (const auto& sizes : block_sizes) {
        ModulatorSettings sel = s;
        set(sel, NoteSetting::note_track, static_cast<float>(mod_note_track_selected));
        Rig a(sel);
        const std::vector<float> got = a.run(
            16000, sizes,
            {{100, 0, 60, 0.8f}, {200, 0, 62, 0.6f}, {1000, 1, 64, 0.2f}, {6000, 0, 62, 0.0f, false}, {9000, 1, 64, 0.4f}},
            0, 1, 4096);
        const std::int64_t at = a.switched;
        Rig b(s);
        const std::vector<float> want = b.run(16000, sizes,
                                              {{100, 0, 60, 0.8f},
                                               {200, 0, 62, 0.6f},
                                               {1000, 1, 64, 0.2f},
                                               {at, 0, 60, 0.0f, false},
                                               {at, 0, 62, 0.0f, false},
                                               {9000, 0, 64, 0.4f}},
                                              0, 0, 0);
        CHECK(got == want);
        // The latest held (0.6) before; then HOLD keeps it or FALL lands on 0;
        // then track 1's note.
        CHECK(value_at(got, sizes, 4000) == Approx(0.6f).margin(1e-5));
        CHECK(value_at(got, sizes, at + 2000) == Approx(release == NoteRelease::hold ? 0.6f : 0.0f).margin(1e-5));
        CHECK(value_at(got, sizes, 12000) == Approx(0.4f).margin(1e-5));
    }
}

TEST_CASE("sel: a NOTE on SEL AFTERTOUCH glides to the new track's pressure", "[modulation][sel][note]")
{
    ModulatorSettings s = default_modulator_settings(ModType::note);
    set(s, NoteSetting::source, static_cast<float>(NoteSource::aftertouch));
    set(s, NoteSetting::glide_ms, 10.0f);
    set(s, NoteSetting::note_track, static_cast<float>(mod_note_track_selected));
    Rig a(s);
    // Pressure on track 1 only, while track 0 is selected: 0 until the switch.
    const std::vector<float> got = a.run(8192, {128}, {}, 0, 1, 4096, {{50, 1}});
    CHECK(got[4096 / mod_sub_block - 1] == 0.0f);
    CHECK(got[4096 / mod_sub_block + 2] > 0.0f);  // gliding
    CHECK(got[4096 / mod_sub_block + 2] < 0.5f);
    CHECK(got.back() == Approx(note_window(0.5f * note_window_max, 0.0f, 127.0f)));
}

TEST_CASE("sel: an LFO NOTE retrigger and a RANDOM NOTE on SEL hear the selected track only", "[modulation][sel]")
{
    const auto type = GENERATE(ModType::lfo, ModType::random);
    ModulatorSettings s = default_modulator_settings(type);
    if (type == ModType::lfo) {
        set(s, LfoSetting::rate_mode, static_cast<float>(LfoRateMode::free));
        set(s, LfoSetting::free_hz, 5.0f);
        set(s, LfoSetting::retrigger, static_cast<float>(LfoRetrigger::note));
    } else {
        set(s, RandomSetting::trigger, static_cast<float>(RandomTrigger::note));
        set(s, RandomSetting::smoothing_ms, 3.0f);
    }
    for (const auto& sizes : block_sizes) {
        ModulatorSettings sel = s;
        set(sel, type == ModType::lfo ? static_cast<std::size_t>(LfoSetting::note_track)
                                      : static_cast<std::size_t>(RandomSetting::note_track),
            static_cast<float>(mod_note_track_selected));
        Rig a(sel);
        const std::vector<float> got =
            a.run(12000, sizes, {{1000, 0}, {2000, 1}, {5000, 0}, {6000, 1}, {9000, 1}}, 0, 1, 4096);
        // Pinned on track 0 with the notes SEL heard (the count goes on).
        Rig b(s);
        const std::vector<float> want = b.run(12000, sizes, {{1000, 0}, {6000, 0}, {9000, 0}}, 0, 0, 0);
        CHECK(got == want);
    }
}

TEST_CASE("sel: SEL targets and SEL notes followed while rendering do not allocate or lock",
          "[modulation][sel][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        engine.publish(1, dc_instrument(0.25f));
        ModulatorSettings env = default_modulator_settings(ModType::env);
        set(env, EnvSetting::note_track, static_cast<float>(mod_note_track_selected));
        ModulatorSettings note = default_modulator_settings(ModType::note);
        set(note, NoteSetting::note_track, static_cast<float>(mod_note_track_selected));
        set(note, NoteSetting::glide_ms, 20.0f);
        ModulatorSettings rnd = default_modulator_settings(ModType::random);
        set(rnd, RandomSetting::trigger, static_cast<float>(RandomTrigger::note));
        set(rnd, RandomSetting::note_track, static_cast<float>(mod_note_track_selected));
        REQUIRE(engine.set_modulator(0, env) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, note) == ModResult::ok);
        REQUIRE(engine.set_modulator(2, rnd) == ModResult::ok);
        REQUIRE(engine.assign_modulation(channel(0, 0, ChannelParam::level, -0.5f, true)) == ModResult::ok);
        REQUIRE(engine.assign_modulation(channel(1, 0, ChannelParam::pan, 0.5f, true)) == ModResult::ok);
        ModAssignment cutoff;
        cutoff.modulator = 2;
        cutoff.target = sound_address(0, SoundParam::cutoff);
        cutoff.from = 0.0f;
        cutoff.to = -0.4f;
        cutoff.follow_selected = true;
        REQUIRE(engine.assign_modulation(cutoff) == ModResult::ok);
        for (int round = 0; round < 40; ++round) {
            (void)engine.select_track(static_cast<std::size_t>(round % 3 == 0 ? 1 : 0));
            REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(60 + round % 5), 0.7f)));
            if (round % 2 == 1) {
                REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(60 + (round - 1) % 5))));
            }
            for (int b = 0; b < 3; ++b) {
                std::vector<float> l(512);
                std::vector<float> r(512);
                float* outputs[] = {l.data(), r.data()};
                engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
