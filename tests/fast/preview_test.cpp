// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PREVIEW (issue #449; ADR 0471 item 5, 0474 item 4, 0475): FROM SET's
// preview of another set's sound or clip. The offline renders (a sound at
// C3, played once; a clip looped with its sound and MIDI FX, without TRACK
// FX), and the live engine's player: at once while stopped (the transport
// left stopped), at the launch quantize while the set plays, one at a time,
// stopped by stop_preview and PANIC, on CUE when it is live, and nothing
// allocated or locked on the audio thread.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/preview.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using Catch::Approx;
namespace e = pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::size_t beat = 24000; // frames at 120 BPM
constexpr std::size_t bar = 4 * beat;

e::PreviewSetup setup(std::uint32_t id = 1)
{
    e::PreviewSetup s;
    s.sample_rate = rate;
    s.tempo_bpm = 120.0;
    s.beats_per_bar = 4;
    s.quantize = e::LaunchQuantize::bar;
    s.id = id;
    return s;
}

e::SetTrack sine_track(double frequency, std::uint8_t root, double seconds = 1.0)
{
    e::SetTrack t;
    t.a.audio = pun::test::sine_sample(frequency, rate, seconds, 0.5);
    t.a.root_key = root;
    t.amp = pun::test::instant_envelope();
    return t;
}

// A constant 0.2 rooted at C3: non-zero exactly while a note sounds, and as
// many times 0.2 as notes sound.
e::SetTrack dc_track()
{
    e::SetTrack t;
    t.a.audio = pun::test::dc_sample(0.2f, 10 * 48000);
    t.a.root_key = 60;
    t.amp = pun::test::instant_envelope();
    return t;
}

// A bar of 4/4 with one C3 half a beat long at its start.
e::ClipContents short_note_bar()
{
    e::ClipContents c;
    c.name = "ONE";
    c.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = e::ticks_per_beat / 2;
    n.velocity = 127;
    c.notes.push_back(n);
    return c;
}

std::size_t nonzero(std::span<const float> v, std::size_t from, std::size_t to)
{
    std::size_t n = 0;
    for (std::size_t i = from; i < to && i < v.size(); ++i) {
        n += v[i] != 0.0f ? 1u : 0u;
    }
    return n;
}

double rms(std::span<const float> v, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(v[i]) * v[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

// A looping DC preview (`value`), `frames` long.
std::unique_ptr<e::PreviewAudio> dc_preview(float value, std::uint32_t id, e::LaunchQuantize q, bool loop = true,
                                            std::size_t frames = 4800)
{
    auto a = std::make_unique<e::PreviewAudio>();
    a->left.assign(frames, value);
    a->right.assign(frames, value);
    a->sample_rate = rate;
    a->loop = loop;
    a->loop_start = 0;
    a->quantize = q;
    a->id = id;
    return a;
}

struct Out {
    std::vector<float> ch[4];
    [[nodiscard]] std::size_t frames() const { return ch[0].size(); }
};

void render_to(e::Engine& engine, Out& out, std::size_t to, std::uint32_t channels = 2)
{
    while (out.frames() < to) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, to - out.frames()));
        float* outputs[4]{};
        const std::size_t at = out.frames();
        for (std::uint32_t c = 0; c < 4; ++c) {
            out.ch[c].resize(at + n, 0.0f);
            outputs[c] = out.ch[c].data() + at;
        }
        engine.render(nullptr, 0, outputs, channels, n);
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
    }
}

std::unique_ptr<e::Engine> prepared(bool cue = false)
{
    e::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    auto engine = std::make_unique<e::Engine>(config);
    if (cue) {
        engine->set_cue_output(2);
        REQUIRE(engine->set_cue_mix(0.0f)); // CUE alone
    }
    engine->prepare(rate, block);
    return engine;
}

std::size_t first_nonzero(std::span<const float> v, std::size_t from = 0)
{
    for (std::size_t i = from; i < v.size(); ++i) {
        if (v[i] != 0.0f) {
            return i;
        }
    }
    return v.size();
}

} // namespace

