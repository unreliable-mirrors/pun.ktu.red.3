// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SOUND IN (issue #81; ADR 0021, 0048): the empty track's phases (LISTENING,
// ARMED, NOTHING TO KEEP, TAKE LOST, LOADING, ANALYZING..., LOADED, then
// SHAPE), their text and checklist, the block's layout at 1280 and 1920,
// RECENT SOUNDS' rows and scrolling, the MIDI learn names; the view model's
// STOP, take length and publish; and end to end with an engine: a take, a
// file, a broken file and a RECENT SOUNDS pick, each with no OK and no
// confirm.

#include "SoundLoader.h"

#include "support/audio_buffer.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::TakeResult;
using pun::engine::TrackSource;
using pun::ui::LoadInfo;
using pun::ui::LoadOrigin;
using pun::ui::Rect;
using pun::ui::SoundAction;
using pun::ui::SoundActionKind;
using pun::ui::SoundIn;
using pun::ui::SoundInPhase;
using pun::ui::StepMark;
using pun::ui::ViewModel;
using pun::ui::ViewState;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;

EngineConfig manual_config()
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-sound-in-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::int64_t bar_frame(std::int64_t bar, double bpm)
{
    return std::llround(static_cast<double>(bar * 4) * 60.0 * rate / bpm);
}

// A 220 Hz tone (A2) on two inputs.
float tone(std::uint32_t c, std::int64_t f)
{
    return (c == 0 ? 0.5f : 0.3f) *
           static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(f) / rate + c));
}

void render_to(Engine& engine, std::int64_t& now, std::int64_t end)
{
    std::vector<float> in[2] = {std::vector<float>(block), std::vector<float>(block)};
    std::vector<float> l(block), r(block);
    while (now < end) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, end - now));
        for (std::uint32_t c = 0; c < 2; ++c) {
            for (std::uint32_t i = 0; i < n; ++i) {
                in[c][i] = tone(c, now + i);
            }
        }
        const float* inputs[] = {in[0].data(), in[1].data()};
        float* outputs[] = {l.data(), r.data()};
        engine.render(inputs, 2, outputs, 2, n);
        now += n;
        (void)engine.copy_takes();
    }
}

bool inside(const Rect& r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
}

bool overlap(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("sound in: the view state counts NOTHING TO KEEP and key events, and marks the take's", "[ui][sound-in]")
{
    ViewState s;
    (void)fold_event(s, Event::make_key({57, pun::engine::RootOrigin::given, true, false, 0.0f, 0.0f, 0, 2}));
    CHECK(s.tracks[2].key_events == 1);
    (void)fold_event(s, Event::make_take(2, TakeResult::kept, 4, 1000, 0));
    CHECK(s.tracks[2].takes_kept == 1);
    CHECK(s.tracks[2].key_events_at_take == 1);
    CHECK(s.tracks[2].last_take_bars == 4);
    (void)fold_event(s, Event::make_key({57, pun::engine::RootOrigin::detected, false, true, 6.0f, 1.0f, 0, 2}));
    CHECK(s.tracks[2].key_events == 2);
    CHECK(s.tracks[2].root_cents == 6.0f);
    (void)fold_event(s, Event::make_take(2, TakeResult::nothing_to_keep, 4, 0, 0));
    CHECK(s.tracks[2].takes_nothing == 1);
    // Sound B's key is not sound A's.
    (void)fold_event(s, Event::make_key({50, pun::engine::RootOrigin::detected, false, true, 0.0f, 1.0f, 1, 2}));
    CHECK(s.tracks[2].key_events == 2);
}

TEST_CASE("sound in: listening, armed, the take, ANALYZING..., LOADED, then SHAPE by itself", "[ui][sound-in]")
{
    ViewState s;
    s.tracks[0].source = TrackSource::stereo(0);
    SoundIn si;
    REQUIRE_FALSE(si.update(s, 0.0)); // primes the counters
    CHECK(si.track(0).phase == SoundInPhase::listening);
    CHECK(si.shows_sound_in(s, 0));

    // KEEP 4 armed: the countdown, on the 4 BARS tile.
    (void)fold_event(s, Event::make_take_armed(0, true, 3, 4));
    REQUIRE(si.update(s, 10.0));
    CHECK(si.track(0).phase == SoundInPhase::armed);
    auto text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2);
    CHECK(text.armed);
    CHECK(text.beats == 4);
    CHECK(text.beats_lit == 3);
    CHECK(text.keep[2].armed);
    CHECK_FALSE(text.keep[1].armed);
    CHECK(text.status == "ARMED: KEEPS THE LAST 4 BARS AT THE BAR LINE. TAP AGAIN: KEEP NOW");

    // Kept: the analysis was asked for just before the take's event.
    (void)fold_event(s, Event::make_key({60, pun::engine::RootOrigin::given, true, false, 0.0f, 0.0f, 0, 0}));
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 4, 96000, 0));
    REQUIRE(si.update(s, 20.0));
    CHECK(si.track(0).phase == SoundInPhase::analyzing);
    CHECK(si.shows_sound_in(s, 0)); // the track has a sound, but ANALYZING... shows
    text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2);
    CHECK(text.status == "ANALYZING...");
    REQUIRE(text.steps.size() == 3);
    CHECK(text.steps[0].text == "KEPT 4 BARS");
    CHECK(text.steps[2].mark == StepMark::running);

    // The key lands: LOADED (after ANALYZING... has shown a moment), with the root.
    (void)fold_event(s, Event::make_key({57, pun::engine::RootOrigin::detected, false, true, 6.0f, 1.0f, 0, 0}));
    (void)si.update(s, 100.0);
    CHECK(si.track(0).phase == SoundInPhase::analyzing);
    REQUIRE(si.update(s, 400.0));
    CHECK(si.track(0).phase == SoundInPhase::loaded);
    text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2);
    CHECK(text.status == "LOADED  ROOT A2 +06 CT (DETECTED)");
    CHECK(text.steps.back().mark == StepMark::done);
    CHECK(text.steps.back().text == "KEY: A2");

    // Then SHAPE opens by itself: no OK, no click.
    (void)si.update(s, 1000.0);
    CHECK(si.shows_sound_in(s, 0));
    REQUIRE(si.update(s, 1400.0));
    CHECK(si.track(0).phase == SoundInPhase::listening);
    CHECK_FALSE(si.shows_sound_in(s, 0));
}

