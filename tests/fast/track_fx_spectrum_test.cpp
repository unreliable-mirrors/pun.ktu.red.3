// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The spectrum on TRACK FX (issue #225, ADR 0255): VIEW's place and the
// SPECTRUM layout at 1280 / 1920 and 220 / 400, the view and PRE / POST in
// TrackFxUi, the taps it wants, the learn actions,
// the demo states, and the demo's made-up mix
// (DemoAnalysisTaps) on a test clock: a bass, hats, POST darker than PRE.

#include <pun/engine/engine.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/spectrum.hpp>
#include <pun/ui/spectrum_demo.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::AnalysisPoint;
using pun::ui::BottomHeight;
using pun::ui::TrackFxUi;
using View = pun::ui::TrackFxUi::View;

TEST_CASE("track fx spectrum: VIEW in the CHAIN column, the spectrum in the slots' and the peek's place, the 8 heads "
          "above it, PRE / POST at its top right",
          "[track_fx][spectrum]")
{
    struct Case {
        int width;
        BottomHeight height;
        int area_w;   // about 690 at 1280, 1236 at 1920 (ADR 0255)
        bool wide;    // heads from 110 px: the ON square and a name
        int head_h;
    };
    for (const auto c : {Case{1096, BottomHeight::normal, 690, false, 44}, Case{1096, BottomHeight::grown, 690, false, 52},
                         Case{1736, BottomHeight::normal, 1236, true, 44}, Case{1736, BottomHeight::grown, 1236, true, 52}}) {
        INFO(c.width << " x " << static_cast<int>(c.height));
        for (std::size_t page = 0; page < 2; ++page) {
            const auto tab = pun::ui::layout_track_fx(c.width, c.height, page);
            const auto s = pun::ui::layout_track_fx_spectrum(tab);
            // VIEW between CHAIN (and the info at 400) and PAGE, 44 px (56 at 400).
            CHECK(tab.view.h == (c.height == BottomHeight::grown ? 56 : 44));
            CHECK(tab.view.w >= 44);
            CHECK(tab.view.y > tab.chain.bottom());
            CHECK(tab.page_tile.y > tab.view.bottom());
            // The slots' and the peek's room, whichever page.
            CHECK(s.area.x == std::min(tab.slots_area.x, tab.peek.x));
            CHECK(s.area.right() == std::max(tab.slots_area.right(), tab.peek.right()));
            CHECK(std::abs(s.area.w - c.area_w) <= 8);
            CHECK(s.area.right() < tab.end.x); // the channel end stays beside it
            for (std::size_t i = 0; i < pun::ui::track_fx_slots; ++i) {
                CHECK(s.heads[i].h == c.head_h);
                CHECK(s.heads[i].y == s.area.y);
                CHECK(pun::ui::track_fx_head_wide(s.heads[i]) == c.wide);
                if (i > 0) {
                    CHECK(s.heads[i].x == s.heads[i - 1].right() + pun::ui::track_fx::head_gap);
                }
            }
            CHECK(s.heads[7].right() <= s.area.right());
            if (!c.wide) {
                CHECK(s.heads[0].w >= 80); // 82 at 1280
            }
            CHECK(s.plot.y == s.heads[0].bottom() + pun::ui::track_fx::spec_gap);
            CHECK(s.plot.bottom() == s.area.bottom());
            CHECK(s.plot.x == s.area.x);
            CHECK(s.plot.w == s.area.w);
            // PRE / POST: 56 x 44 each, inside the plot's top right.
            CHECK(s.pre.w == 56);
            CHECK(s.post.w == 56);
            CHECK(s.pre.h == 44);
            CHECK(s.post.right() == s.plot.right() - 4);
            CHECK(s.pre.right() == s.post.x - 4);
            CHECK(s.pre.y == s.plot.y + 4);
            CHECK(s.taps().w == 116);
        }
    }
    // At 64: no VIEW, no spectrum.
    const auto folded = pun::ui::layout_track_fx(1736, BottomHeight::folded, 0);
    CHECK(folded.view.empty());
    CHECK(pun::ui::layout_track_fx_spectrum(folded).plot.empty());
}