TEST_CASE("preview: a sound plays at C3, once, with its SHAPE; A or B alone", "[preview][engine]")
{
    // A: 220 Hz rooted at C2, so C3 sounds an octave up. B: 330 Hz rooted at C3.
    e::SetTrack t = sine_track(220.0, 48);
    t.b.audio = pun::test::sine_sample(330.0, rate, 1.0, 0.5);
    t.b.root_key = 60;

    const e::PreviewRender a = e::render_sound_preview(t, e::SoundSlot::a, setup(7));
    REQUIRE(a.audio != nullptr);
    CHECK(a.error.empty());
    CHECK_FALSE(a.audio->loop);
    CHECK(a.audio->id == 7);
    CHECK(a.audio->sample_rate == rate);
    CHECK(a.audio->beats == 0);
    // Held for the sound (an octave up: its 1 s plays in half that), cut
    // where it goes silent.
    CHECK(a.audio->frames() >= 23000);
    CHECK(a.audio->frames() <= 48000);
    const std::span<const float> al(a.audio->left);
    CHECK(pun::test::estimate_frequency(al.subspan(2000, 16000), rate) == Approx(440.0).epsilon(0.01));
    CHECK(pun::test::dft_magnitude(al.subspan(2000, 16000), rate, 330.0) < 0.01);

    const e::PreviewRender b = e::render_sound_preview(t, e::SoundSlot::b, setup());
    REQUIRE(b.audio != nullptr);
    const std::span<const float> bl(b.audio->left);
    CHECK(pun::test::estimate_frequency(bl.subspan(2000, 16000), rate) == Approx(330.0).epsilon(0.01));
    CHECK(pun::test::dft_magnitude(bl.subspan(2000, 16000), rate, 440.0) < 0.01);

    // SHAPE: a slow attack plays its start quieter than later on.
    e::SetTrack slow = t;
    slow.amp.attack_seconds = 0.5;
    const e::PreviewRender s = e::render_sound_preview(slow, e::SoundSlot::a, setup());
    REQUIRE(s.audio != nullptr);
    const std::span<const float> sl(s.audio->left);
    CHECK(rms(sl, 0, 2400) < 0.25 * rms(sl, 19200, 21600));
    CHECK(rms(al, 0, 2400) > 0.8 * rms(al, 19200, 21600));

    // Nothing to hear: a slot without a sound, no rate.
    e::SetTrack only_a = sine_track(220.0, 48);
    CHECK(e::render_sound_preview(only_a, e::SoundSlot::b, setup()).audio == nullptr);
    e::PreviewSetup no_rate = setup();
    no_rate.sample_rate = 0.0;
    CHECK(e::render_sound_preview(only_a, e::SoundSlot::a, no_rate).audio == nullptr);
    // An oscillator has no length of its own: 2 s.
    e::SetTrack osc;
    osc.a.osc.wave = e::OscWave::saw;
    osc.amp = pun::test::instant_envelope();
    const e::PreviewRender o = e::render_sound_preview(osc, e::SoundSlot::a, setup());
    REQUIRE(o.audio != nullptr);
    CHECK(o.audio->frames() == Approx(2.0 * rate).margin(200));
}