TEST_CASE("sound in: NOTHING TO KEEP, a lost take, a failed load on the red line; the next action clears it",
          "[ui][sound-in]")
{
    ViewState s;
    s.tracks[1].source = TrackSource::stereo(0);
    SoundIn si;
    (void)si.update(s, 0.0);

    (void)fold_event(s, Event::make_take(1, TakeResult::nothing_to_keep, 4, 0, 0));
    REQUIRE(si.update(s, 10.0));
    CHECK(si.track(1).phase == SoundInPhase::nothing_to_keep);
    CHECK(pun::ui::sound_in_text(si.track(1), s.tracks[1], s.take_length, 2).status ==
          "NOTHING TO KEEP: SILENCE. STILL LISTENING ON IN 1-2");
    si.action(1);
    CHECK(si.track(1).phase == SoundInPhase::listening);

    (void)fold_event(s, Event::make_take(1, TakeResult::lost, 4, 0, 0));
    REQUIRE(si.update(s, 20.0));
    CHECK(si.track(1).phase == SoundInPhase::take_lost);
    CHECK(pun::ui::sound_in_text(si.track(1), s.tracks[1], s.take_length, 2).error.rfind("TAKE LOST", 0) == 0);
    (void)fold_event(s, Event::make_take_armed(1, true, 4, 4)); // STOP again: armed, the error goes
    (void)si.update(s, 30.0);
    CHECK(si.track(1).phase == SoundInPhase::armed);
    (void)fold_event(s, Event::make_take_armed(1, false, 0, 4));
    (void)si.update(s, 40.0);
    CHECK(si.track(1).phase == SoundInPhase::listening);

    // A load: LOADING, then refused: the red line, the track as it was.
    const auto serial = si.load_started(1, LoadOrigin::file, "VOX.MP3", 50.0);
    CHECK(si.track(1).phase == SoundInPhase::loading);
    CHECK(pun::ui::sound_in_text(si.track(1), s.tracks[1], s.take_length, 2).status == "LOADING VOX.MP3...");
    si.load_failed(1, serial, "LOAD FAILED: UNSUPPORTED FILE: VOX.MP3", 60.0);
    CHECK(si.track(1).phase == SoundInPhase::listening);
    CHECK(pun::ui::sound_in_text(si.track(1), s.tracks[1], s.take_length, 2).error ==
          "LOAD FAILED: UNSUPPORTED FILE: VOX.MP3");
    si.action(1);
    CHECK(si.track(1).error.empty());

    // A newer load makes the older one stale.
    const auto first = si.load_started(1, LoadOrigin::file, "A.WAV", 70.0);
    const auto second = si.load_started(1, LoadOrigin::recent, "take-1", 80.0);
    si.load_failed(1, first, "LOAD FAILED: OLD", 90.0);
    CHECK(si.track(1).phase == SoundInPhase::loading);
    CHECK(si.track(1).error.empty());
    LoadInfo info;
    info.origin = LoadOrigin::recent;
    info.bars = 2.0;
    si.load_done(1, second, info, s, 100.0);
    CHECK(si.track(1).phase == SoundInPhase::analyzing);
    const auto steps = pun::ui::checklist(si.track(1), s.tracks[1]);
    CHECK(steps.front().text == "READ 2.00 BARS");

    // A take on the track makes a load still on its way stale too.
    const auto third = si.load_started(1, LoadOrigin::file, "B.WAV", 110.0);
    (void)fold_event(s, Event::make_take(1, TakeResult::kept, 2, 1000, 0));
    (void)si.update(s, 120.0);
    CHECK_FALSE(si.current(1, third));
}

TEST_CASE("sound in: the state line by source, the take lengths, the root and levels", "[ui][sound-in]")
{
    pun::ui::SoundInTrack t;
    pun::ui::TrackView v;
    pun::ui::TakeLengthView lengths;
    CHECK(pun::ui::sound_in_text(t, v, lengths, 2).status == "NO SOURCE: PICK ONE TO LISTEN, OR LOAD");
    v.source = TrackSource::stereo(2);
    const auto lost = pun::ui::sound_in_text(t, v, lengths, 2);
    CHECK(lost.status == "NO SIGNAL: IN 3-4 IS NOT ON THE DEVICE");
    CHECK(lost.status_lavender);
    v.source = TrackSource::master();
    const auto listening = pun::ui::sound_in_text(t, v, lengths, 2);
    CHECK(listening.status == "LISTENING ON MST: THE LAST 30 S, ALWAYS");
    // REC and the three KEEPs (issue #98).
    CHECK(listening.rec_title == "REC");
    CHECK(listening.rec_line == "TAP: START. AGAIN: KEEP IT");
    CHECK_FALSE(listening.recording);
    CHECK(listening.keep[0].label == "1 BAR");
    CHECK(listening.keep[1].label == "2 BARS");
    CHECK(listening.keep[2].label == "4 BARS");
    CHECK(listening.keep_reason.empty());
    // A KEEP that does not fit is crossed out, with its reason.
    lengths.fits = {true, true, false, false};
    lengths.reasons = {"", "", "4 BARS = 32.00 S > 30.00 S BUFFER", "8 BARS = 64.00 S > 30.00 S BUFFER"};
    const auto slow = pun::ui::sound_in_text(t, v, lengths, 2);
    CHECK(slow.keep[1].fits);
    CHECK_FALSE(slow.keep[2].fits);
    CHECK(slow.keep_reason == "4 BARS = 32.00 S > 30.00 S BUFFER");
    v.source = TrackSource::none();
    CHECK(pun::ui::sound_in_text(t, v, lengths, 2).rec_line == "NO SOURCE: REC KEEPS NOTHING");

    CHECK(pun::ui::note_name(60) == "C3"); // 0021
    CHECK(pun::ui::note_name(57) == "A2"); // 220 Hz
    v.root_origin = pun::engine::RootOrigin::unknown;
    CHECK(pun::ui::root_text(v) == "ROOT UNKNOWN: C3 = ORIGINAL PITCH");
    v.root_origin = pun::engine::RootOrigin::by_hand;
    v.root_note = 50;
    v.root_cents = -12.4f;
    CHECK(pun::ui::root_text(v) == "ROOT D2 -12 CT (BY HAND)");

    CHECK(pun::ui::level_db_text(0.0f) == "-INF");
    CHECK(pun::ui::level_db_text(0.5f) == "-6.0");
    CHECK(pun::ui::level_db_text(1.0f) == "0.0");
    CHECK(pun::ui::level_db_text(1.2f) == "+1.6");
    CHECK(pun::ui::level_fraction(1.0f) == 1.0f);
    CHECK(pun::ui::level_fraction(0.001f) == 0.0f); // -60 dB
}

