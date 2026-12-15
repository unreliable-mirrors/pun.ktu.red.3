// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TOP BAR's logic (issue #79; ADR 0070, 0071, 0061, 0020): tempo nudge,
// typing and TAP; the CPU levels; the KEYS readout; the message slot; MIDI
// learn on the bar; the layout at 1280 / 1366 / 1920 / 2560 / 3440 / 5120 and in
// full-screen visuals; and the view model's CPU alarm and tempo.

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/cpu_monitor.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <vector>

using pun::engine::ControlEvent;
using pun::engine::Event;
using pun::ui::BarPart;
using pun::ui::BarWidth;
using pun::ui::CpuLevel;
using pun::ui::CpuMonitor;

TEST_CASE("top bar: tempo nudges by 1.00 or 0.10 (Shift) within 20.00-300.00")
{
    using pun::ui::nudge_tempo;
    CHECK(nudge_tempo(120.0, +1, false) == 121.0);
    CHECK(nudge_tempo(120.0, -1, false) == 119.0);
    CHECK(nudge_tempo(120.0, +1, true) == Catch::Approx(120.1));
    CHECK(nudge_tempo(120.37, -1, true) == Catch::Approx(120.27));
    CHECK(nudge_tempo(300.0, +1, false) == 300.0);
    CHECK(nudge_tempo(20.05, -1, true) == 20.0);
    CHECK(pun::ui::clamp_tempo(123.456) == Catch::Approx(123.46));
    CHECK(pun::ui::clamp_tempo(1000.0) == 300.0);
    CHECK(pun::ui::clamp_tempo(-5.0) == 20.0);
}

TEST_CASE("top bar: + is the 1.00 step where Shift types it; Shift with - and = is 0.10 (issue #373)")
{
    using pun::ui::tempo_key;
    const auto is = [](std::optional<pun::ui::TempoKey> k, int direction, bool fine) {
        return k && k->direction == direction && k->fine == fine;
    };
    // US layout: - and = plain are 1.00; Shift+- (_) is 0.10 down; Shift+= types
    // + (Windows: the key '=', macOS: '+'), the 1.00 step up as - is down.
    CHECK(is(tempo_key(U'-', U'-', false, false), -1, false));
    CHECK(is(tempo_key(U'=', U'=', false, false), +1, false));
    CHECK(is(tempo_key(U'-', U'_', true, false), -1, true));
    CHECK(is(tempo_key(U'_', U'_', true, false), -1, true));
    CHECK(is(tempo_key(U'=', U'+', true, false), +1, false));
    CHECK(is(tempo_key(U'+', U'+', true, false), +1, false));
    // A key that types = with Shift (no + on it): Shift is the fine step.
    CHECK(is(tempo_key(U'=', U'=', true, false), +1, true));
    CHECK(is(tempo_key(U'=', U'\0', true, false), +1, true));
    // A layout with its own + key (German): plain 1.00; Shift (it types *) 0.10.
    CHECK(is(tempo_key(U'+', U'+', false, false), +1, false));
    CHECK(is(tempo_key(U'+', U'*', true, false), +1, true));
    // The keypad's - and + need no Shift: with it, 0.10 both ways.
    CHECK(is(tempo_key(U'+', U'+', false, true), +1, false));
    CHECK(is(tempo_key(U'+', U'+', true, true), +1, true));
    CHECK(is(tempo_key(U'-', U'-', true, true), -1, true));
    // Other keys: nothing.
    CHECK_FALSE(tempo_key(U'A', U'a', false, false));
    CHECK_FALSE(tempo_key(U'1', U'!', true, false));
    CHECK_FALSE(tempo_key(U'\0', U'\0', true, false));
}

TEST_CASE("top bar: typing a tempo replaces it, Enter sets it, Esc keeps the old one")
{
    pun::ui::TempoTyping t;
    CHECK_FALSE(t.key('1')); // not typing
    t.begin(120.0);
    CHECK(t.active());
    CHECK(t.fresh());
    CHECK(t.text() == "120.00");
    CHECK_FALSE(t.key('x')); // refused, still fresh
    CHECK(t.fresh());
    CHECK(t.key('9'));       // the first key replaces the value
    CHECK(t.text() == "9");
    CHECK(t.key('8'));
    CHECK(t.key('.'));
    CHECK_FALSE(t.key('.')); // one dot
    CHECK(t.key('5'));
    CHECK(t.key('2'));
    CHECK_FALSE(t.key('1')); // two decimals
    CHECK(t.text() == "98.52");
    t.backspace();
    CHECK(t.text() == "98.5");
    const auto v = t.commit();
    REQUIRE(v.has_value());
    CHECK(*v == Catch::Approx(98.5));
    CHECK_FALSE(t.active());

    SECTION("three digits at most before the dot; out of range is clamped")
    {
        t.begin(120.0);
        CHECK(t.key('9'));
        CHECK(t.key('9'));
        CHECK(t.key('9'));
        CHECK_FALSE(t.key('9'));
        CHECK(*t.commit() == 300.0);
        t.begin(120.0);
        CHECK(t.key('5'));
        CHECK(*t.commit() == 20.0);
    }
    SECTION("Enter without typing, an empty field or Esc change nothing")
    {
        t.begin(120.0);
        CHECK_FALSE(t.commit().has_value());
        t.begin(120.0);
        t.backspace(); // clears the shown value
        CHECK(t.text().empty());
        CHECK_FALSE(t.commit().has_value());
        t.begin(120.0);
        CHECK(t.key('.'));
        CHECK_FALSE(t.commit().has_value());
        t.begin(120.0);
        CHECK(t.key('1'));
        t.cancel();
        CHECK_FALSE(t.active());
        CHECK_FALSE(t.commit().has_value());
    }
    SECTION("a trailing dot and a leading dot are read")
    {
        t.begin(120.0);
        (void)t.key('1');
        (void)t.key('3');
        (void)t.key('0');
        (void)t.key('.');
        CHECK(*t.commit() == 130.0);
    }
}

