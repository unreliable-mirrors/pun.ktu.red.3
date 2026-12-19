// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SLICE TO CLIP (issue #186, ADR 0209), the plain part: ui::slice_clip's
// timing and keys for EQUAL, GRID and TRANSIENTS slices at SPEED 1 and in
// BARS, the 1/16 quantization, the clip's length in whole bars, its STEP;
// the message; the view model's clip with the clip's undo; SLICE TO CLIP's
// place, state and learn name.

#include <pun/engine/engine.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipTick;
using pun::engine::PlayMode;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SliceMode;
using pun::engine::SoundSlot;
using pun::ui::ShapeCtl;

namespace {

constexpr double rate = 48000.0;
constexpr ClipTick sixteenth = 240;

// 8 s at 48 kHz, S = 0.5 s, E = 7.5 s (a 7 s region), SPEED 1.
SamplerZone tone_zone()
{
    std::vector<float> v(384000);
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(k) / rate));
    }
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.start = 24000;
    z.shape.end = 360000;
    return z;
}

// The zone in SLICES with markers from `settings` (detected as SLICE does).
SamplerZone sliced(SamplerZone z, pun::engine::SliceSettings settings, double song_tempo)
{
    z = pun::ui::with_play(z, SoundSlot::a, PlayMode::slices);
    const auto job = pun::ui::slice_job_for(z, 0, SoundSlot::a, settings, song_tempo);
    REQUIRE(job);
    const auto m = pun::engine::detect_slices(*job->sound, job->start, job->end, job->settings);
    REQUIRE_FALSE(m.empty());
    return pun::ui::with_markers(z, SoundSlot::a, m);
}

pun::engine::SliceSettings equal(std::uint32_t parts)
{
    pun::engine::SliceSettings s;
    s.mode = SliceMode::equal;
    s.equal_parts = parts;
    return s;
}

// Every note: key 60 + i, velocity 100, starting where it should and lasting
// to the next start (the last to `end`).
void check_notes(const ClipContents& c, const std::vector<ClipTick>& starts, ClipTick end)
{
    REQUIRE(c.notes.size() == starts.size());
    for (std::size_t k = 0; k < starts.size(); ++k) {
        INFO("note " << k);
        const auto& n = c.notes[k];
        CHECK(static_cast<std::size_t>(n.pitch) == 60 + k);
        CHECK(n.velocity == 100);
        CHECK(n.start == starts[k]);
        CHECK(n.start % sixteenth == 0);
        CHECK(n.end() == (k + 1 < starts.size() ? starts[k + 1] : end));
    }
}

} // namespace

TEST_CASE("slice to clip: EQUAL slices at SPEED 1, on their keys at the song's tempo, in whole bars at 1/16",
          "[ui][slices][clip]")
{
    // EQUAL 8 over 7 s: a slice every 0.875 s, 1.75 beats at 120 (7 sixteenths).
    const auto z = sliced(tone_zone(), equal(8), 120.0);
    REQUIRE(z.slices.count == 8);
    const auto c = pun::ui::slice_clip(z, SoundSlot::a, 120.0);
    REQUIRE(c);
    std::vector<ClipTick> starts;
    for (ClipTick k = 0; k < 8; ++k) {
        starts.push_back(k * 1680);
    }
    // 14 beats: 3.5 bars, rounded up to 4.
    check_notes(*c, starts, 14 * 960);
    CHECK(c->beats == 16);
    CHECK(c->step == pun::engine::StepLength::sixteenth);
    CHECK(pun::ui::slice_to_clip_text(*c) == "SLICE TO CLIP: 8 NOTES \xc2\xb7 4 BARS");

    // At 240 BPM the same slices are twice as many beats: 28 beats, 7 bars.
    const auto fast = pun::ui::slice_clip(z, SoundSlot::a, 240.0);
    REQUIRE(fast);
    for (auto& s : starts) {
        s *= 2;
    }
    check_notes(*fast, starts, 28 * 960);
    CHECK(fast->beats == 28);
}