TEST_CASE("sound in: the block fits a 960 px column at 1280 and spreads at 1920; 44 px targets", "[ui][sound-in]")
{
    // 1280 x 800 and 1920 x 1080 with the bottom row at 220 (the frame's SOUND block).
    for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}, std::pair{1024, 292}}) {
        const auto l = pun::ui::layout_sound_in(w, h);
        std::vector<Rect> parts{l.source, l.monitor, l.level, l.load, l.rec, l.reason, l.status};
        for (const auto& k : l.keep) {
            parts.push_back(k);
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            INFO("width " << w << " part " << i);
            CHECK(inside(parts[i], w, h));
            CHECK((parts[i].h >= pun::ui::sound_in::control_h || i == 5 || i == 6)); // not the two lines
            for (std::size_t j = i + 1; j < parts.size(); ++j) {
                CHECK_FALSE(overlap(parts[i], parts[j]));
            }
        }
        CHECK(l.level.w >= 200);
        // Issue #98: REC and the KEEPs share the big row, as tall; REC is the big one.
        CHECK(l.rec.h >= pun::ui::sound_in::rec_min_h);
        CHECK(l.rec.w >= 2 * l.keep[0].w);
        for (const auto& k : l.keep) {
            CHECK(k.y == l.rec.y);
            CHECK(k.h == l.rec.h);
            CHECK(k.w >= pun::ui::sound_in::keep_min_w);
        }
        CHECK(l.keep[2].right() == l.load.right()); // to the block's right edge
        CHECK(l.status.bottom() <= h);
    }
}