TEST_CASE("top bar: TAP averages the last four intervals and starts over after a pause")
{
    pun::ui::TapTempo tap;
    CHECK_FALSE(tap.tap(1000.0).has_value()); // one tap: no tempo yet
    auto bpm = tap.tap(1500.0);
    REQUIRE(bpm.has_value());
    CHECK(*bpm == Catch::Approx(120.0));
    (void)tap.tap(2000.0);
    bpm = tap.tap(2600.0); // intervals 500, 500, 600: mean 533.3 ms
    CHECK(*bpm == Catch::Approx(112.5));
    // Only the last four intervals count.
    for (double t = 3000.0; t <= 5000.0; t += 400.0) {
        bpm = tap.tap(t);
    }
    CHECK(*bpm == Catch::Approx(150.0));
    CHECK(tap.taps() == 5);
    // A pause longer than 3.1 s starts over.
    CHECK_FALSE(tap.tap(9000.0).has_value());
    CHECK(tap.taps() == 1);
    // 20 BPM (3 s a beat) is still tappable; 300 caps.
    CHECK(*tap.tap(12000.0) == Catch::Approx(20.0));
    tap.reset();
    (void)tap.tap(0.0);
    CHECK(*tap.tap(100.0) == 300.0);
}

TEST_CASE("top bar: CPU is OK below 70%, HIGH at 70-84%, ALARM at 85% for a second or on a dropout")
{
    CpuMonitor cpu;
    CHECK(cpu.level() == CpuLevel::ok);
    cpu.second(0.69f, 0.5f);
    CHECK(cpu.level() == CpuLevel::ok);
    cpu.second(0.70f, 0.5f);
    CHECK(cpu.level() == CpuLevel::high);
    cpu.second(0.95f, 0.6f); // a spike, not a whole second: HIGH
    CHECK(cpu.level() == CpuLevel::high);
    cpu.second(0.50f, 0.4f);
    CHECK(cpu.level() == CpuLevel::ok);

    // A whole second at 85%: ALARM, latched while the load falls again.
    cpu.second(0.90f, 0.86f);
    CHECK(cpu.level() == CpuLevel::alarm);
    cpu.second(0.10f, 0.05f);
    CHECK(cpu.level() == CpuLevel::alarm);
    CHECK(cpu.alarm_dropouts() == 0);
    cpu.clear(); // a tap
    CHECK(cpu.level() == CpuLevel::ok);

    // Any dropout: ALARM at once, counting them until tapped.
    cpu.dropouts(0);
    CHECK(cpu.level() == CpuLevel::ok);
    cpu.dropouts(2);
    CHECK(cpu.level() == CpuLevel::alarm);
    CHECK(cpu.alarm_dropouts() == 2);
    cpu.dropouts(3);
    CHECK(cpu.alarm_dropouts() == 3);
    cpu.clear();
    CHECK(cpu.alarm_dropouts() == 0);
    CHECK(cpu.level() == CpuLevel::ok);
    cpu.dropouts(3); // no new one
    CHECK(cpu.level() == CpuLevel::ok);
    cpu.dropouts(4);
    CHECK(cpu.alarm_dropouts() == 1);

    // The history: the worst of each second, newest first, 60 kept.
    CHECK(cpu.history(0) == 0.10f);
    CHECK(cpu.history(1) == 0.90f);
    for (int i = 0; i < 100; ++i) {
        cpu.second(static_cast<float>(i) / 100.0f, 0.0f);
    }
    CHECK(cpu.history_size() == CpuMonitor::history_seconds);
    CHECK(cpu.history(0) == 0.99f);
    CHECK(cpu.history(59) == 0.40f);
    CHECK(cpu.history(60) == 0.0f);
}

TEST_CASE("top bar: the KEYS readout shows the notes held at the input, the octave and the velocity")
{
    pun::engine::InputMapper mapper;
    std::vector<pun::engine::Command> out;
    auto press = [&](std::string_view control, float v, std::uint32_t source) {
        auto e = ControlEvent::press(control, v);
        e.source = source;
        mapper.handle(e, out);
    };
    auto view = pun::ui::keys_view(mapper);
    CHECK(view.chips.empty());
    CHECK(view.velocity == 0);
    CHECK(view.octave == 0);

    press("key:D", 1.0f, 1);             // E3 = 64, computer
    press("midi:ch1:note:48", 0.5f, 2);  // C2, MIDI
    press("midi:ch1:note:64", 0.25f, 2); // E3 from MIDI too
    view = pun::ui::keys_view(mapper);
    REQUIRE(view.chips.size() == 2);
    CHECK(view.chips[0] == pun::ui::KeyChip{48, false}); // sorted, outlined
    CHECK(view.chips[1] == pun::ui::KeyChip{64, true});  // held by both: filled
    CHECK(view.velocity == 32);                          // the last note's, 0.25 x 127

    auto up = ControlEvent::press("key:Up", 1.0f);
    up.source = 1;
    mapper.handle(up, out);
    CHECK(pun::ui::keys_view(mapper).octave == 1);
    CHECK(pun::ui::note_name(60) == "C3"); // C3 = 60 (ADR 0021, #94)
    CHECK(pun::ui::note_name(61) == "C#3");
    CHECK(pun::ui::note_name(21) == "A-1");
}