TEST_CASE("slice to clip in 3/4: rounded up to whole bars of 3 beats (ADR 0323)", "[ui][slices][clip]")
{
    // The same 14 beats: 4 2/3 bars of 3/4, rounded up to 5 (15 beats).
    const auto z = sliced(tone_zone(), equal(8), 120.0);
    const auto c = pun::ui::slice_clip(z, SoundSlot::a, 120.0, 3);
    REQUIRE(c);
    std::vector<ClipTick> starts;
    for (ClipTick k = 0; k < 8; ++k) {
        starts.push_back(k * 1680);
    }
    check_notes(*c, starts, 14 * 960); // the notes don't move
    CHECK(c->beats == 15);
    CHECK(pun::ui::slice_to_clip_text(*c, 3) == "SLICE TO CLIP: 8 NOTES \xc2\xb7 5 BARS");
    // 28 beats at 240: 9 1/3 bars -> 10 (30 beats); in 4/4 still 7 bars.
    const auto fast = pun::ui::slice_clip(z, SoundSlot::a, 240.0, 3);
    REQUIRE(fast);
    CHECK(fast->beats == 30);
    CHECK(pun::ui::slice_clip(z, SoundSlot::a, 240.0, 4)->beats == 28);
}

TEST_CASE("slice to clip: each start rounded to the nearest 1/16; slices on one 1/16 last to the next later one",
          "[ui][slices][clip]")
{
    // EQUAL 8 at 100 BPM: 0.875 s = 1400 ticks a slice, off the grid.
    const auto z = sliced(tone_zone(), equal(8), 100.0);
    const auto c = pun::ui::slice_clip(z, SoundSlot::a, 100.0);
    REQUIRE(c);
    std::vector<ClipTick> starts;
    for (int k = 0; k < 8; ++k) {
        starts.push_back(static_cast<ClipTick>(std::lround(k * 1400.0 / 240.0)) * sixteenth);
    }
    CHECK(starts[1] == 1440); // 5.83 sixteenths -> 6
    CHECK(starts[3] == 4320); // 17.5 -> 18
    // 7 s at 100: 11.67 beats = 11200 ticks -> 11280, 3 bars.
    check_notes(*c, starts, 11280);
    CHECK(c->beats == 12);

    // By hand: S, S + 0.04 s (0.08 beats at 120: 1/16 0), S + 0.1 s (0.2
    // beats: 1/16 1), S + 1 s (2 beats).
    auto h = pun::ui::with_play(tone_zone(), SoundSlot::a, PlayMode::slices);
    h = pun::ui::with_markers(h, SoundSlot::a, std::vector<std::int64_t>{24000, 25920, 28800, 72000});
    const auto hc = pun::ui::slice_clip(h, SoundSlot::a, 120.0);
    REQUIRE(hc);
    REQUIRE(hc->notes.size() == 4);
    // Sorted by start, then key: C3 and C#3 on 0, D3 on 240, D#3 on 1920.
    CHECK(hc->notes[0].pitch == 60);
    CHECK(hc->notes[0].start == 0);
    CHECK(hc->notes[0].length == 240);
    CHECK(hc->notes[1].pitch == 61);
    CHECK(hc->notes[1].start == 0);
    CHECK(hc->notes[1].length == 240);
    CHECK(hc->notes[2].pitch == 62);
    CHECK(hc->notes[2].start == 240);
    CHECK(hc->notes[2].end() == 1920);
    CHECK(hc->notes[3].pitch == 63);
    CHECK(hc->notes[3].start == 1920);
    CHECK(hc->notes[3].end() == 14 * 960);
}