TEST_CASE("sound in: RECENT SOUNDS rows, OPEN FILE... last, whole-row scrolling and the MIDI highlight",
          "[ui][sound-in]")
{
    pun::ui::RecentList list;
    CHECK(list.count() == 1);
    CHECK(list.is_open_file(0));
    list.set_rows(pun::ui::demo_recent_rows(1'800'000'000'000));
    REQUIRE(list.count() == 7);
    CHECK(list.is_open_file(6));

    // Four rows fit at 220.
    const auto l = pun::ui::layout_recent(1736, 220);
    CHECK(l.visible == 4);
    CHECK(l.up.h >= 44);
    CHECK_FALSE(l.header.empty());
    CHECK(pun::ui::layout_recent(1736, 64).visible == 1);
    CHECK(pun::ui::layout_recent(1736, 400).visible == 8);
    // Issue #439 (ADR 0461): no HUM key; the rows and the arrows take the
    // whole width, at every height.
    for (const int height : {64, 220, 400}) {
        INFO(height);
        const auto h = pun::ui::layout_recent(960, height);
        CHECK(h.down.right() <= 960 - pun::ui::recent::pad);
        CHECK(h.down.right() >= 960 - pun::ui::recent::pad - 4);
        CHECK((h.header.empty() || h.header.right() == 960 - pun::ui::recent::pad));
        CHECK(h.up.w >= h.up.h); // never narrower than tall
        CHECK(h.down.w >= h.down.h);
    }

    CHECK(list.scroll(10, 4));
    CHECK(list.offset() == 3); // the last page: rows 3-5 and OPEN FILE...
    CHECK(list.item_in_slot(3) == std::optional<std::size_t>(6));
    CHECK_FALSE(list.item_in_slot(4));
    CHECK(list.scroll(-1, 4));
    CHECK(list.offset() == 2);

    // MIDI: next goes to the first, then down; it brings the row into view.
    list.set_offset(0, 4);
    list.move_highlight(1, 4);
    CHECK(list.highlight() == std::optional<std::size_t>(0));
    for (int i = 0; i < 5; ++i) {
        list.move_highlight(1, 4);
    }
    CHECK(list.highlight() == std::optional<std::size_t>(5));
    CHECK(list.offset() == 2);
    list.move_highlight(1, 4);
    list.move_highlight(1, 4);
    CHECK(list.highlight() == std::optional<std::size_t>(6)); // OPEN FILE..., the end

    const std::int64_t now = 1'800'000'000'000;
    CHECK(pun::ui::when_text(now - 20'000, now) == "JUST NOW");
    CHECK(pun::ui::when_text(now - 13 * 60'000, now) == "13 MIN AGO");
    CHECK(pun::ui::when_text(now - 3 * 3'600'000, now) == "3 H AGO");
    CHECK(pun::ui::when_text(now - 2 * 86'400'000LL, now) == "2 D AGO");
    CHECK(pun::ui::when_text(1795443901123, now) == "2026-11-23");
    CHECK(pun::ui::bars_text(4.0000013) == "4.00 BARS");
}

TEST_CASE("sound in: every part has a name MIDI learn binds, and back", "[ui][sound-in]")
{
    std::vector<SoundAction> all{{SoundActionKind::rec},         {SoundActionKind::source},
                                 {SoundActionKind::monitor},     {SoundActionKind::load},
                                 {SoundActionKind::recent_prev}, {SoundActionKind::recent_next},
                                 {SoundActionKind::recent_load}, {SoundActionKind::open_file}};
    for (const std::uint32_t b : pun::ui::sound_in::keep_bars) {
        all.push_back({SoundActionKind::keep, static_cast<int>(b)});
    }
    for (const auto& a : all) {
        const auto name = pun::ui::sound_action_name(a);
        INFO(name);
        CHECK(pun::ui::parse_sound_action(name) == std::optional<SoundAction>(a));
    }
    // Issue #98: the names the issue gives.
    CHECK(pun::ui::sound_action_name({SoundActionKind::rec}) == "sound_rec");
    CHECK(pun::ui::sound_action_name({SoundActionKind::keep, 1}) == "sound_keep_1");
    CHECK(pun::ui::sound_action_name({SoundActionKind::keep, 2}) == "sound_keep_2");
    CHECK(pun::ui::sound_action_name({SoundActionKind::keep, 4}) == "sound_keep_4");
    // The STOP actions before it still act: STOP as KEEP 4, a take length as that KEEP.
    CHECK(pun::ui::parse_sound_action("sound_stop") == std::optional<SoundAction>({SoundActionKind::keep, 4}));
    CHECK(pun::ui::parse_sound_action("sound_take_2") == std::optional<SoundAction>({SoundActionKind::keep, 2}));
    CHECK_FALSE(pun::ui::parse_sound_action("sound_take_8"));
    CHECK_FALSE(pun::ui::parse_sound_action("sound_keep_8"));
    CHECK_FALSE(pun::ui::parse_sound_action("sound_take_3"));
    CHECK_FALSE(pun::ui::parse_sound_action("track_add"));
    for (const char* demo : {"armed", "recording", "nearcap", "analyzingrec"}) {
        CHECK(pun::ui::parse_sound_in_demo(demo).has_value());
    }
    CHECK_FALSE(pun::ui::parse_sound_in_demo("bogus").has_value());
}

TEST_CASE("sound in: a mapping learned before REC / KEEP is migrated to them", "[ui][sound-in]")
{
    pun::engine::Mapping m;
    const auto bind = [&](std::string control, std::string app) {
        m.bindings.push_back({std::move(control), pun::engine::app_action(std::move(app))});
    };
    bind("midi:ch1:note:36", "sound_stop");
    bind("midi:ch1:note:37", "sound_take_1");
    bind("midi:ch1:note:38", "sound_take_2");
    bind("midi:ch1:note:39", "sound_take_4");
    bind("midi:ch1:note:40", "sound_take_8");
    bind("midi:ch1:note:41", "shape_stop_into_b");
    bind("midi:ch1:note:42", "play");
    m.bindings.push_back({"key:A", pun::engine::play_note_action(60)});
    REQUIRE(pun::ui::migrate_take_actions(m) == 6);
    REQUIRE(m.bindings.size() == 7); // sound_take_8 dropped: no 8 bars tile
    CHECK(m.bindings[0].action.app == "sound_keep_4");
    CHECK(m.bindings[1].action.app == "sound_keep_1");
    CHECK(m.bindings[2].action.app == "sound_keep_2");
    CHECK(m.bindings[3].action.app == "sound_keep_4");
    CHECK(m.bindings[4].control == "midi:ch1:note:41");
    CHECK(m.bindings[4].action.app == "shape_keep_into_b_4");
    CHECK(m.bindings[5].action.app == "play");
    CHECK(m.bindings[6].action.type == pun::engine::ActionType::play_note);
    // Each still parses to what it does now; a second pass changes nothing.
    CHECK(pun::ui::parse_sound_action(m.bindings[0].action.app) == std::optional<SoundAction>({SoundActionKind::keep, 4}));
    CHECK(pun::ui::parse_shape_action(m.bindings[4].action.app).has_value());
    CHECK(pun::ui::migrate_take_actions(m) == 0);
}

TEST_CASE("sound in: REC in the view state and on the tile: elapsed, time left, near the cap, then the take",
          "[ui][sound-in]")
{
    ViewState s;
    s.tracks[0].source = TrackSource::stereo(0);
    s.take_length.sample_rate = 48000.0;
    s.take_length.limit_seconds = 30.0;
    SoundIn si;
    (void)si.update(s, 0.0);

    // Started at engine frame 96000; the playhead's blocks move the time on.
    (void)fold_event(s, Event::make_take_rec(0, true, false, 0, 96000));
    (void)fold_event(s, Event::make_playhead(0, 0.0, 96000 + 355200)); // 7.4 s later
    CHECK(s.tracks[0].take_recording);
    CHECK(s.tracks[0].take_rec_start == 96000);
    REQUIRE(si.update(s, 10.0));
    CHECK(si.track(0).phase == SoundInPhase::recording);
    CHECK(si.shows_sound_in(s, 0));
    const auto cell = pun::ui::cell_look(s.tracks[0], pun::ui::CellContext{}); // the TRACKS row's cell
    CHECK(cell.state == "TAKE REC");
    CHECK(cell.frame == pun::ui::CellFrame::doubled);
    const double elapsed = pun::ui::take_rec_elapsed(s, 0);
    CHECK(std::abs(elapsed - 7.4) < 1e-9);
    auto text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2, 4, elapsed);
    CHECK(text.recording);
    CHECK(text.rec_elapsed == "7.4 S");
    CHECK(text.rec_left == "22.6 S LEFT");
    CHECK(text.rec_line == "TAP: STOP AND KEEP");
    CHECK_FALSE(text.near_cap);
    CHECK(std::abs(text.rec_fraction - 7.4f / 30.0f) < 1e-6f);
    CHECK(text.status == "RECORDING ON IN 1-2: TAP REC TO STOP AND KEEP");

    // A KEEP armed while REC runs: REC shows, the KEEP tile is armed.
    (void)fold_event(s, Event::make_take_armed(0, true, 2, 1));
    (void)si.update(s, 20.0);
    CHECK(si.track(0).phase == SoundInPhase::recording);
    text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2, 4, elapsed);
    CHECK(text.keep[0].armed);
    CHECK(text.status == "RECORDING ON IN 1-2: TAP REC TO STOP AND KEEP. 1 BAR KEPT AT THE BAR LINE");
    (void)fold_event(s, Event::make_take_armed(0, false, 0, 1));
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 1, 96000, 0));
    (void)si.update(s, 30.0);
    CHECK(si.track(0).phase == SoundInPhase::analyzing); // the KEEP's take
    CHECK(s.tracks[0].take_recording);                    // REC runs on

    // Near the cap: the last 5 s; the time never goes past 30 s.
    (void)fold_event(s, Event::make_playhead(0, 0.0, 96000 + 26 * 48000 + 4800));
    text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2, 4, pun::ui::take_rec_elapsed(s, 0));
    CHECK(text.rec_elapsed == "26.1 S");
    CHECK(text.rec_left == "3.9 S LEFT");
    CHECK(text.near_cap);
    CHECK(text.rec_line == "STOPS AT 30 S");
    (void)fold_event(s, Event::make_playhead(0, 0.0, 96000 + 31 * 48000));
    CHECK(pun::ui::take_rec_elapsed(s, 0) == 30.0);

    // The cap stops it, keeping 30 s: the checklist says so.
    (void)fold_event(s, Event::make_take_rec(0, false, true, 0, 96000 + 30 * 48000));
    CHECK_FALSE(s.tracks[0].take_recording);
    CHECK(s.tracks[0].take_rec_capped);
    CHECK(pun::ui::take_rec_elapsed(s, 0) == 0.0);
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 0, 30 * 48000, 0));
    CHECK(s.tracks[0].last_take_bars == 0);
    CHECK(s.tracks[0].last_take_frames == 30u * 48000u);
    (void)si.update(s, 40.0);
    CHECK(si.track(0).phase == SoundInPhase::analyzing);
    const auto steps = pun::ui::checklist(si.track(0), s.tracks[0]);
    CHECK(steps.front().text == "RECORDED 30.00 S (STOPPED AT THE 30 S LIMIT)");

    // REC's take event leaves a KEEP armed as it is.
    (void)fold_event(s, Event::make_take_armed(0, true, 4, 2));
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 0, 4800, 0));
    CHECK(s.tracks[0].take_armed);
    CHECK(pun::ui::rec_elapsed_text(0.09) == "0.0 S");
    CHECK(pun::ui::rec_left_text(0.01) == "0.1 S LEFT");
}

