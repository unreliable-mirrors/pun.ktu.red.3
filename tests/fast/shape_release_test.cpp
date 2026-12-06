// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Issue #164: SHAPE's Release (the AMP view) through the app's path: the
// zone edited as the tiles edit it (set_shape_value / _choice / _on), the
// view model publishing it, a note played and released at the engine. The
// note fades over the Release time from where the key is released, on a
// loaded file and a take at SPEED 1x, loop off and on, tape off, RESTART
// and RESUME, with A/B, with the filter and its envelope at any setting,
// from a live key, a clip note and the ARP's gate. A note that runs to E
// still ends there (ADR 0134); one released with room after it fades.

#include "support/audio_buffer.hpp"
#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::AmpEnvelope;
using pun::engine::ArpMidiEffect;
using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MidiFxType;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TransportAction;
using pun::test::AudioBuffer;
using pun::ui::ShapeCtl;
using pun::ui::ShapeCtlContext;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t win = 480; // 10 ms

std::shared_ptr<const Sample> sine(std::int64_t frames, double hz)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::int64_t i = 0; i < frames; ++i) {
        v[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / rate));
    }
    return Sample::make_mono(rate, v);
}

// A loaded file: 8 s, SPEED 1x (its source is its sample, as is).
SamplerZone file_zone()
{
    SamplerZone z;
    z.source = sine(8 * 48000, 220.0);
    z.sample = z.source;
    z.root_key = 60;
    return z;
}

// A take as KEEP makes it (engine_take.cpp): SPEED 1x, its tempo stored.
SamplerZone take_zone()
{
    SamplerZone z = file_zone();
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.bars = 4.0;
    return z;
}

// The RMS of the left channel over [from, from + n).
double rms(const AudioBuffer& out, std::int64_t from, std::int64_t n = win)
{
    const auto& c = out.channels[0];
    double sum = 0.0;
    for (std::int64_t i = std::max<std::int64_t>(0, from); i < from + n && i < static_cast<std::int64_t>(c.size()); ++i) {
        sum += static_cast<double>(c[static_cast<std::size_t>(i)]) * c[static_cast<std::size_t>(i)];
    }
    return std::sqrt(sum / static_cast<double>(n));
}

// Seconds after `off` until the 10 ms RMS falls below 1/1000 (-60 dB) of
// its level just before `off`.
double heard_for(const AudioBuffer& out, std::int64_t off)
{
    const double before = rms(out, off - win);
    REQUIRE(before > 0.01);
    const auto size = static_cast<std::int64_t>(out.channels[0].size());
    for (std::int64_t at = off; at + win < size; at += win / 4) {
        if (rms(out, at) < before * 1e-3) {
            return static_cast<double>(at - off) / rate;
        }
    }
    return 1e9;
}

// The level `after` seconds into the release, against the level at the
// key's release (the 10 ms just before it).
double level_after(const AudioBuffer& out, std::int64_t off, double after)
{
    return rms(out, off + static_cast<std::int64_t>(after * rate)) / rms(out, off - win);
}

// An engine and the app's view model, as the app runs them.
struct Rig {
    Engine engine;
    pun::ui::ViewModel model{engine, [this](const Command& c) { return engine.push_command(c); }};
    ShapeCtlContext ctx; // the AMP view

    explicit Rig(pun::engine::EngineConfig config = {}) : engine(manual_workers(config))
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
    }

    // Issue #173: the shaper and the key analyser render on this thread,
    // not their own. On their own, an analysis landed (the sine's A3 as the
    // root) before or during the render depending on the machine's load,
    // and the note's pitch moved with it. Here the root stays the given C3,
    // and each publish is shaped before the render.
    static pun::engine::EngineConfig manual_workers(pun::engine::EngineConfig config)
    {
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        return config;
    }

    // SHAPE's Release tile in the AMP view at `seconds`, then `edit`, published.
    void publish(SamplerZone zone, float seconds, const std::function<SamplerZone(SamplerZone)>& edit = {})
    {
        ctx.env = pun::ui::EnvView::amp;
        zone = pun::ui::set_shape_value(zone, ShapeCtl::release, seconds, ctx);
        REQUIRE(zone.amp.release_seconds == Approx(seconds));
        if (edit) {
            zone = edit(zone);
        }
        REQUIRE(model.publish_zone(0, zone));
        while (engine.render_shape_next()) {
        }
        REQUIRE(engine.track_zone(0)->amp.release_seconds == Approx(seconds));
    }

    AudioBuffer render(std::int64_t frames, pun::test::Script script, std::vector<Event>* events = nullptr)
    {
        pun::test::OfflineRenderOptions o;
        o.script = std::move(script);
        o.events = events;
        return pun::test::render_offline(engine, frames, o);
    }

    // A key held from 0.1 s to 1 s, then 3 s more.
    AudioBuffer key(std::uint8_t note = 60)
    {
        return render(4 * 48000, {{4800, Command::make_note_on(note, 1.0f, 0, 0)},
                                  {48000, Command::make_note_off(note, 0, 0)}});
    }
};