TEST_CASE("preview: a clip loops with its sound and MIDI FX, without TRACK FX", "[preview][engine]")
{
    const e::SetTrack t = dc_track();
    const e::ClipContents clip = short_note_bar();
    e::SetChannel plain;
    e::SetChannel mixed = plain; // TRACK FX and COMP: left out of the preview
    mixed.fx.slots[0].type = e::EffectType::distortion;
    mixed.fx.slots[1].type = e::EffectType::delay;
    mixed.comp.on = true;

    const e::PreviewRender p = e::render_clip_preview(t, plain, clip, setup(3));
    REQUIRE(p.audio != nullptr);
    const e::PreviewAudio& a = *p.audio;
    CHECK(a.loop);
    CHECK(a.id == 3);
    CHECK(a.beats == 4);
    CHECK(a.quantize == e::LaunchQuantize::bar);
    CHECK(a.loop_start == static_cast<std::int64_t>(bar)); // a pass: the clip's bar at 120 BPM
    CHECK(a.frames() == static_cast<std::int64_t>(2 * bar));
    // Each pass: the note's half beat, then silence.
    const std::span<const float> l(a.left);
    for (std::size_t pass = 0; pass < 2; ++pass) {
        INFO("pass " << pass);
        const std::size_t at = pass * bar;
        CHECK(nonzero(l, at, at + beat / 2) == beat / 2);
        CHECK(nonzero(l, at + beat / 2 + 64, at + bar) == 0);
    }
    const float one = l[beat / 4];
    CHECK(one > 0.05f);

    const e::PreviewRender m = e::render_clip_preview(t, mixed, clip, setup(3));
    REQUIRE(m.audio != nullptr);
    CHECK(m.audio->left == a.left);
    CHECK(m.audio->right == a.right);

    // MIDI FX: a CHORD (MAJ: 0 4 7) plays three notes for one, as a clip of
    // the three does, in the first pass as in the second (their keys
    // rendered before the first note).
    e::ClipContents triad = clip;
    for (const std::uint8_t pitch : {std::uint8_t{64}, std::uint8_t{67}}) {
        e::ClipNote n = clip.notes[0];
        n.pitch = pitch;
        triad.notes.push_back(n);
    }
    triad = e::normalize(std::move(triad));
    const e::PreviewRender written = e::render_clip_preview(t, plain, triad, setup());
    REQUIRE(written.audio != nullptr);
    const float three = written.audio->left[beat / 4];
    CHECK(three > 2.0f * one);
    e::SetChannel chord = plain;
    chord.midi_fx.slots[0].type = e::MidiFxType::chord;
    const e::PreviewRender c = e::render_clip_preview(t, chord, clip, setup());
    REQUIRE(c.audio != nullptr);
    const std::span<const float> cl(c.audio->left);
    CHECK(cl[beat / 4] == Approx(three).epsilon(0.01));
    CHECK(cl[bar + beat / 4] == Approx(three).epsilon(0.01));
    // ... at the clip's Level.
    e::SetChannel quiet = plain;
    quiet.level_db = -6.0f;
    const e::PreviewRender q = e::render_clip_preview(t, quiet, clip, setup());
    REQUIRE(q.audio != nullptr);
    CHECK(q.audio->left[beat / 4] == Approx(one * 0.5012f).epsilon(0.02));

    // At the tempo and meter given: 3/4 at 90 BPM.
    e::ClipContents waltz = clip;
    waltz.beats = 3;
    e::PreviewSetup slow = setup();
    slow.tempo_bpm = 90.0;
    slow.beats_per_bar = 3;
    const e::PreviewRender w = e::render_clip_preview(t, plain, waltz, slow);
    REQUIRE(w.audio != nullptr);
    CHECK(w.audio->loop_start == 3 * 32000);
    CHECK(w.audio->frames() == 6 * 32000);

    // Nothing for an empty track.
    CHECK(e::render_clip_preview(e::SetTrack{}, plain, clip, setup()).audio == nullptr);
}

TEST_CASE("preview: stopped, it plays at once and the transport stays stopped", "[preview][engine]")
{
    const auto engine = prepared();
    Out out;
    render_to(*engine, out, 30 * block);
    REQUIRE(engine->start_preview(dc_preview(0.5f, 9, e::LaunchQuantize::bar)));
    const std::size_t f = out.frames();
    render_to(*engine, out, f + 20000);
    CHECK(nonzero(out.ch[0], 0, f) == 0);
    CHECK(out.ch[0][f] == 0.5f);
    CHECK(out.ch[1][f] == 0.5f);
    CHECK(nonzero(out.ch[0], f, out.frames()) == out.frames() - f); // looped on
    CHECK(engine->transport_mode() == e::Engine::transport_stopped);
    const e::PreviewStatus s = engine->preview_status();
    CHECK(s.id == 9);
    CHECK(s.state == e::PreviewState::playing);
    CHECK_FALSE(s.on_cue);
    CHECK(s.position == static_cast<std::int64_t>((out.frames() - f) % 4800));
}