TEST_CASE("track fx spectrum: VIEW flips SLOTS / SPECTRUM and closes a strip; a name, PAGE and a fold's tap go back to "
          "SLOTS; PRE / POST",
          "[track_fx][spectrum]")
{
    TrackFxUi ui;
    CHECK(ui.view() == View::slots);
    CHECK_FALSE(ui.pre()); // POST by default
    ui.toggle_view();
    CHECK(ui.view() == View::spectrum);
    ui.set_pre(true);
    CHECK(ui.pre());
    ui.show(5); // a tap on head 6's name
    CHECK(ui.view() == View::slots);
    CHECK(ui.page() == 1);
    CHECK(ui.pre()); // kept
    ui.toggle_view();
    ui.flip_page(); // PAGE
    CHECK(ui.view() == View::slots);
    CHECK(ui.page() == 0);
    ui.long_press(1);
    REQUIRE(ui.mode() == TrackFxUi::Mode::edit);
    ui.toggle_view();
    CHECK(ui.view() == View::spectrum);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.toggle_view();
    CHECK(ui.view() == View::slots);
}

TEST_CASE("track fx spectrum: the taps wanted while shown: the filled one at 220, both at 400, POST for an EQ picture",
          "[track_fx][spectrum]")
{
    using W = pun::ui::TrackFxSpectrumWants;
    TrackFxUi ui;
    const auto wants = [&](bool shown, BottomHeight h, bool eq) { return pun::ui::track_fx_spectrum_wants(shown, h, ui, eq); };
    // SLOTS: nothing, but POST at 400 while an EQ picture shows.
    CHECK(wants(true, BottomHeight::normal, false) == W{});
    CHECK(wants(true, BottomHeight::grown, false) == W{});
    CHECK(wants(true, BottomHeight::grown, true) == W{true, false});
    CHECK(wants(true, BottomHeight::normal, true) == W{});
    ui.toggle_view();
    CHECK(wants(true, BottomHeight::normal, false) == W{true, false});
    CHECK(wants(true, BottomHeight::grown, false) == W{true, true}); // the other dashed
    ui.set_pre(true);
    CHECK(wants(true, BottomHeight::normal, false) == W{false, true});
    CHECK(wants(true, BottomHeight::grown, true) == W{true, true});
    // Hidden or folded: nothing.
    CHECK(wants(false, BottomHeight::grown, true) == W{});
    CHECK(wants(true, BottomHeight::folded, true) == W{});

    CHECK(pun::ui::track_fx_spectrum_label("T03", false, false) == "T03 POST (INTO MAIN)");
    CHECK(pun::ui::track_fx_spectrum_label("T03", true, true) == "T03 PRE (BEFORE FX) \xc2\xb7 POST DASHED");
    CHECK(pun::ui::track_fx_spectrum_label("T03", false, true) == "T03 POST (INTO MAIN) \xc2\xb7 PRE DASHED");
}

