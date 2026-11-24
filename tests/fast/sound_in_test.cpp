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
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/ui/sound_in.hpp>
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

    // STOP armed: the countdown.
    (void)fold_event(s, Event::make_take_armed(0, true, 3, 4));
    REQUIRE(si.update(s, 10.0));
    CHECK(si.track(0).phase == SoundInPhase::armed);
    auto text = pun::ui::sound_in_text(si.track(0), s.tracks[0], s.take_length, 2);
    CHECK(text.armed);
    CHECK(text.beats == 4);
    CHECK(text.beats_lit == 3);
    CHECK(text.stop_line == "ARMED: KEEPS 4 BARS AT THE BAR LINE");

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
    CHECK(pun::ui::sound_in_text(t, v, lengths, 2).status == "LISTENING ON MST: THE LAST 30 S, ALWAYS");
    lengths.effective = 2;
    CHECK(pun::ui::sound_in_text(t, v, lengths, 2).stop_line == "KEEP LAST 2 BARS");
    lengths.effective = 1;
    CHECK(pun::ui::sound_in_text(t, v, lengths, 2).stop_line == "KEEP LAST 1 BAR");

    CHECK(pun::ui::root_name(60) == "C3"); // 0021
    CHECK(pun::ui::root_name(57) == "A2"); // 220 Hz
    v.root_origin = pun::engine::RootOrigin::unknown;
    CHECK(pun::ui::root_text(v) == "ROOT UNKNOWN: PLAYS ON C3");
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
    for (const auto [w, h] : {std::pair{960, 372}, std::pair{1440, 652}, std::pair{1024, 292}}) {
        const auto l = pun::ui::layout_sound_in(w, h);
        std::vector<Rect> parts{l.source, l.monitor, l.level, l.load, l.stop};
        for (const auto& t : l.take) {
            parts.push_back(t);
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            INFO("width " << w << " part " << i);
            CHECK(inside(parts[i], w, h));
            CHECK(parts[i].h >= pun::ui::sound_in::control_h);
            for (std::size_t j = i + 1; j < parts.size(); ++j) {
                CHECK_FALSE(overlap(parts[i], parts[j]));
            }
        }
        CHECK(l.level.w >= 200);
        CHECK(l.stop.h >= pun::ui::sound_in::stop_min_h);
        CHECK(l.take[0].w >= pun::ui::sound_in::control_h);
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
    std::vector<SoundAction> all{{SoundActionKind::stop},        {SoundActionKind::source},
                                 {SoundActionKind::monitor},     {SoundActionKind::load},
                                 {SoundActionKind::recent_prev}, {SoundActionKind::recent_next},
                                 {SoundActionKind::recent_load}, {SoundActionKind::open_file}};
    for (const std::uint32_t b : pun::engine::take_lengths) {
        all.push_back({SoundActionKind::take_length, static_cast<int>(b)});
    }
    for (const auto& a : all) {
        const auto name = pun::ui::sound_action_name(a);
        INFO(name);
        CHECK(pun::ui::parse_sound_action(name) == std::optional<SoundAction>(a));
    }
    CHECK(pun::ui::sound_action_name({SoundActionKind::take_length, 8}) == "sound_take_8");
    CHECK_FALSE(pun::ui::parse_sound_action("sound_take_3"));
    CHECK_FALSE(pun::ui::parse_sound_action("track_add"));
    CHECK(pun::ui::parse_sound_in_demo("armed").has_value());
    CHECK_FALSE(pun::ui::parse_sound_in_demo("bogus").has_value());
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
    REQUIRE(model.set_take_length(0, 2).fits);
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

    // STOP (as the block's tile does): armed until the bar line.
    si.action(0);
    REQUIRE(model.press_stop(0));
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

    // STOP on a track with no source: NOTHING TO KEEP at once.
    REQUIRE(model.press_stop(2));
    render_to(engine, now, now + bar_frame(1, 130.0) + block);
    frame();
    CHECK(si.track(2).phase == SoundInPhase::nothing_to_keep);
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

    // A newer load on the same track: the older result is dropped.
    REQUIRE(loader.load_file(folder.path / "first.mp3", 4, ms));
    REQUIRE(loader.load_file(file, 4, ms));
    (void)recent.process();
    REQUIRE(pun::test::pump_messages_until([&] { return si.track(4).phase == SoundInPhase::analyzing; },
                                           std::chrono::seconds(5)));
    CHECK(si.track(4).error.empty());
}