TEST_CASE("preview: while the set plays it starts at the launch quantize, on CUE when it is live",
          "[preview][engine][cue]")
{
    const auto run = [](e::LaunchQuantize q, bool cue) {
        const auto engine = prepared(cue);
        Out out;
        REQUIRE(engine->push_command(e::Command::make_transport(e::TransportAction::start)));
        render_to(*engine, out, 30000, cue ? 4 : 2); // into beat 2 of bar 1
        REQUIRE(engine->start_preview(dc_preview(0.5f, 4, q)));
        render_to(*engine, out, 30000 + 2 * block, cue ? 4 : 2);
        if (q != e::LaunchQuantize::immediate) {
            CHECK(engine->preview_status().state == e::PreviewState::waiting);
            CHECK(engine->preview_status().id == 4);
        }
        render_to(*engine, out, bar + beat, cue ? 4 : 2);
        CHECK(engine->preview_status().state == e::PreviewState::playing);
        CHECK(engine->preview_status().on_cue == cue);
        CHECK(engine->transport_mode() == e::Engine::transport_playing);
        return out;
    };
    SECTION("bar: the next bar line")
    {
        const Out out = run(e::LaunchQuantize::bar, false);
        CHECK(first_nonzero(out.ch[0]) == bar);
    }
    SECTION("project reads as bar")
    {
        const Out out = run(e::LaunchQuantize::project, false);
        CHECK(first_nonzero(out.ch[0]) == bar);
    }
    SECTION("beat: the next beat")
    {
        const Out out = run(e::LaunchQuantize::beat, false);
        CHECK(first_nonzero(out.ch[0]) == 2 * beat);
    }
    SECTION("immediate: the next block")
    {
        const Out out = run(e::LaunchQuantize::immediate, false);
        CHECK(first_nonzero(out.ch[0]) == 30000); // the block after the one it was started in
    }
    SECTION("on CUE only when CUE is live")
    {
        const Out out = run(e::LaunchQuantize::bar, true);
        CHECK(nonzero(out.ch[0], 0, out.frames()) == 0);
        CHECK(first_nonzero(out.ch[2]) == bar);
        CHECK(first_nonzero(out.ch[3]) == bar);
    }
}

TEST_CASE("preview: one at a time; a new one replaces it; stop, PANIC and its end stop it", "[preview][engine]")
{
    const auto engine = prepared();
    Out out;
    REQUIRE(engine->start_preview(dc_preview(0.25f, 1, e::LaunchQuantize::bar)));
    render_to(*engine, out, 10 * block);
    CHECK(out.ch[0].back() == 0.25f);

    // A second one: the first fades out over 5 ms (240 frames), the second
    // plays from its start.
    REQUIRE(engine->start_preview(dc_preview(-0.5f, 2, e::LaunchQuantize::bar)));
    std::size_t f = out.frames();
    render_to(*engine, out, f + 4 * block);
    CHECK(out.ch[0][f] == Approx(-0.25f).margin(0.01f)); // -0.5 + 0.25 still at full
    CHECK(out.ch[0][f + 300] == -0.5f);
    CHECK(engine->preview_status().id == 2);

    // stop_preview: a 5 ms fade, then silence.
    engine->stop_preview();
    f = out.frames();
    render_to(*engine, out, f + 4 * block);
    CHECK(out.ch[0][f] != 0.0f);
    CHECK(nonzero(out.ch[0], f + 240, out.frames()) == 0);
    CHECK(engine->preview_status().state == e::PreviewState::off);
    CHECK(engine->preview_status().id == 0);

    // PANIC fades it out too.
    REQUIRE(engine->start_preview(dc_preview(0.5f, 3, e::LaunchQuantize::bar)));
    render_to(*engine, out, out.frames() + 2 * block);
    REQUIRE(engine->panic());
    f = out.frames();
    render_to(*engine, out, f + 4 * block);
    CHECK(nonzero(out.ch[0], f + 240, out.frames()) == 0);
    CHECK(engine->preview_status().state == e::PreviewState::off);

    // Once (no loop): it ends at its end; the status keeps its id, off.
    REQUIRE(engine->start_preview(dc_preview(0.5f, 4, e::LaunchQuantize::bar, false, 1000)));
    f = out.frames();
    render_to(*engine, out, f + 20 * block);
    CHECK(nonzero(out.ch[0], f, out.frames()) == 1000);
    CHECK(engine->preview_status().state == e::PreviewState::off);
    CHECK(engine->preview_status().id == 4);

    // An export cuts it.
    REQUIRE(engine->start_preview(dc_preview(0.5f, 5, e::LaunchQuantize::bar)));
    render_to(*engine, out, out.frames() + 2 * block);
    engine->set_export(true);
    f = out.frames();
    render_to(*engine, out, f + 2 * block);
    CHECK(nonzero(out.ch[0], f, out.frames()) == 0);
    engine->set_export(false);

    // Refused: nothing, empty, another rate, a loop outside it.
    CHECK_FALSE(engine->start_preview(nullptr));
    CHECK_FALSE(engine->start_preview(std::make_unique<e::PreviewAudio>()));
    auto other = dc_preview(0.5f, 6, e::LaunchQuantize::bar);
    other->sample_rate = 44100.0;
    CHECK_FALSE(engine->start_preview(std::move(other)));
    auto bad = dc_preview(0.5f, 7, e::LaunchQuantize::bar);
    bad->loop_start = 4800;
    CHECK_FALSE(engine->start_preview(std::move(bad)));
}