TEST_CASE("track fx spectrum: VIEW and PRE / POST are the tab's learnable presses", "[track_fx][spectrum]")
{
    using K = pun::ui::TrackFxAction::Kind;
    for (const auto& [kind, name, words] : {std::tuple{K::view, "trackfx_view", "TRACK FX VIEW"},
                                            std::tuple{K::spectrum_pre, "trackfx_spectrum_pre", "TRACK FX SPECTRUM PRE"}}) {
        INFO(name);
        pun::ui::TrackFxAction a{kind};
        CHECK(pun::ui::track_fx_action_name(a) == name);
        a.track = 2; // never pinned
        CHECK(pun::ui::track_fx_action_name(a) == name);
        const auto parsed = pun::ui::parse_track_fx_action(name);
        REQUIRE(parsed);
        CHECK(parsed->kind == kind);
        CHECK_FALSE(parsed->track);
        CHECK_FALSE(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
        CHECK(pun::ui::app_action_words(name).text == words);
    }
}

TEST_CASE("track fx spectrum: the demo states", "[track_fx][spectrum]")
{
    const auto spec = pun::ui::parse_track_fx_demo("spec");
    REQUIRE(spec);
    CHECK(spec->spectrum);
    CHECK_FALSE(spec->pre);
    CHECK(spec->demo_audio);
    REQUIRE(spec->readout_hz);
    CHECK(*spec->readout_hz == 1200.0);
    CHECK(spec->fx.size() == 6); // n6's
    const auto pre = pun::ui::parse_track_fx_demo("specpre");
    REQUIRE(pre);
    CHECK(pre->pre);
    CHECK(pun::ui::parse_track_fx_demo("eq")->demo_audio);
    CHECK_FALSE(pun::ui::parse_track_fx_demo("n6")->demo_audio);
}

TEST_CASE("track fx spectrum: the demo's mix runs on its clock; a bass and hats, POST darker than PRE; MAIN too",
          "[track_fx][spectrum]")
{
    double now = 1000.0;
    pun::ui::DemoAnalysisTaps demo([&] { return now; });
    const auto pre = demo.add(AnalysisPoint::track_pre, 0);
    const auto post = demo.add(AnalysisPoint::track_post, 0);
    const auto main = demo.add(AnalysisPoint::main, 0);
    REQUIRE(pre.valid());
    REQUIRE(post.valid());
    REQUIRE(main.valid());
    std::vector<float> buffer(pun::ui::SpectrumTaps::read_frames);
    // Nothing yet: no time has passed.
    CHECK(demo.read(pre, buffer).frames == 0);
    now += 100.0; // 4800 frames
    auto r = demo.read(pre, buffer);
    CHECK(r.frames == 4800);
    CHECK(r.end == 4800);
    CHECK(r.sample_rate == 48000.0);
    now += 1000.0; // more than a read holds: the latest 8192
    r = demo.read(pre, buffer);
    CHECK(r.frames == 8192);
    CHECK(r.end == 52800);
    CHECK(std::any_of(buffer.begin(), buffer.end(), [](float v) { return v != 0.0f; }));

    // Analysed over two seconds: the bass's octave reads loud, the top far
    // below it; POST (a low-pass and a soft clip) has less at 12 kHz than PRE.
    pun::ui::SpectrumAnalyzer pa;
    pun::ui::SpectrumAnalyzer qa;
    pun::ui::SpectrumAnalyzer ma;
    for (int k = 0; k < 60; ++k) {
        now += 33.0;
        for (auto [id, a] : {std::pair{pre, &pa}, std::pair{post, &qa}, std::pair{main, &ma}}) {
            const auto read = demo.read(id, buffer);
            (void)a->feed(std::span<const float>(buffer).first(read.frames), read.end, read.sample_rate, now);
            (void)a->advance(now);
        }
    }
    CHECK(pa.analyses() > 30);
    const double bass = pun::ui::spectrum_x(110.0);
    const double top = pun::ui::spectrum_x(12000.0);
    CHECK(pa.level_at(bass) > -40.0f);
    CHECK(pa.level_at(top) < pa.level_at(bass) - 20.0f);
    CHECK(pa.level_at(top) > pun::ui::spectrum_floor_db); // the hats
    CHECK(qa.level_at(top) < pa.level_at(top) - 3.0f);
    CHECK(ma.level_at(bass) > -40.0f);

    // Taps free up; at most 8; a dropped id reads nothing.
    CHECK(demo.drop(main));
    CHECK_FALSE(demo.drop(main));
    CHECK(demo.read(main, buffer).frames == 0);
    std::vector<pun::engine::AnalysisTapId> ids;
    for (int k = 0; k < 8; ++k) {
        ids.push_back(demo.add(AnalysisPoint::track_post, static_cast<std::size_t>(k)));
    }
    CHECK(ids[5].valid());
    CHECK_FALSE(ids[6].valid()); // 2 held + 6 = 8
}

TEST_CASE("track fx spectrum: the view model's taps switch to the demo's mix", "[track_fx][spectrum]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    CHECK_FALSE(model.demo_spectrum());
    model.use_demo_spectrum();
    CHECK(model.demo_spectrum());
    REQUIRE(model.spectrum().want(AnalysisPoint::track_post, 0));
    CHECK(model.spectrum().taps_held() == 1);
    // Read at the next poll: the demo's frames (the engine renders none here).
    double t = 0.0;
    std::uint64_t analyses = 0;
    for (int k = 0; k < 400 && analyses == 0; ++k) {
        t += 40.0;
        (void)model.update(t);
        analyses = model.spectrum().find(AnalysisPoint::track_post, 0)->analyses();
        if (analyses == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5)); // the demo runs on the real clock
        }
    }
    CHECK(analyses > 0);
    model.spectrum().unwant(AnalysisPoint::track_post, 0);
    CHECK(model.spectrum().taps_held() == 0);
}