TEST_CASE("top bar: the message slot keeps the newest line until an action or a tap")
{
    pun::ui::MessageSlot m;
    CHECK_FALSE(m.shown());
    const auto s0 = m.serial();
    m.post("NO AUDIO DEVICE", pun::ui::MessageKind::failure);
    m.post("MAPPING SAVED", pun::ui::MessageKind::info); // the newest wins
    CHECK(m.shown());
    CHECK(m.text() == "MAPPING SAVED");
    CHECK(m.kind() == pun::ui::MessageKind::info);
    CHECK(m.serial() != s0);
    m.action();
    CHECK_FALSE(m.shown());
    m.post("X", pun::ui::MessageKind::failure);
    m.tap();
    CHECK_FALSE(m.shown());
    const auto s1 = m.serial();
    m.clear(); // nothing shown: nothing changes
    CHECK(m.serial() == s1);
}

TEST_CASE("top bar: MIDI learn binds a MIDI control to a bar action, with its tag")
{
    using pun::ui::learn_tag_text;
    CHECK(learn_tag_text("midi:ch1:cc:21") == "CC21");
    CHECK(learn_tag_text("midi:ch10:note:36") == "N36");
    CHECK(learn_tag_text("midi:ch1:pitch") == "PB");
    CHECK(learn_tag_text("key:Escape") == "ESC");
    CHECK(learn_tag_text("key:Space") == "SPACE");

    auto m = pun::engine::default_mapping();
    CHECK_FALSE(pun::ui::learned_tag(m, pun::ui::bar_action::play).has_value());
    CHECK(pun::ui::learned_tag(m, pun::ui::bar_action::panic) == "ESC ESC"); // the built-in Esc Esc

    // Only MIDI presses and axes are learned.
    CHECK_FALSE(pun::ui::learnable_control(ControlEvent::press("key:A", 1.0f)).has_value());
    CHECK_FALSE(pun::ui::learnable_control(ControlEvent::release("midi:ch1:note:60")).has_value());
    CHECK(pun::ui::learnable_control(ControlEvent::axis("midi:ch1:cc:21", 0.3f)) == "midi:ch1:cc:21");

    pun::ui::LearnSession learn;
    CHECK_FALSE(learn.take(ControlEvent::press("midi:ch1:note:60", 1.0f)).has_value()); // off
    learn.start();
    CHECK(learn.on());
    CHECK_FALSE(learn.take(ControlEvent::press("midi:ch1:note:60", 1.0f)).has_value()); // no part chosen
    learn.select(pun::ui::bar_action::play);
    CHECK_FALSE(learn.take(ControlEvent::press("key:A", 1.0f)).has_value());
    const auto learned = learn.take(ControlEvent::axis("midi:ch1:cc:21", 1.0f));
    REQUIRE(learned.has_value());
    CHECK(learned->control == "midi:ch1:cc:21");
    CHECK(learned->app == "play");
    CHECK(learn.target().empty()); // the next tap picks another part
    CHECK(learn.on());

    m = pun::ui::learn_binding(m, learned->control, learned->app);
    CHECK(pun::ui::learned_tag(m, "play") == "CC21");
    CHECK(m.bindings.front().action == pun::engine::app_action("play"));
    // Learning again moves it; a control bound to another action is taken over.
    m = pun::ui::learn_binding(m, "midi:ch1:cc:22", "play");
    CHECK(pun::ui::learned_tag(m, "play") == "CC22");
    m = pun::ui::learn_binding(m, "midi:ch1:cc:22", "tap");
    CHECK_FALSE(pun::ui::learned_tag(m, "play").has_value());
    CHECK(pun::ui::learned_tag(m, "tap") == "CC22");
    // The patterns stay: other CCs still set their parameters.
    pun::engine::InputMapper mapper(m);
    REQUIRE(mapper.find("midi:ch1:cc:23") != nullptr);
    CHECK(mapper.find("midi:ch1:cc:23")->action.type == pun::engine::ActionType::set_parameter);
    m = pun::ui::forget_binding(m, "tap");
    CHECK_FALSE(pun::ui::learned_tag(m, "tap").has_value());
    learn.toggle();
    CHECK_FALSE(learn.on());
}

namespace {

void check_bar(const pun::ui::TopBarLayout& l, int width)
{
    std::vector<pun::ui::Rect> shown;
    for (std::size_t i = 0; i < pun::ui::bar_part_count; ++i) {
        const auto& r = l.parts[i];
        if (r.empty()) {
            continue;
        }
        INFO("part " << i << " at width " << width);
        CHECK(r.y == 2);
        CHECK(r.h == 44); // 44 in 48
        CHECK(r.x >= 0);
        CHECK(r.right() <= width);
        if (pun::ui::is_pressable(static_cast<BarPart>(i)) && static_cast<BarPart>(i) != BarPart::message) {
            CHECK(r.w >= 44);
        }
        for (const auto& other : shown) {
            CHECK((r.right() <= other.x || other.right() <= r.x)); // no overlap
        }
        shown.push_back(r);
    }
}

} // namespace