TEST_CASE("sound in: the view model sends STOP, sets the take length with its reason, and publishes a sound",
          "[ui][sound-in]")
{
    Engine engine;
    engine.prepare(rate, block);
    std::vector<Command> sent;
    ViewModel model(engine, [&](const Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });
    (void)model.update(0.0);
    CHECK(model.state().take_length.chosen == 4);
    CHECK(model.state().take_length.fits[3]); // 8 bars at 120 BPM: 16 s

    REQUIRE(model.press_stop(0));
    REQUIRE(sent.back().type == CommandType::stop_take);
    CHECK_FALSE(model.press_stop(16));
    // Issue #98: REC and KEEP N through the sink; the limit and the rate polled.
    REQUIRE(model.press_take_rec(3, pun::engine::SoundSlot::b));
    CHECK(sent.back().type == CommandType::stop_take);
    CHECK(sent.back().payload.stop_take.rec);
    CHECK(sent.back().payload.stop_take.track == 3);
    CHECK(sent.back().payload.stop_take.into == 1);
    REQUIRE(model.press_keep(0, 2));
    CHECK_FALSE(sent.back().payload.stop_take.rec);
    CHECK(sent.back().payload.stop_take.bars == 2);
    CHECK_FALSE(model.press_keep(0, 3));
    CHECK_FALSE(model.press_take_rec(16));
    CHECK(model.state().take_length.limit_seconds == 30.0);
    CHECK(model.state().take_length.sample_rate == rate);

    // At 60 BPM, 8 bars are 32 s: refused with the reason, and crossed out.
    REQUIRE(engine.push_command(Command::make_set_tempo(60.0)));
    // The new tempo takes over at the grid's next beat.
    std::vector<float> l(block), r(block);
    float* out[] = {l.data(), r.data()};
    for (int i = 0; i < 100; ++i) {
        engine.render(nullptr, 0, out, 2, block);
    }
    const auto refused = model.set_take_length(0, 8);
    CHECK_FALSE(refused.fits);
    CHECK(refused.reason() == "8 BARS = 32.00 S > 30.00 S BUFFER");
    CHECK_FALSE(model.state().take_length.fits[3]);
    CHECK(model.state().take_length.reasons[3] == "8 BARS = 32.00 S > 30.00 S BUFFER");
    REQUIRE(model.set_take_length(0, 2).fits);
    CHECK(model.state().take_length.chosen == 2); // at once
    CHECK(engine.take_length(0) == 2);

    // A loaded sound: the track's instrument, shown at once; the master stays.
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    snapshot->master_gain = engine.master_gain();
    snapshot->zone.sample = pun::engine::Sample::make_mono(rate, std::vector<float>(4800, 0.25f));
    REQUIRE(model.publish_sound(5, std::move(snapshot)));
    CHECK(model.state().tracks[5].has_sound);
    CHECK(engine.playing_sound(5, pun::engine::SoundSlot::a) != nullptr);
    CHECK_FALSE(model.publish_sound(16, std::make_unique<pun::engine::ProjectSnapshot>()));
}