// The release as the envelope draws it: curve(t / R).
void check_fade(const AudioBuffer& out, std::int64_t off, double seconds)
{
    // No step at the release: the first 10 ms after it close to the level before.
    CHECK(level_after(out, off, 0.0) > 0.85);
    CHECK(level_after(out, off, 0.1 * seconds) == Approx(AmpEnvelope::curve(0.1 + 0.005 / seconds)).margin(0.06));
    CHECK(level_after(out, off, 0.5 * seconds) == Approx(AmpEnvelope::curve(0.5 + 0.005 / seconds)).margin(0.03));
    const double t = heard_for(out, off);
    CHECK(t > 0.8 * seconds);
    CHECK(t < seconds + 0.02);
}

} // namespace

TEST_CASE("issue #164: the AMP view's Release fades a released key over its time", "[ui][shape][release]")
{
    using Edit = std::function<SamplerZone(SamplerZone)>;
    const auto on = [](ShapeCtl c, bool v) -> Edit {
        return [c, v](SamplerZone z) { return pun::ui::set_shape_on(z, c, v, ShapeCtlContext{}); };
    };
    const auto choice = [](ShapeCtl c, int i) -> Edit {
        return [c, i](SamplerZone z) { return pun::ui::set_shape_choice(z, c, i, ShapeCtlContext{}); };
    };
    const auto value = [](ShapeCtl c, float v) -> Edit {
        return [c, v](SamplerZone z) {
            ShapeCtlContext f;
            f.env = pun::ui::EnvView::filter;
            return pun::ui::set_shape_value(z, c, v, f);
        };
    };
    const auto all = [](std::vector<Edit> edits) -> Edit {
        return [edits](SamplerZone z) {
            for (const auto& e : edits) {
                z = e(z);
            }
            return z;
        };
    };
    const auto ab = [](SamplerZone z) {
        pun::engine::SamplerSound b;
        b.source = sine(8 * 48000, 330.0);
        b.sample = b.source;
        b.root_key = 60;
        pun::engine::set_sound(z, SoundSlot::b, b);
        z.balance = 0.5f;
        return z;
    };
    const auto lp = [&](float env_oct, float f_attack, float f_sustain, float f_release) {
        return all({choice(ShapeCtl::filter_type, 1), value(ShapeCtl::cutoff, 800.0f), value(ShapeCtl::filter_env, env_oct),
                    value(ShapeCtl::filter_attack, f_attack), value(ShapeCtl::filter_sustain, f_sustain),
                    value(ShapeCtl::filter_release, f_release)});
    };

    struct Case {
        std::string name;
        std::function<SamplerZone()> zone;
        Edit edit;
    };
    const std::vector<Case> cases{
        {"file", file_zone, {}},
        {"take", take_zone, {}},
        {"file, loop", file_zone, on(ShapeCtl::loop_on, true)},
        {"take, loop", take_zone, on(ShapeCtl::loop_on, true)},
        {"tape RESTART", file_zone, on(ShapeCtl::tape_on, true)},
        {"tape RESUME", file_zone, all({on(ShapeCtl::tape_on, true), choice(ShapeCtl::tape_mode, 1)})},
        {"tape RESUME, loop", take_zone,
         all({on(ShapeCtl::tape_on, true), choice(ShapeCtl::tape_mode, 1), on(ShapeCtl::loop_on, true)})},
        {"A/B", [&] { return ab(file_zone()); }, {}},
        {"A/B, loop, tape", [&] { return ab(take_zone()); },
         all({on(ShapeCtl::loop_on, true), on(ShapeCtl::tape_on, true)})},
        {"LP, no envelope", file_zone, lp(0.0f, 0.001f, 0.0f, 0.001f)},
        {"LP, envelope with a 0 release", file_zone, lp(3.0f, 0.001f, 1.0f, 0.001f)},
        {"LP, envelope 0.3 s release", file_zone, lp(2.0f, 0.01f, 0.5f, 0.3f)},
        {"LP, envelope 5 s release", file_zone, lp(-2.0f, 0.01f, 0.5f, 5.0f)},
        {"LP, then OFF", file_zone, all({lp(3.0f, 0.001f, 1.0f, 0.001f), choice(ShapeCtl::filter_type, 0)})},
    };
    for (const auto& c : cases) {
        for (const float seconds : {1.0f, 0.25f}) {
            INFO(c.name << ", Release " << seconds << " s");
            Rig r;
            r.publish(c.zone(), seconds, c.edit);
            const AudioBuffer out = r.key();
            if (c.name.rfind("LP", 0) == 0 && c.name != "LP, then OFF") {
                // The filter moves the level while its envelope sweeps:
                // only the length of the fade.
                const double t = heard_for(out, 48000);
                CHECK(t > 0.7 * seconds);
                CHECK(t < seconds + 0.02);
            } else {
                check_fade(out, 48000, seconds);
            }
        }
    }
}