TEST_CASE("top bar: the layout at 1280, 1366, 1920 and 2560 keeps every part at 44 px, only the message grows")
{
    using pun::ui::layout_top_bar;
    for (int width : {1280, 1366, 1600, 1920, 2400, 2560, 3840}) {
        check_bar(layout_top_bar({width, false, false, false}), width);
        check_bar(layout_top_bar({width, false, false, true}), width);
        check_bar(layout_top_bar({width, true, true, false}), width);
    }

    const auto full = layout_top_bar({1920, false, false, false});
    CHECK(full.width_class == BarWidth::full);
    CHECK(full[BarPart::logo].x == 4);
    CHECK(full[BarPart::panic].right() == 1916); // PANIC in the top-right corner
    CHECK(full[BarPart::sync].empty()); // folded into the tempo below 2560 (the meter tile, ADR 0323)
    CHECK_FALSE(full[BarPart::view_b].empty());
    CHECK(full[BarPart::time].empty());
    // Issue #371: with the ? and the Q tile, as wide as before the ?: the
    // startup line (NO AUDIO DEVICE: SETTINGS IN THE LOGO MENU) fits.
    CHECK(full[BarPart::message].w >= 214);
    CHECK(layout_top_bar({2560, false, false, false})[BarPart::message].w >= 226);
    // The ? (issue #366): right of the message slot at every width, 44 px
    // or more; at 1920 and over a message leaves it, in full-screen visuals
    // it is not in the strip.
    for (const int width : {1280, 1366, 1920, 2560, 5120}) {
        const auto bar = layout_top_bar({width, false, false, false});
        INFO("width " << width);
        CHECK(bar[BarPart::help].w >= 44);
        CHECK(bar[BarPart::help].x > bar[BarPart::message].right());
        CHECK(bar[BarPart::help].right() < bar[BarPart::keys].x);
    }
    CHECK_FALSE(layout_top_bar({1920, false, false, true})[BarPart::help].empty());
    CHECK(layout_top_bar({1920, true, true, false})[BarPart::help].empty());
    // Fixed widths: the same at 1920 and 2400, only the message grows.
    const auto wider = layout_top_bar({2400, false, false, false});
    CHECK(wider[BarPart::keys].w == full[BarPart::keys].w);
    CHECK(wider[BarPart::message].w == full[BarPart::message].w + 480);
    // At 1920 a message does not cover KEYS.
    CHECK_FALSE(layout_top_bar({1920, false, false, true})[BarPart::keys].empty());

    const auto medium = layout_top_bar({1366, false, false, false});
    CHECK(medium.width_class == BarWidth::medium);
    CHECK(medium[BarPart::sync].empty()); // folded into the tempo label
    CHECK(medium[BarPart::master].w < full[BarPart::master].w); // shorter, never dropped
    CHECK(medium[BarPart::master].w > 0);
    CHECK(medium[BarPart::panic].right() == 1362);
    // The meter tile (ADR 0323) takes 50 px of it, the ? (issue #366) 50
    // and the Q tile (issue #371) 50, the last paid for by narrower tiles;
    // below 1920 a message covers ? and KEYS anyway, so the slot is empty
    // space until one shows.
    CHECK(medium[BarPart::message].w >= 28);
    // Below 1920 a message covers ? and KEYS until it clears: as wide as it
    // was before the ?.
    const auto covered = layout_top_bar({1366, false, false, true});
    CHECK(covered[BarPart::keys].empty());
    CHECK(covered[BarPart::help].empty());
    CHECK(covered[BarPart::message].right() == medium[BarPart::keys].right());
    CHECK(covered[BarPart::message].w >= 234);

    const auto compact = layout_top_bar({1280, false, false, false});
    CHECK(compact.width_class == BarWidth::compact);
    CHECK(compact[BarPart::view_b].empty()); // one view toggle
    CHECK(compact[BarPart::logo].w < medium[BarPart::logo].w); // the logo stacks
    CHECK(compact[BarPart::message].w >= 50);
    CHECK(layout_top_bar({1280, false, false, true})[BarPart::message].w >= 256); // over ? and KEYS
    CHECK(compact[BarPart::panic].right() == 1276);

    const auto wide = layout_top_bar({2560, false, false, false});
    CHECK(wide.width_class == BarWidth::wide);
    CHECK_FALSE(wide[BarPart::time].empty());
    CHECK_FALSE(wide[BarPart::scene].empty());
    CHECK_FALSE(wide[BarPart::cpu_history].empty());
    CHECK_FALSE(wide[BarPart::sync].empty());

    // Full-screen visuals: only the top-right strip; the alert joins it.
    const auto strip = layout_top_bar({1920, true, false, false});
    CHECK(strip[BarPart::logo].empty());
    CHECK(strip[BarPart::play].empty());
    CHECK(strip[BarPart::alert].empty());
    CHECK(strip[BarPart::panic].right() == 1916);
    CHECK(strip[BarPart::vis].right() < strip[BarPart::panic].x);
    CHECK(strip[BarPart::tempo].right() < strip[BarPart::vis].x);
    CHECK(strip[BarPart::position].right() < strip[BarPart::tempo].x);
    const auto alert = layout_top_bar({1920, true, true, false});
    CHECK(alert[BarPart::alert].right() < alert[BarPart::position].x);
}