TEST_CASE("slice to clip: the clip is the region rounded up to whole bars, 1 at least", "[ui][slices][clip]")
{
    const auto with_end = [](std::int64_t end) {
        auto z = tone_zone();
        z.shape.end = end;
        return pun::ui::with_play(z, SoundSlot::a, PlayMode::slices);
    };
    // At 120 a bar is 2 s (96000 frames).
    CHECK(pun::ui::slice_clip(with_end(24000 + 192000), SoundSlot::a, 120.0)->beats == 8);  // 2 bars exactly
    CHECK(pun::ui::slice_clip(with_end(24000 + 192480), SoundSlot::a, 120.0)->beats == 8);  // 10 ms over: on the 1/16
    CHECK(pun::ui::slice_clip(with_end(24000 + 201600), SoundSlot::a, 120.0)->beats == 12);  // 2.1 bars
    CHECK(pun::ui::slice_clip(with_end(24000 + 4800), SoundSlot::a, 120.0)->beats == 4);    // 0.1 s
    const auto one = pun::ui::slice_clip(with_end(24000 + 192000), SoundSlot::a, 120.0);
    REQUIRE(one->notes.size() == 1); // S alone: one slice, the whole region
    CHECK(one->notes[0].end() == 2 * pun::engine::ticks_per_bar);
    CHECK(pun::ui::slice_to_clip_text(*one) == "SLICE TO CLIP: 1 NOTE \xc2\xb7 2 BARS");
    auto tiny = *one;
    tiny.beats = 4;
    CHECK(pun::ui::slice_to_clip_text(tiny) == "SLICE TO CLIP: 1 NOTE \xc2\xb7 1 BAR");

    // Nothing for KEYS, an oscillator, no sound or no tempo.
    CHECK_FALSE(pun::ui::slice_clip(tone_zone(), SoundSlot::a, 120.0));
    CHECK_FALSE(pun::ui::slice_clip(pun::ui::with_osc(with_end(216000), SoundSlot::a), SoundSlot::a, 120.0));
    CHECK_FALSE(pun::ui::slice_clip(SamplerZone{}, SoundSlot::a, 120.0));
    CHECK_FALSE(pun::ui::slice_clip(with_end(216000), SoundSlot::a, 0.0));
}

TEST_CASE("slice to clip: GRID slices at SPEED 1 land on their grid", "[ui][slices][clip]")
{
    pun::engine::SliceSettings g;
    g.mode = SliceMode::grid;
    g.grid = pun::engine::SliceGrid::eighth;
    const auto z = sliced(tone_zone(), g, 120.0);
    // 7 s of 1/8 at 120 (0.25 s): 28 slices.
    REQUIRE(z.slices.count == 28);
    const auto c = pun::ui::slice_clip(z, SoundSlot::a, 120.0);
    REQUIRE(c);
    std::vector<ClipTick> starts;
    for (ClipTick k = 0; k < 28; ++k) {
        starts.push_back(k * 480);
    }
    check_notes(*c, starts, 14 * 960);
    CHECK(c->beats == 16);
}

TEST_CASE("slice to clip: in BARS, the slices where they are heard at the shape's speed", "[ui][slices][clip]")
{
    // 7 s fitted to 4 bars at 120: 8 s, speed 0.875.
    auto bars = tone_zone();
    bars.shape.mode = pun::engine::TimeMode::bars;
    bars.shape.bars = 4.0;
    bars.shape.tempo_bpm = 120.0;
    REQUIRE(pun::ui::shape_sound(bars, SoundSlot::a).readout.speed == Catch::Approx(0.875));

    // EQUAL 8: a slice every 1 s heard, 2 beats.
    const auto eq = sliced(bars, equal(8), 120.0);
    const auto c = pun::ui::slice_clip(eq, SoundSlot::a, 120.0);
    REQUIRE(c);
    check_notes(*c, {0, 1920, 3840, 5760, 7680, 9600, 11520, 13440}, 16 * 960);
    CHECK(c->beats == 16);

    // GRID 1/16 at the shape's tempo (0212): 64 sixteenths, one on each.
    pun::engine::SliceSettings g;
    g.mode = SliceMode::grid;
    g.grid = pun::engine::SliceGrid::sixteenth;
    const auto gz = sliced(bars, g, 120.0);
    REQUIRE(gz.slices.count == 64);
    const auto gc = pun::ui::slice_clip(gz, SoundSlot::a, 120.0);
    REQUIRE(gc);
    std::vector<ClipTick> starts;
    for (ClipTick k = 0; k < 64; ++k) {
        starts.push_back(k * sixteenth);
    }
    check_notes(*gc, starts, 16 * 960);
    CHECK(gc->beats == 16);

    // Tape-style (KEEP PITCH off) times the slices the same way.
    REQUIRE(eq.shape.keep_pitch);
    auto keep = eq;
    keep.shape.keep_pitch = false;
    const auto kc = pun::ui::slice_clip(keep, SoundSlot::a, 120.0);
    REQUIRE(kc);
    CHECK(kc->notes == c->notes);
}