TEST_CASE("preview: start, replace, stop, PANIC, export and its end on the audio thread: no allocation or lock",
          "[preview][engine][realtime][rt-guard]")
{
    if constexpr (e::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        e::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        e::Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, 512);
        // A real render too: a clip through a CHORD, looped.
        e::SetChannel chord;
        chord.midi_fx.slots[0].type = e::MidiFxType::chord;
        e::PreviewSetup s = setup(100);
        e::PreviewRender rendered = e::render_clip_preview(dc_track(), chord, short_note_bar(), s);
        REQUIRE(rendered.audio != nullptr);
        (void)engine.push_command(e::Command::make_transport(e::TransportAction::start));
        for (int round = 0; round < 30; ++round) {
            const auto id = static_cast<std::uint32_t>(round + 1);
            switch (round % 6) {
            case 0:
                REQUIRE(engine.start_preview(dc_preview(0.25f, id, e::LaunchQuantize::beat)));
                break;
            case 1:
                REQUIRE(engine.start_preview(dc_preview(0.5f, id, e::LaunchQuantize::immediate, false, 3000)));
                break;
            case 2:
                engine.stop_preview();
                break;
            case 3:
                REQUIRE(engine.start_preview(dc_preview(0.5f, id, e::LaunchQuantize::bar)));
                REQUIRE(engine.panic());
                break;
            case 4:
                if (rendered.audio != nullptr) {
                    REQUIRE(engine.start_preview(std::move(rendered.audio)));
                } else {
                    REQUIRE(engine.start_preview(dc_preview(-0.25f, id, e::LaunchQuantize::immediate)));
                }
                break;
            default:
                REQUIRE(engine.start_preview(dc_preview(0.5f, id, e::LaunchQuantize::immediate)));
                REQUIRE(engine.start_preview(dc_preview(-0.5f, id + 100, e::LaunchQuantize::immediate)));
                break;
            }
            engine.set_export(round == 26);
            if (round == 15) {
                (void)engine.push_command(e::Command::make_transport(e::TransportAction::stop));
            }
            for (int b = 0; b < 40; ++b) {
                float* outputs[4]{};
                std::vector<float> buffers[4];
                for (std::uint32_t c = 0; c < 4; ++c) {
                    buffers[c].assign(512, 0.0f);
                    outputs[c] = buffers[c].data();
                }
                engine.render(nullptr, 0, outputs, round % 3 == 0 ? 2u : 4u, 512);
                e::Event ev{};
                while (engine.pop_event(ev)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