TEST_CASE("top bar: fluid at any width, no cap: at 3440 and 5120 the message slot takes the extra width")
{
    using pun::ui::layout_top_bar;
    const auto base = layout_top_bar({2560, false, false, false});
    for (const int width : {3440, 5120}) {
        const auto bar = layout_top_bar({width, false, false, false});
        check_bar(bar, width);
        CHECK(bar.width_class == BarWidth::wide);
        CHECK(bar[BarPart::logo].x == 4);
        CHECK(bar[BarPart::panic].right() == width - 4); // the bar spans the window
        CHECK(bar[BarPart::message].x == base[BarPart::message].x);
        CHECK(bar[BarPart::message].w == base[BarPart::message].w + (width - 2560));
        // Everything after the message moves right with it, at its size.
        for (const auto p : {BarPart::time, BarPart::scene, BarPart::keys, BarPart::master, BarPart::cpu, BarPart::vis,
                             BarPart::panic}) {
            CHECK(bar[p].w == base[p].w);
            CHECK(bar[p].x == base[p].x + (width - 2560));
        }
        // Full-screen visuals: the strip stays in the top-right corner.
        CHECK(layout_top_bar({width, true, false, false})[BarPart::panic].right() == width - 4);
    }
}

TEST_CASE("view model: a new tempo shows at once and is ON NEXT BEAT until the grid takes it")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    CHECK_FALSE(model.state().transport.tempo_pending());
    REQUIRE(model.set_tempo(133.0));
    CHECK(model.state().transport.tempo_bpm == 133.0); // at once
    CHECK(model.state().transport.tempo_pending());
    CHECK((model.update(16.0) & pun::ui::dirty_transport) != 0);
    // Render to the grid's next beat (0.5 s at 120).
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    for (int block = 0; block < 48000 / 512; ++block) {
        engine.render(outputs, 2, 512);
    }
    (void)model.update(32.0);
    CHECK(model.state().transport.tempo_bpm == 133.0);
    CHECK_FALSE(model.state().transport.tempo_pending());
}

TEST_CASE("top bar: the position number is the song's: 001.1 before PLAY and armed, counting, held after STOP")
{
    using pun::ui::song_position;
    using pun::ui::SongPosition;
    pun::ui::TransportView t;
    t.bar = 7; // the grid runs all the time; the number ignores it (0125)
    t.beat = 2;
    CHECK(song_position(t) == SongPosition{0, 0}); // before the first PLAY: 001.1
    t.armed = true;
    t.song_beats = 13.5; // armed after an earlier run: 001.1, PLAY starts over
    CHECK(song_position(t) == SongPosition{0, 0});
    t.armed = false;
    t.playing = true;
    t.song_beats = 0.25;
    CHECK(song_position(t) == SongPosition{0, 0});
    t.song_beats = 5.0 - 1e-12; // a beat line a hair short still counts
    CHECK(song_position(t) == SongPosition{1, 1}); // 002.2
    t.song_beats = 15.99;
    CHECK(song_position(t) == SongPosition{3, 3}); // 004.4
    t.song_beats_per_bar = 3; // the song's meter (ADR 0323), from its anchor at 0
    CHECK(song_position(t) == SongPosition{5, 0}); // 006.1 in 3/4
    t.song_beats_per_bar = 4;
    t.playing = false; // STOP holds where it stopped
    t.song_beats = 22.0;
    t.bar = 40;
    CHECK(song_position(t) == SongPosition{5, 2}); // 006.3
    t.song_beats_per_bar = 0; // never divides by zero
    CHECK(song_position(t) == SongPosition{22, 0});
}

TEST_CASE("top bar: while it plays, the next beat's position is known (made ahead, issue #150)")
{
    using pun::ui::song_position_next;
    using pun::ui::SongPosition;
    pun::ui::TransportView t;
    t.beats_per_bar = 4;
    CHECK_FALSE(song_position_next(t).has_value()); // stopped: it holds
    t.playing = true;
    t.song_beats = 5.5; // 002.2
    CHECK(song_position_next(t) == SongPosition{1, 2}); // 002.3
    t.song_beats = 7.2; // 002.4: the bar line is next
    CHECK(song_position_next(t) == SongPosition{2, 0}); // 003.1
    t.song_beats_per_bar = 3;
    t.song_beats = 8.0; // 003.3 in 3/4
    CHECK(song_position_next(t) == SongPosition{3, 0});
    t.armed = true; // 001.1 with the countdown: nothing counts
    CHECK_FALSE(song_position_next(t).has_value());
}