TEST_CASE("sound in: a take end to end: STOP arms, keeps 2 bars at the bar line, is analysed, LOADED, SHAPE",
          "[ui][sound-in]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    SoundIn si;
    REQUIRE(model.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(130.0)));
    double ms = 0.0;
    const auto frame = [&](double step = 20.0) {
        ms += step;
        (void)model.update(ms);
        (void)si.update(model.state(), ms);
    };
    frame();
    CHECK(si.shows_sound_in(model.state(), 0));
    std::int64_t now = 0;
    render_to(engine, now, bar_frame(2, 130.0) + 300);
    frame();

    // KEEP 2 BARS (as the block's tile does, issue #98): armed until the bar line.
    si.action(0);
    REQUIRE(model.press_keep(0, 2));
    render_to(engine, now, now + block);
    frame();
    CHECK(si.track(0).phase == SoundInPhase::armed);
    CHECK(model.state().tracks[0].take_armed);

    render_to(engine, now, bar_frame(3, 130.0) + 2 * block);
    frame();
    REQUIRE(engine.last_take(0).result == TakeResult::kept);
    CHECK(engine.last_take(0).bars == 2);
    CHECK(si.track(0).phase == SoundInPhase::analyzing);
    CHECK(model.state().tracks[0].has_sound);

    // The key: A2 (the tone), then LOADED, then SHAPE by itself.
    while (engine.analyze_key_next()) {
    }
    frame(400.0);
    CHECK(si.track(0).phase == SoundInPhase::loaded);
    CHECK(model.state().tracks[0].root_note == 57); // A2, C3 = 60
    CHECK(pun::ui::sound_in_text(si.track(0), model.state().tracks[0], model.state().take_length, 2).status ==
          "LOADED  ROOT A2 +00 CT (DETECTED)");
    frame(1000.0);
    CHECK_FALSE(si.shows_sound_in(model.state(), 0));

    // A KEEP on a track with no source: NOTHING TO KEEP at once.
    REQUIRE(model.press_keep(2, 1));
    render_to(engine, now, now + bar_frame(1, 130.0) + block);
    frame();
    CHECK(si.track(2).phase == SoundInPhase::nothing_to_keep);
}

TEST_CASE("sound in: a REC take end to end: a tap starts, the elapsed time runs, a tap stops and keeps it",
          "[ui][sound-in]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    SoundIn si;
    REQUIRE(model.set_track_source(0, TrackSource::stereo(0)));
    double ms = 0.0;
    const auto frame = [&] {
        ms += 20.0;
        (void)model.update(ms);
        (void)si.update(model.state(), ms);
    };
    frame();
    std::int64_t now = 0;
    render_to(engine, now, 10 * block);
    frame();

    REQUIRE(model.press_take_rec(0));
    const std::int64_t start = now; // due at the next block's first frame
    render_to(engine, now, start + 120000); // 2.5 s
    frame();
    CHECK(si.track(0).phase == SoundInPhase::recording);
    CHECK(model.state().tracks[0].take_recording);
    const double elapsed = pun::ui::take_rec_elapsed(model.state(), 0);
    CHECK(elapsed > 2.48);
    CHECK(elapsed <= 2.5);

    REQUIRE(model.press_take_rec(0));
    const std::int64_t stop = now;
    render_to(engine, now, now + 2 * block);
    frame();
    CHECK_FALSE(model.state().tracks[0].take_recording);
    const auto take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.start == start);
    CHECK(take.end == stop);
    CHECK(take.bars == 0);
    CHECK(si.track(0).phase == SoundInPhase::analyzing);
    CHECK(pun::ui::checklist(si.track(0), model.state().tracks[0]).front().text == "RECORDED 2.50 S");
}