TEST_CASE("slice to clip: a warped sound's slices where the warp map puts them", "[ui][slices][clip]")
{
    // 7 s in 4 bars at 120 with KEEP PITCH; S + 2 s pinned to beat 6.
    auto z = tone_zone();
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 4.0;
    z.shape.tempo_bpm = 120.0;
    z.shape.keep_pitch = true;
    const std::vector<pun::engine::WarpMarker> warp{{144000, 6.0}};
    z.shape.warp.set_markers(warp);
    REQUIRE(pun::ui::shape_sound(z, SoundSlot::a).readout.warped());
    z = pun::ui::with_play(z, SoundSlot::a, PlayMode::slices);
    z = pun::ui::with_markers(z, SoundSlot::a, std::vector<std::int64_t>{24000, 144000, 216000});
    const auto c = pun::ui::slice_clip(z, SoundSlot::a, 120.0);
    REQUIRE(c);
    // S + 2 s on beat 6 (5760); S + 3 s a third of the way from there to E
    // (beat 16): beat 9.33, 8960 ticks, on the 1/16 at 8880.
    check_notes(*c, {0, 5760, 8880}, 16 * 960);
    CHECK(c->beats == 16);
}

TEST_CASE("slice to clip: TRANSIENTS slices land on their hits' 1/16", "[ui][slices][clip]")
{
    // Noise bursts on a quiet bed, at S + 0.5, 1.25, 2.0 and 2.625 s (1/16s
    // at 120: 1 beat, 2.5, 4 and 5.25 beats).
    std::vector<float> v(240000);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    for (auto& x : v) {
        x = 0.001f * noise(rng);
    }
    const std::int64_t s = 24000;
    for (const double at : {0.5, 1.25, 2.0, 2.625}) {
        const auto from = static_cast<std::size_t>(s + static_cast<std::int64_t>(at * rate));
        for (std::size_t k = 0; k < 9600 && from + k < v.size(); ++k) {
            v[from + k] += 0.8f * noise(rng) * static_cast<float>(std::exp(-static_cast<double>(k) / 1200.0));
        }
    }
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.start = s;
    z.shape.end = 216000; // a 4 s region
    pun::engine::SliceSettings t;
    t.mode = SliceMode::transients;
    const auto zt = sliced(z, t, 120.0);
    REQUIRE(zt.slices.count == 5); // S and the four hits
    const auto c = pun::ui::slice_clip(zt, SoundSlot::a, 120.0);
    REQUIRE(c);
    check_notes(*c, {0, 960, 2400, 3840, 5040}, 8 * 960);
    CHECK(c->beats == 8);
}

TEST_CASE("slice to clip: B's slices when B is the sound", "[ui][slices][clip]")
{
    auto z = tone_zone();
    z.b.source = z.source;
    z.b.sample = z.source;
    z.b.shape.start = 0;
    z.b.shape.end = 192000; // 4 s
    z.b.slices.play = PlayMode::slices;
    z.b.slices.set_markers(std::vector<std::int64_t>{0, 48000, 96000, 144000});
    CHECK_FALSE(pun::ui::slice_clip(z, SoundSlot::a, 120.0)); // A in KEYS
    const auto c = pun::ui::slice_clip(z, SoundSlot::b, 120.0);
    REQUIRE(c);
    check_notes(*c, {0, 1920, 3840, 5760}, 8 * 960);
}