TEST_CASE("view model: the song position counts from PLAY and holds on STOP while the grid runs on")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    double now = 0.0;
    const auto render_seconds = [&](double seconds) {
        for (int block = 0; block < static_cast<int>(seconds * 48000.0 / 512.0); ++block) {
            engine.render(outputs, 2, 512);
            now += 16.0;
            (void)model.update(now);
        }
    };
    const auto& tr = model.state().transport;
    render_seconds(1.3); // the grid ticks while stopped; the song stays at 001.1
    CHECK(tr.bar * 4 + tr.beat >= 2);
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{0, 0});

    REQUIRE(model.play());
    render_seconds(0.02);
    CHECK(tr.armed);
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{0, 0}); // armed: 001.1
    render_seconds(2.0); // the bar line comes within a bar (2 s at 120)
    REQUIRE(tr.playing);
    const auto playing = pun::ui::song_position(tr);
    CHECK(playing.bar * 4 + playing.beat >= 1);
    CHECK(playing.bar * 4 + playing.beat < 4 * 4);

    REQUIRE(model.stop());
    render_seconds(0.05);
    REQUIRE_FALSE(tr.playing);
    REQUIRE_FALSE(tr.armed);
    const auto held = pun::ui::song_position(tr);
    const std::uint32_t grid_before = tr.bar * 4 + tr.beat;
    render_seconds(1.5); // three grid beats later
    CHECK(tr.bar * 4 + tr.beat > grid_before);
    CHECK(pun::ui::song_position(tr) == held); // STOP holds it

    REQUIRE(model.play()); // PLAY again starts over from 001.1
    render_seconds(0.02);
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{0, 0});
    while (!tr.playing && now < 1e6) {
        render_seconds(0.02);
    }
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{0, 0}); // the first beat after the start
}

TEST_CASE("top bar: the meter tile reads 4/4 or 3/4, the new one pending until the bar line (ADR 0323)")
{
    using pun::ui::meter_tile_text;
    pun::ui::TransportView t;
    CHECK(pun::ui::meter_text(4) == "4/4");
    CHECK(pun::ui::meter_text(3) == "3/4");
    CHECK(meter_tile_text(t) == "4/4");
    CHECK_FALSE(t.meter_pending());
    t.set_beats_per_bar = 3; // tapped: waits for the grid's bar line
    CHECK(t.meter_pending());
    CHECK(meter_tile_text(t) == "\xe2\x86\x92" "3/4");
    t.beats_per_bar = 3; // landed
    CHECK_FALSE(t.meter_pending());
    CHECK(meter_tile_text(t) == "3/4");
    CHECK(pun::ui::switched_meter(4) == 3);
    CHECK(pun::ui::switched_meter(3) == 4);

    // A tile beside the tempo, after TAP, at every width; pressable.
    for (const int width : {1280, 1366, 1920, 2560}) {
        const auto bar = pun::ui::layout_top_bar({width, false, false, false});
        INFO(width);
        CHECK(bar[BarPart::meter].w >= 44);
        CHECK(bar[BarPart::meter].x > bar[BarPart::tap].right());
        CHECK(bar[BarPart::meter].right() < bar[BarPart::click].x);
    }
    CHECK(pun::ui::is_pressable(BarPart::meter));
    CHECK(pun::ui::layout_top_bar({1920, true, false, false})[BarPart::meter].empty()); // not in the full-screen strip
}

TEST_CASE("top bar: the Q tile shows the set's launch quantize and a tap cycles BAR, BEAT, NOW (ADR 0404)")
{
    using pun::engine::LaunchQuantize;
    using pun::ui::launch_q_text;
    using pun::ui::next_launch_q;
    CHECK(launch_q_text(LaunchQuantize::bar) == "BAR");
    CHECK(launch_q_text(LaunchQuantize::beat) == "BEAT");
    CHECK(launch_q_text(LaunchQuantize::immediate) == "NOW");
    CHECK(launch_q_text(LaunchQuantize::project) == "BAR"); // the project's is BAR
    CHECK(next_launch_q(LaunchQuantize::bar) == LaunchQuantize::beat);
    CHECK(next_launch_q(LaunchQuantize::beat) == LaunchQuantize::immediate);
    CHECK(next_launch_q(LaunchQuantize::immediate) == LaunchQuantize::bar);
    CHECK(next_launch_q(LaunchQuantize::project) == LaunchQuantize::beat);
    CHECK(pun::ui::bar_action::launch_q == "launch_q");

    // A tile after the meter, before CLICK, at every width class; pressable;
    // not in the full-screen strip.
    for (const int width : {1280, 1366, 1600, 1920, 2560, 3440}) {
        const auto bar = pun::ui::layout_top_bar({width, false, false, false});
        INFO(width);
        CHECK(bar[BarPart::launch_q].w >= 44);
        CHECK(bar[BarPart::launch_q].x > bar[BarPart::meter].right());
        CHECK(bar[BarPart::launch_q].right() < bar[BarPart::click].x);
        CHECK(pun::ui::layout_top_bar({width, false, false, true})[BarPart::launch_q] == bar[BarPart::launch_q]);
    }
    CHECK(pun::ui::is_pressable(BarPart::launch_q));
    CHECK(pun::ui::layout_top_bar({1920, true, false, false})[BarPart::launch_q].empty());
}

TEST_CASE("view model: the set's launch quantize is set on the engine and followed from it (ADR 0404)")
{
    using pun::engine::LaunchQuantize;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto& tr = model.state().transport;
    (void)model.update(0.0);
    CHECK(tr.launch_quantize == LaunchQuantize::bar);

    // From the Q tile: on the engine at once, shown at once, the set changed.
    const auto revision = engine.set_revision();
    model.set_launch_quantize(LaunchQuantize::beat);
    CHECK(engine.launch_quantize() == LaunchQuantize::beat);
    CHECK(tr.launch_quantize == LaunchQuantize::beat);
    CHECK(engine.set_revision() != revision);
    CHECK((model.update(16.0) & pun::ui::dirty_transport) != 0);
    // The same again changes nothing.
    const auto same = engine.set_revision();
    model.set_launch_quantize(LaunchQuantize::beat);
    CHECK(engine.set_revision() == same);

    // From elsewhere (the utility window, an opened set): the next update shows it.
    engine.set_launch_quantize(LaunchQuantize::immediate);
    CHECK((model.update(32.0) & pun::ui::dirty_transport) != 0);
    CHECK(tr.launch_quantize == LaunchQuantize::immediate);
    // Saved with the set.
    CHECK(engine.capture_set().transport.launch_quantize == LaunchQuantize::immediate);
}