TEST_CASE("sound in: a file, a broken file and a RECENT SOUNDS pick load end to end, off the message thread",
          "[ui][sound-in]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempFolder folder;
    Engine engine(manual_config());
    engine.prepare(rate, block);
    pun::platform::TakeLibrarySettings ls;
    ls.folder = folder.path / "library";
    ls.background = false;
    ls.free_space = [](const fs::path&) -> std::optional<std::uintmax_t> { return std::uintmax_t{1} << 40; };
    pun::platform::TakeLibrary library(ls);
    pun::platform::RecentSoundsSettings rs;
    rs.folder = ls.folder;
    rs.background = false;
    pun::platform::RecentSounds recent(rs);
    library.set_listener([&recent](const pun::platform::TakeWrite& w) { recent.take_written(w); });
    engine.set_take_sink(&library);

    ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    SoundIn si;
    pun::app::SoundLoader loader(model, si);
    std::vector<std::string> messages;
    loader.post_message = [&](const std::string& text, pun::ui::MessageKind) { messages.push_back(text); };
    // The loader stamps its results with the message thread's clock: so does
    // this frame, moved on by `step` each time.
    double ms = 0.0;
    double ahead = 0.0;
    const auto frame = [&](double step = 20.0) {
        ahead += step;
        ms = juce::Time::getMillisecondCounterHiRes() + ahead;
        (void)model.update(ms);
        (void)si.update(model.state(), ms);
    };
    frame();
    const auto settle = [&](std::size_t track) {
        // The loader's thread is manual here: process(), then the result comes
        // back through callAsync.
        (void)recent.process();
        return pun::test::pump_messages_until([&] { return si.track(track).phase != SoundInPhase::loading; },
                                              std::chrono::seconds(5));
    };

    // Not attached: nothing.
    CHECK_FALSE(loader.load_file(folder.path / "x.wav", 1, ms));
    loader.attach(engine, &library, &recent);

    // A WAV file (OPEN FILE..., or a drop): LOADING, then ANALYZING... on its
    // track, which plays it; no OK.
    pun::test::AudioBuffer wav(44100.0, 2, 44100);
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = 0; i < wav.channels[c].size(); ++i) {
            wav.channels[c][i] = 0.4f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(i) / 44100.0));
        }
    }
    const auto file = folder.path / "breaks.wav";
    pun::test::write_wav(file, wav);
    REQUIRE(loader.load_file(file, 1, ms));
    CHECK(si.track(1).phase == SoundInPhase::loading);
    CHECK(si.track(1).load.name == "BREAKS.WAV");
    REQUIRE(settle(1));
    CHECK(si.track(1).phase == SoundInPhase::analyzing);
    CHECK(model.state().tracks[1].has_sound);
    REQUIRE(engine.playing_sound(1, pun::engine::SoundSlot::a) != nullptr);
    CHECK(si.track(1).load.converted); // 44.1 to 48 kHz
    const auto steps = pun::ui::checklist(si.track(1), model.state().tracks[1]);
    CHECK(steps[0].text == "READ WAV 32-BIT, 1.00 S");
    CHECK(steps[1].text == "CONVERTED FROM 44.1 KHZ");
    // A file loads at SPEED 1x with a 1/16 snap (ADR 0149), and the line says so.
    CHECK(steps[2].text == "SHAPED: SPEED X1, SNAP 1/16");
    REQUIRE(engine.track_zone(1).has_value());
    CHECK(engine.track_zone(1)->shape.mode == pun::engine::TimeMode::speed);
    CHECK(engine.track_zone(1)->shape.speed == 1.0);
    // The shaper and the analyser are manual here (their threads are off).
    while (engine.render_shape_next(1, pun::engine::SoundSlot::a) || engine.analyze_key_next(1, pun::engine::SoundSlot::a)) {
    }
    frame(400.0);
    CHECK(si.track(1).phase == SoundInPhase::loaded);
    CHECK(model.state().tracks[1].root_note == 57); // A2

    // A broken file: the red line, the track unchanged; on a track with a
    // sound, the bar's message too.
    const auto sound1 = engine.playing_sound(1, pun::engine::SoundSlot::a);
    REQUIRE(loader.load_file(folder.path / "vox.mp3", 1, ms));
    REQUIRE(settle(1));
    CHECK(si.track(1).error.rfind("LOAD FAILED: UNSUPPORTED FILE", 0) == 0);
    CHECK(engine.playing_sound(1, pun::engine::SoundSlot::a) == sound1);
    REQUIRE(messages.size() == 1);
    CHECK(messages[0] == si.track(1).error);

    // A kept take shows in RECENT SOUNDS; a pick loads it onto another track.
    REQUIRE(model.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    std::int64_t now = 0;
    render_to(engine, now, bar_frame(1, 120.0) + 300);
    REQUIRE(model.press_stop(0));
    render_to(engine, now, bar_frame(2, 120.0) + 2 * block);
    frame(); // issue #456: the take lands in the view model's frame
    REQUIRE(engine.last_take(0).result == TakeResult::kept);
    REQUIRE(library.process());
    (void)recent.process();
    const auto entries = recent.entries();
    REQUIRE(entries.size() == 1);
    REQUIRE(loader.load_recent(entries[0], 3, ms));
    CHECK(si.track(3).phase == SoundInPhase::loading);
    REQUIRE(settle(3));
    CHECK(si.track(3).phase == SoundInPhase::analyzing);
    CHECK(si.track(3).load.origin == LoadOrigin::recent);
    const auto picked = engine.playing_sound(3, pun::engine::SoundSlot::a);
    REQUIRE(picked != nullptr);
    CHECK(picked->frames() == engine.last_take(0).frames);
    // Takes start at SPEED 1x (ADR 0148), a pick too; the lines say so.
    REQUIRE(engine.track_zone(3).has_value());
    CHECK(engine.track_zone(3)->shape.mode == pun::engine::TimeMode::speed);
    const auto pick_steps = pun::ui::checklist(si.track(3), model.state().tracks[3]);
    CHECK(pick_steps.size() >= 2);
    CHECK(pick_steps[1].text == "SHAPED: SPEED X1, SNAP 1/16");
    // The take itself (track 1's): SPEED 1x, and its line on a take's checklist.
    REQUIRE(engine.track_zone(0).has_value());
    CHECK(engine.track_zone(0)->shape.mode == pun::engine::TimeMode::speed);
    CHECK(engine.track_zone(0)->shape.speed == 1.0);
    pun::ui::SoundInTrack take;
    take.load.origin = LoadOrigin::take;
    take.load.bars = 1.0;
    const auto take_steps = pun::ui::checklist(take, model.state().tracks[0]);
    CHECK(take_steps[0].text == "KEPT 1 BAR");
    CHECK(take_steps[1].text == "SHAPED: SPEED X1, SNAP 1/16");
    // A pick with a shape of its own says that one.
    pun::ui::SoundInTrack shaped;
    shaped.load.origin = LoadOrigin::recent;
    shaped.load.bars = 2.0;
    shaped.load.mode = pun::engine::TimeMode::bars;
    CHECK(pun::ui::checklist(shaped, model.state().tracks[3])[1].text == "SHAPED: BARS, SNAP 1/16");
    shaped.load.mode = pun::engine::TimeMode::speed;
    shaped.load.speed = 1.5;
    CHECK(pun::ui::checklist(shaped, model.state().tracks[3])[1].text == "SHAPED: SPEED X1.5, SNAP 1/16");
    shaped.load.mode = pun::engine::TimeMode::seconds;
    CHECK(pun::ui::checklist(shaped, model.state().tracks[3])[1].text == "SHAPED: SECONDS, ZERO-X");

    // A newer load on the same track: the older result is dropped.
    REQUIRE(loader.load_file(folder.path / "first.mp3", 4, ms));
    REQUIRE(loader.load_file(file, 4, ms));
    (void)recent.process();
    REQUIRE(pun::test::pump_messages_until([&] { return si.track(4).phase == SoundInPhase::analyzing; },
                                           std::chrono::seconds(5)));
    CHECK(si.track(4).error.empty());

    // LOAD A from SHAPE (issue #102): into track 1's A over its sound; the
    // rest of the zone and A's time mode stay, SOUND IN does not show.
    {
        auto z = *engine.track_zone(1);
        z.amp.attack_seconds = 0.25;
        z.direction = pun::engine::PlayDirection::reverse;
        z.shape = pun::engine::in_time_mode(*z.source, z.shape, pun::engine::TimeMode::speed);
        z.shape.speed = 1.5;
        REQUIRE(model.publish_zone(1, z));
    }
    const auto old_a = engine.track_zone(1)->source;
    messages.clear();
    frame(5000.0);
    const auto phase = si.track(1).phase;
    REQUIRE(loader.load_file(file, 1, ms, pun::engine::SoundSlot::a, true));
    CHECK(si.track(1).phase == phase); // no LOADING
    REQUIRE(messages.size() == 1);
    CHECK(messages[0] == "LOADING BREAKS.WAV INTO A");
    (void)recent.process();
    REQUIRE(pun::test::pump_messages_until([&] { return engine.track_zone(1)->source != old_a; },
                                           std::chrono::seconds(5)));
    const auto za = *engine.track_zone(1);
    CHECK(za.amp.attack_seconds == 0.25);
    CHECK(za.direction == pun::engine::PlayDirection::reverse);
    CHECK(za.shape.mode == pun::engine::TimeMode::speed);
    CHECK(za.shape.speed == 1.0);
    CHECK(za.shape.start == 0);
    CHECK(za.shape.end < 0);
    REQUIRE(messages.size() == 2);
    CHECK(messages[1] == "breaks.wav LOADED INTO A"); // the sound's name, as LOAD INTO B
    frame(5000.0); // past LOADED of the earlier load
    CHECK_FALSE(si.shows_sound_in(model.state(), 1));
}