TEST_CASE("slice to clip: the view model's new clip is the CLIP BAR's, with the clip's undo and redo",
          "[ui][slices][clip]")
{
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto c = pun::ui::slice_clip(sliced(tone_zone(), equal(8), 120.0), SoundSlot::a, 120.0);
    REQUIRE(c);
    const auto id = model.add_clip_as_edit(*c);
    REQUIRE(id != pun::engine::no_clip);
    (void)model.update(20.0);
    const auto& bar = model.clip_bar();
    CHECK(bar.clip == id);
    REQUIRE(bar.shown);
    CHECK(bar.shown->notes().size() == 8);
    CHECK(bar.shown->beats() == 16);
    CHECK(bar.shown->step() == pun::engine::StepLength::sixteenth);
    CHECK(bar.shown->name().rfind("CLIP_", 0) == 0);
    // Issue #459: the clip and its notes, one step of the set's UNDO.
    CHECK(model.history().size() == 1);
    CHECK(model.history().undo_label() == "NEW CLIP"); // SLICE TO CLIP passes its own

    // UNDO takes the clip back (once nothing plays it); REDO brings it back
    // under its id, its notes in it.
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    (void)model.update(40.0);
    CHECK(model.history().redo() == pun::ui::SetHistory::Outcome::done);
    REQUIRE(model.clip(id));
    CHECK(model.clip(id)->notes().size() == 8);
    CHECK(model.clip(id)->beats() == 16);
}

TEST_CASE("slice to clip: TO CLIP in its fixed SOURCE cell, its state and learn name", "[ui][slices][clip]")
{
    pun::ui::ShapeSoundView sv;
    for (const bool b : {false, true}) {
        sv.slices = true;
        sv.b = b;
        pun::ui::ShapeSoundView sample = sv;
        sample.slices = false;
        // ADR 0466: SLICES' third SOURCE row, columns 6-8 since UNDO went (issue
        // #455, ADR 0481; page 1 at 1280).
        for (const auto& [area, page] : {std::pair{pun::ui::Rect{0, 0, 960, 372}, 1},
                                         std::pair{pun::ui::Rect{0, 0, 1440, 652}, 0}}) {
            const auto keys = pun::ui::layout_shape_controls(area, page, pun::ui::EnvView::amp, sample);
            const auto sl = pun::ui::layout_shape_controls(area, page, pun::ui::EnvView::amp, sv);
            const auto to_clip = sl.rects[static_cast<std::size_t>(ShapeCtl::slice_to_clip)];
            CHECK(sl.shown[static_cast<std::size_t>(ShapeCtl::slice_to_clip)]);
            CHECK_FALSE(keys.shown[static_cast<std::size_t>(ShapeCtl::slice_to_clip)]);
            CHECK(to_clip == pun::ui::grid_cell(sl.shape, sl.shape.source, 6, 2, 3)); // issue #455: UNDO's place too (ADR 0481)
            CHECK(to_clip.w >= 76);
            CHECK(sl.pages == keys.pages);
        }
    }
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::slice_to_clip).kind == pun::ui::CtlKind::tap);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::slice_to_clip).label == "Slices");

    pun::ui::ShapeCtlContext ctx;
    const auto z = sliced(tone_zone(), equal(8), 120.0);
    const auto s = pun::ui::shape_ctl_states(z, {}, ctx);
    CHECK(s[static_cast<std::size_t>(ShapeCtl::slice_to_clip)].text == "TO CLIP");
    CHECK(s[static_cast<std::size_t>(ShapeCtl::slice_to_clip)].reason.empty());
    ctx.slice_busy = true;
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[static_cast<std::size_t>(ShapeCtl::slice_to_clip)].reason == "SLICING");
    CHECK(pun::ui::shape_ctl_states(SamplerZone{}, {}, {})[static_cast<std::size_t>(ShapeCtl::slice_to_clip)].reason ==
          "NO SLICES");

    CHECK(pun::ui::shape_action_name(ShapeCtl::slice_to_clip) == "shape_slice_to_clip");
    const auto a = pun::ui::parse_shape_action("shape_slice_to_clip");
    REQUIRE(a);
    CHECK(a->ctl == ShapeCtl::slice_to_clip);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_slice_to_clip"));
    const auto w = pun::ui::app_action_words("shape_slice_to_clip");
    CHECK(w.known);
    CHECK(w.text == "SHAPE SLICE TO CLIP");
}