TEST_CASE("view model: the meter switches at the bar line and the song position counts from it (ADR 0323)")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    double now = 0.0;
    const auto& tr = model.state().transport;
    const auto render_until = [&](auto done) {
        for (int block = 0; block < 100000 && !done(); ++block) {
            engine.render(outputs, 2, 512);
            now += 16.0;
            (void)model.update(now);
        }
    };
    (void)model.update(now);
    CHECK(tr.set_beats_per_bar == 4);
    REQUIRE(model.play());
    render_until([&] { return tr.playing; });
    render_until([&] { return tr.song_beats >= 5.2; }); // 002.2
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{1, 1});

    // A tap: 3/4 shows at once, pending until the bar line.
    REQUIRE(model.set_beats_per_bar(3));
    CHECK(tr.set_beats_per_bar == 3);
    CHECK(tr.meter_pending());
    CHECK(pun::ui::meter_tile_text(tr) == "\xe2\x86\x92" "3/4");
    (void)model.update(now);
    CHECK(tr.set_beats_per_bar == 3); // the engine has it as asked
    render_until([&] { return tr.song_beats >= 7.2; });
    CHECK(tr.meter_pending());
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{1, 3}); // 002.4: bar 2 ends in 4/4
    CHECK(pun::ui::song_position_next(tr) == pun::ui::SongPosition{2, 0});

    // The bar line at song beat 8: 3/4 from there, 003.1.
    render_until([&] { return tr.beats_per_bar == 3; });
    CHECK_FALSE(tr.meter_pending());
    CHECK(pun::ui::meter_tile_text(tr) == "3/4");
    CHECK(tr.song_meter_beat == 8.0);
    CHECK(tr.song_meter_bar == 2);
    render_until([&] { return tr.song_beats >= 8.2; });
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{2, 0}); // 003.1
    render_until([&] { return tr.song_beats >= 10.2; });
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{2, 2}); // 003.3
    CHECK(pun::ui::song_position_next(tr) == pun::ui::SongPosition{3, 0}); // 004.1 next: 3 beats a bar
    render_until([&] { return tr.song_beats >= 14.2; });
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{4, 0}); // 005.1
    // The grid's beat event says 3 beats a bar, its bar counted on from the anchor.
    CHECK(tr.beats_per_bar == 3);

    // STOP holds the position; a meter landing while stopped leaves it.
    REQUIRE(model.stop());
    render_until([&] { return !tr.playing; });
    const auto held = pun::ui::song_position(tr);
    REQUIRE(model.set_beats_per_bar(4));
    render_until([&] { return tr.beats_per_bar == 4; });
    CHECK(pun::ui::song_position(tr) == held);
    // PLAY again: 001.1 in 4/4.
    REQUIRE(model.play());
    render_until([&] { return tr.playing; });
    CHECK(tr.song_beats_per_bar == 4);
    render_until([&] { return tr.song_beats >= 4.2; });
    CHECK(pun::ui::song_position(tr) == pun::ui::SongPosition{1, 0});
}

TEST_CASE("view model: callbacks over budget and driver xruns raise the CPU alarm until it is cleared")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto& cpu = model.state().cpu;

    // The first second with callbacks warms up: an overrun there is not counted.
    engine.post_cpu_load(1.5f, 0);
    for (int i = 0; i < 9; ++i) {
        engine.post_cpu_load(0.1f, 0);
    }
    (void)model.update(0.0);
    engine.post_cpu_load(0.3f, 0);
    (void)model.update(1000.0);
    CHECK(cpu.overruns == 1);
    CHECK(cpu.monitor.level() == CpuLevel::high); // the worst of that second, 150%, but no alarm

    // From then on an overrun is a dropout: ALARM at once.
    engine.post_cpu_load(0.5f, 0);
    (void)model.update(1100.0);
    CHECK_FALSE(cpu.monitor.alarm());
    engine.post_cpu_load(1.2f, 0);
    CHECK((model.update(1200.0) & pun::ui::dirty_cpu) != 0);
    CHECK(cpu.monitor.level() == CpuLevel::alarm);
    CHECK(cpu.monitor.alarm_dropouts() == 1);
    model.clear_cpu_alarm();
    CHECK((model.update(1216.0) & pun::ui::dirty_cpu) != 0);
    CHECK(cpu.monitor.level() == CpuLevel::high); // back to the reading

    // Driver xruns: the first reading is the base; a rise is a dropout; -1 is "not reported".
    model.report_xruns(5);
    (void)model.update(1300.0);
    CHECK(cpu.xruns_reported);
    CHECK(cpu.monitor.alarm_dropouts() == 0);
    model.report_xruns(7);
    (void)model.update(1400.0);
    CHECK(cpu.xruns == 2);
    CHECK(cpu.monitor.level() == CpuLevel::alarm);
    CHECK(cpu.monitor.alarm_dropouts() == 2);
    model.report_xruns(0); // a new device: its count restarts
    (void)model.update(1500.0);
    CHECK(cpu.xruns == 2);
    model.report_xruns(-1);
    CHECK_FALSE(cpu.xruns_reported);

    // A whole second averaging 85% or more.
    model.clear_cpu_alarm();
    for (int i = 0; i < 10; ++i) {
        engine.post_cpu_load(0.9f, 0);
    }
    (void)model.update(2300.0);
    CHECK(cpu.monitor.level() == CpuLevel::alarm);
    CHECK(cpu.worst == Catch::Approx(1.2f)); // the second 1000-2300 had the 1.2 overrun
}