TEST_CASE("sound in: a take over a sound from SHAPE stays in SHAPE; NOTHING TO KEEP goes to the message slot (#102)",
          "[ui][sound-in]")
{
    ViewState s;
    SoundIn si;
    (void)si.update(s, 0.0);
    s.tracks[0].has_sound = true; // SHAPE shows
    // KEEP A over the sound: kept, no ANALYZING..., SHAPE stays.
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 1, 96000, 0));
    CHECK(s.tracks[0].last_take_over_sound);
    (void)si.update(s, 10.0);
    CHECK(si.track(0).phase == SoundInPhase::listening);
    CHECK_FALSE(si.shows_sound_in(s, 0));
    CHECK(si.take_messages().empty());
    // No source: NOTHING TO KEEP in the message slot, once.
    (void)fold_event(s, Event::make_take(0, TakeResult::nothing_to_keep, 1, 0, 0));
    (void)si.update(s, 20.0);
    CHECK_FALSE(si.shows_sound_in(s, 0));
    auto m = si.take_messages();
    REQUIRE(m.size() == 1);
    CHECK(m[0].text == "NOTHING TO KEEP: NO SOURCE");
    CHECK(m[0].kind == pun::ui::MessageKind::failure);
    CHECK(si.take_messages().empty());
    // With a source: silence.
    s.tracks[0].source = TrackSource::stereo(0);
    (void)fold_event(s, Event::make_take(0, TakeResult::nothing_to_keep, 1, 0, 0));
    (void)si.update(s, 30.0);
    m = si.take_messages();
    REQUIRE(m.size() == 1);
    CHECK(m[0].text == "NOTHING TO KEEP: SILENCE");
    // An empty track (SOUND IN shows): its first take still goes ANALYZING....
    (void)fold_event(s, Event::make_take(1, TakeResult::kept, 1, 96000, 0));
    CHECK_FALSE(s.tracks[1].last_take_over_sound);
    (void)si.update(s, 40.0);
    CHECK(si.track(1).phase == SoundInPhase::analyzing);
}

TEST_CASE("sound in: a kept take with a silent side says which side plays on both, once (#295)", "[ui][sound-in]")
{
    // ADR 0337: the take event's channels (0 STEREO, 1 L, 2 R).
    CHECK(pun::ui::one_side_silent_text(0).empty());
    CHECK(pun::ui::one_side_silent_text(1) == "ONE SIDE SILENT: PLAYING L ON BOTH");
    CHECK(pun::ui::one_side_silent_text(2) == "ONE SIDE SILENT: PLAYING R ON BOTH");
    CHECK(pun::ui::one_side_silent_text(3).empty());

    ViewState s;
    SoundIn si;
    (void)si.update(s, 0.0);
    s.tracks[0].has_sound = true; // SHAPE shows
    // A KEEP over the sound whose right side was silent: L on both, info.
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 1, 96000, 0, 0, 0, 1));
    CHECK(s.tracks[0].last_take_channels == 1);
    (void)si.update(s, 10.0);
    auto m = si.take_messages();
    REQUIRE(m.size() == 1);
    CHECK(m[0].text == "ONE SIDE SILENT: PLAYING L ON BOTH");
    CHECK(m[0].kind == pun::ui::MessageKind::info);
    (void)si.update(s, 20.0);
    CHECK(si.take_messages().empty()); // once
    // A take with both sides: nothing to say.
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 1, 96000, 0, 0, 0, 0));
    (void)si.update(s, 30.0);
    CHECK(si.take_messages().empty());
    // REC into B with a silent left side: R. Nothing kept says nothing.
    (void)fold_event(s, Event::make_take(0, TakeResult::kept, 0, 96000, 0, 0, 1, 2));
    (void)si.update(s, 40.0);
    m = si.take_messages();
    REQUIRE(m.size() == 1);
    CHECK(m[0].text == "ONE SIDE SILENT: PLAYING R ON BOTH");
    // The first take of an empty track (SOUND IN shows, ANALYZING...) says it too.
    (void)fold_event(s, Event::make_take(1, TakeResult::kept, 1, 96000, 0, 0, 0, 2));
    (void)si.update(s, 50.0);
    CHECK(si.track(1).phase == SoundInPhase::analyzing);
    m = si.take_messages();
    REQUIRE(m.size() == 1);
    CHECK(m[0].text == "ONE SIDE SILENT: PLAYING R ON BOTH");
}

TEST_CASE("SOUND IN on an input without the input permission says why", "[sound-in][android]")
{
    // Issue #274: Android's RECORD_AUDIO refused: the input is silent.
    pun::ui::SoundInText text;
    text.status = "LISTENING ON IN 1-2";
    pun::ui::note_input_refused(text, pun::engine::TrackSource::stereo(0), true);
    CHECK(text.status == pun::ui::input_refused_status);
    CHECK(text.error == pun::ui::input_refused_text);

    pun::ui::SoundInText untouched;
    untouched.status = "LOADED";
    pun::ui::note_input_refused(untouched, pun::engine::TrackSource::none(), true); // not on an input
    pun::ui::note_input_refused(untouched, pun::engine::TrackSource::mono(0), false); // allowed
    CHECK(untouched.status == "LOADED");
    CHECK(untouched.error.empty());
}

TEST_CASE("the view model reports the input permission refused", "[sound-in][android]")
{
    pun::engine::Engine engine;
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    CHECK_FALSE(model.state().input_refused);
    model.report_input_refused(true);
    CHECK(model.state().input_refused);
    model.report_input_refused(false);
    CHECK_FALSE(model.state().input_refused);
}