TEST_CASE("issue #164: Release from a clip note and through the ARP's gate", "[ui][shape][release]")
{
    SECTION("a clip note")
    {
        Rig r;
        r.publish(file_zone(), 1.0f);
        ClipContents c;
        c.beats = 16;
        ClipNote n;
        n.pitch = 60;
        n.start = 0;
        n.length = pun::engine::ticks_per_beat; // a beat (0.5 s at 120 BPM)
        n.velocity = 127;
        c.notes = {n};
        const auto id = r.engine.clip_store().create(c);
        std::vector<Event> events;
        const AudioBuffer out = r.render(4 * 48000, {{0, Command::make_transport(TransportAction::start)},
                                                     {0, Command::make_play_clip(0, id)}},
                                         &events);
        std::int64_t off = -1;
        for (const Event& e : events) {
            if (e.type == EventType::clip_note && !e.payload.clip_note.on && off < 0) {
                off = e.sample_time;
            }
        }
        REQUIRE(off > 0);
        REQUIRE(off + 48000 < 4 * 48000);
        check_fade(out, off, 1.0);
    }
    SECTION("the ARP: each step's note off releases; the last fades over the Release")
    {
        Rig r;
        r.publish(file_zone(), 0.25f);
        REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(r.engine.set_track_midi_fx_param(0, 0, ArpMidiEffect::gate, 0.25f));
        const AudioBuffer out = r.key();
        // 1/16 at 120 BPM: 6000-frame steps, the note off 1500 frames in.
        // Between steps the released note is still heard (at 1/16 x 3/4 =
        // 94 ms into a 250 ms release: well above -20 dB).
        double lowest = 1.0;
        const double held = rms(out, 30000);
        for (std::int64_t at = 12000; at + win < 48000; at += win) {
            lowest = std::min(lowest, rms(out, at) / held);
        }
        CHECK(lowest > 0.1);
        // After the key: gone within the last step's gate plus the Release.
        const double t = heard_for(out, 48000);
        CHECK(t > 0.15);
        CHECK(t < 0.25 + 0.03125 + 0.02);
    }
}

TEST_CASE("issue #164: a note that runs to E ends there; the default 200 ms release", "[ui][shape][release]")
{
    SECTION("released with room after it: the fade is heard to its end")
    {
        Rig r;
        r.publish(file_zone(), 1.0f);
        check_fade(r.key(), 48000, 1.0);
    }
    SECTION("E (the sound's end) comes first: the note ends at E, within the release")
    {
        Rig r;
        SamplerZone z = file_zone();
        z.source = sine(static_cast<std::int64_t>(1.3 * 48000), 220.0); // 1.3 s
        z.sample = z.source;
        r.publish(z, 1.0f);
        const AudioBuffer out = r.key();
        const double t = heard_for(out, 48000);
        CHECK(t == Approx(0.1 + 1.3 - 1.0).margin(0.02)); // E at 0.1 + 1.3 s; released at 1 s
    }
    SECTION("the default Release (200 ms, ADR 0195): -60 dB within 200 ms of the key")
    {
        Rig r;
        REQUIRE(file_zone().amp.release_seconds == 0.2); // a new sound's
        r.publish(file_zone(), static_cast<float>(pun::engine::AmpEnvelopeSettings{}.release_seconds));
        check_fade(r.key(), 48000, 0.2);
    }
}

TEST_CASE("issue #164: Release on keys away from the root, cached and through a live shifter", "[ui][shape][release]")
{
    for (const bool cached : {false, true}) {
        for (const std::uint8_t note : {std::uint8_t{55}, std::uint8_t{67}}) {
            INFO((cached ? "cached" : "live shifter") << ", key " << int(note));
            Rig r(pun::test::manual_pitch_cache());
            r.publish(file_zone(), 0.5f);
            if (cached) {
                (void)r.render(512, {});
                (void)pun::test::fill_pitch_cache(r.engine, {note});
            }
            check_fade(r.key(note), 48000, 0.5);
        }
    }
}