TEST_CASE("view model: a device's start-up xruns raise no CPU alarm, later ones do (issue #319)")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto& cpu = model.state().cpu;
    // A frame as the app runs it: the driver's count, then the update.
    const auto frame = [&](double now_ms, int xruns, std::uint64_t device_start, float load = 0.1f) {
        model.report_xruns(xruns, device_start);
        if (load > 0.0f) {
            engine.post_cpu_load(load, 0);
        }
        (void)model.update(now_ms);
    };

    // No device for a while; it starts at 900 ms, in the middle of a CPU window.
    frame(0.0, -1, 0, 0.0f);
    frame(900.0, 0, 1);
    frame(1400.0, 1, 1); // the start-up xrun
    CHECK(cpu.xruns == 1);
    frame(1890.0, 2, 1);
    frame(1900.0, 2, 1); // the first full second ends
    frame(1950.0, 2, 1);
    CHECK_FALSE(cpu.monitor.alarm());
    CHECK(cpu.monitor.alarm_dropouts() == 0);

    // After it: at once.
    frame(1960.0, 3, 1);
    CHECK(cpu.monitor.alarm());
    CHECK(cpu.monitor.alarm_dropouts() == 1);

    SECTION("a device with a lower count")
    {
        model.clear_cpu_alarm();
        frame(3000.0, 0, 2);
        frame(3500.0, 1, 2, 1.5f); // its start-up xrun, and an overrun
        frame(4000.0, 1, 2);
        frame(4100.0, 1, 2);
        CHECK_FALSE(cpu.monitor.alarm());
        frame(4200.0, 2, 2); // still below the first device's 3
        CHECK(cpu.monitor.alarm());
        CHECK(cpu.monitor.alarm_dropouts() == 1);
    }
    SECTION("a device with the same or a higher count")
    {
        model.clear_cpu_alarm();
        frame(3000.0, 3, 2);
        frame(3500.0, 4, 2);
        frame(4000.0, 4, 2);
        frame(5000.0, 9, 3);
        frame(6000.0, 9, 3);
        frame(6100.0, 9, 3);
        CHECK_FALSE(cpu.monitor.alarm());
        frame(6200.0, 10, 3);
        CHECK(cpu.monitor.alarm_dropouts() == 1);
    }
    SECTION("closed, then opened again: the first second starts with its callbacks")
    {
        model.clear_cpu_alarm();
        frame(3000.0, -1, 1, 0.0f);
        frame(3100.0, 0, 2, 0.0f); // started, no callback yet
        frame(5000.0, 0, 2);
        frame(5500.0, 1, 2);
        frame(6000.0, 1, 2);
        frame(6100.0, 1, 2);
        CHECK_FALSE(cpu.monitor.alarm());
        frame(6200.0, 2, 2);
        CHECK(cpu.monitor.alarm_dropouts() == 1);
    }
    SECTION("the count restarts without a new start")
    {
        model.clear_cpu_alarm();
        frame(3000.0, 0, 1);
        frame(3500.0, 1, 1);
        frame(4000.0, 1, 1);
        frame(4100.0, 1, 1);
        CHECK_FALSE(cpu.monitor.alarm());
        frame(4200.0, 2, 1);
        CHECK(cpu.monitor.alarm_dropouts() == 1);
    }
    SECTION("an alarm stays through a device change, with its count")
    {
        frame(3000.0, 0, 2);
        frame(4000.0, 0, 2);
        CHECK(cpu.monitor.alarm());
        CHECK(cpu.monitor.alarm_dropouts() == 1);
        frame(4100.0, 1, 2);
        CHECK(cpu.monitor.alarm_dropouts() == 2);
    }
}

TEST_CASE("note names: every place on screen names MIDI 60 C3 (ADR 0021)", "[ui][notes]")
{
    // The one function (issue #94): KEYS chips, the TRACKS IDLE line and
    // SOUND IN's root all go through it.
    CHECK(pun::ui::note_name(60) == "C3");
    CHECK(pun::ui::note_name(69) == "A3");
    CHECK(pun::ui::note_name(0) == "C-2");
    CHECK(pun::ui::note_name(127) == "G8");
    CHECK(pun::ui::note_name(-5) == "C-2"); // clamped
    CHECK(pun::ui::note_name(200) == "G8");

    // TRACKS: a kept sound's cell idles with its root.
    pun::ui::TrackView t;
    t.has_sound = true;
    t.root_note = 60;
    pun::ui::CellContext ctx;
    ctx.input_channels = 2;
    CHECK(pun::ui::cell_look(t, ctx).state == "IDLE C3");

    // SOUND IN: the root line.
    t.root_origin = pun::engine::RootOrigin::detected;
    t.root_cents = 0.0f;
    CHECK(pun::ui::root_text(t) == "ROOT C3 +00 CT (DETECTED)");
}
