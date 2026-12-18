// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's fixed layout (issue #444, ADR 0466): lanes with their sound rows,
// SOURCE and TRACK zones of fixed cells. Every kind of sound, with B none,
// a sample or SPEECH, at every size: nothing overlaps, everything inside;
// the shared controls in the same places for every kind; the rows in the
// same places at 220 and 400; 1280's three fixed pages; the knob order.

#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::Rect;
using pun::ui::ShapeCtl;
using pun::ui::ShapeMode;
using pun::ui::ShapePage;
using pun::ui::ShapeSoundView;

namespace {

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

bool overlap(const Rect& a, const Rect& b)
{
    return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& r, const Rect& in)
{
    return r.x >= in.x && r.y >= in.y && r.right() <= in.right() && r.bottom() <= in.bottom();
}

// The edited sound's kinds.
struct Kind {
    const char* name;
    ShapeSoundView view;
};

std::vector<Kind> kinds()
{
    ShapeSoundView sample;
    ShapeSoundView stereo;
    stereo.stereo = true;
    ShapeSoundView bars;
    bars.bars = true;
    ShapeSoundView warp = bars;
    warp.warp = true;
    ShapeSoundView slices;
    slices.slices = true;
    ShapeSoundView osc;
    osc.osc = true;
    ShapeSoundView speech;
    speech.speech = true;
    ShapeSoundView keymap;
    keymap.keymap = true;
    return {{"sample", sample}, {"stereo", stereo}, {"bars", bars}, {"warp", warp},
            {"slices", slices}, {"osc", osc},       {"speech", speech}, {"keymap", keymap}};
}

// The SHAPE blocks: 1920 at the bottom row's 220, 400, 64 and 400 with a
// detail; 1280 at 220, 64 and with a detail; 1366 x 768.
struct Size {
    int w;
    int h;
};
constexpr std::array<Size, 8> sizes{{{1440, 652}, {1440, 472}, {1440, 808}, {1440, 312},
                                     {960, 372}, {960, 528}, {960, 368}, {1024, 340}}};

// B: none, a sample, SPEECH (edited A, or B the SPEECH edited).
enum class B { none, sample, speech, speech_edited };
constexpr std::array<B, 4> bs{B::none, B::sample, B::speech, B::speech_edited};

ShapeSoundView with_b(ShapeSoundView v, B b)
{
    v.b = b != B::none;
    if (b == B::speech_edited) {
        ShapeSoundView s;
        s.speech = true;
        s.b = true;
        s.target = SoundSlot::b;
        return s;
    }
    return v;
}

} // namespace

TEST_CASE("shape fixed layout: every kind, B none / sample / SPEECH, every size: apart and inside", "[ui][shape][layout]")
{
    for (const auto& kind : kinds()) {
        for (const auto b : bs) {
            for (const auto& size : sizes) {
                const auto view = with_b(kind.view, b);
                const Rect area{0, 0, size.w, size.h};
                INFO(kind.name << " B " << static_cast<int>(b) << " at " << size.w << "x" << size.h);
                const auto first = pun::ui::layout_shape_controls(area, 0, EnvView::amp, view);
                REQUIRE(first.pages >= 1);
                for (int page = 0; page < first.pages; ++page) {
                    INFO("page " << page);
                    const auto l = pun::ui::layout_shape_controls(area, page, EnvView::amp, view);
                    // The block's parts: the lanes or the strip, the zones, apart.
                    const auto& s = l.shape;
                    std::vector<Rect> parts;
                    for (std::size_t i = 0; i < 2; ++i) {
                        if (s.mode != ShapeMode::pages && !s.lanes[i].frame.empty()) {
                            parts.push_back(s.lanes[i].frame);
                            CHECK(inside(s.lanes[i].band, s.lanes[i].frame));
                            if (s.shown(i)) {
                                CHECK(inside(s.strips[i].wave, s.lanes[i].frame));
                                CHECK(s.strips[i].bottom_tabs.bottom() <= s.lanes[i].band.y);
                            }
                        }
                    }
                    for (const auto& z : {s.source, s.track}) {
                        if (!z.empty()) {
                            CHECK(inside(z, area));
                            for (const auto& p : parts) {
                                CHECK_FALSE(overlap(z, p));
                            }
                        }
                    }
                    if (s.mode == ShapeMode::pages) {
                        // The strip over the zone, the wave at least min_strip_h tall with its tabs.
                        const std::size_t e = view.target == SoundSlot::b && view.b ? 1 : 0;
                        REQUIRE(s.shown(e));
                        CHECK(s.strips[e].bottom_tabs.bottom() - s.strips[e].top_tabs.y >= pun::ui::shape::min_strip_h);
                        if (!s.source.empty()) {
                            CHECK(s.strips[e].bottom_tabs.bottom() <= s.source.y);
                        }
                    }
                    // Every control shown, ghost, caption and page tile: inside, apart.
                    std::vector<std::pair<std::string, Rect>> seen;
                    for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
                        if (l.shown[i]) {
                            const auto& r = l.rects[i];
                            const auto c = static_cast<ShapeCtl>(i);
                            INFO(pun::ui::shape_ctl_spec(c).name);
                            REQUIRE_FALSE(r.empty());
                            CHECK(inside(r, area));
                            CHECK(r.w >= 44);
                            CHECK(r.h - pun::ui::shape_ctl::label_h >= 44);
                            if (c != ShapeCtl::balance) {
                                CHECK(r.w >= r.h - pun::ui::shape_ctl::label_h); // never narrower than tall
                            }
                            seen.emplace_back(std::string(pun::ui::shape_ctl_spec(c).name), r);
                        }
                    }
                    for (const auto& g : l.ghosts) {
                        seen.emplace_back("ghost " + g.label, g.rect);
                    }
                    for (const auto& c : l.captions) {
                        seen.emplace_back("caption", c.rect);
                    }
                    for (const auto& t : l.page_tiles) {
                        if (!t.empty()) {
                            CHECK(t.w >= t.h - pun::ui::shape_ctl::label_h);
                            seen.emplace_back("page tile", t);
                        }
                    }
                    if (!l.page_button.empty()) {
                        seen.emplace_back("page button", l.page_button);
                    }
                    for (const auto& r : {l.speech_voice, l.speech_language, l.speech_undo, l.edit_keymap}) {
                        if (!r.empty()) {
                            seen.emplace_back("speech or keymap key", r);
                        }
                    }
                    for (std::size_t i = 0; i < seen.size(); ++i) {
                        CHECK(inside(seen[i].second, area));
                        for (std::size_t j = i + 1; j < seen.size(); ++j) {
                            INFO(seen[i].first << " and " << seen[j].first);
                            CHECK_FALSE(overlap(seen[i].second, seen[j].second));
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("shape fixed layout: the rows, the direction, the tape and TRACK in the same places for every kind",
          "[ui][shape][layout]")
{
    // TRACK's controls and the sound rows: shared by every kind.
    const std::vector<ShapeCtl> shared{
        ShapeCtl::envelope,  ShapeCtl::attack,   ShapeCtl::decay,       ShapeCtl::sustain,   ShapeCtl::release,
        ShapeCtl::filter_type, ShapeCtl::cutoff_mode, ShapeCtl::cutoff, ShapeCtl::reso,      ShapeCtl::filter_env,
        ShapeCtl::fm_ratio,  ShapeCtl::fm_fine,  ShapeCtl::fm_amount,   ShapeCtl::fm_feedback, ShapeCtl::vari,
        ShapeCtl::save_sound, ShapeCtl::sounds,  ShapeCtl::rec_into_a,  ShapeCtl::keep_into_a_1, ShapeCtl::load_into_a,
        ShapeCtl::osc_into_a, ShapeCtl::rec_into_b, ShapeCtl::load_into_b, ShapeCtl::osc_into_b, ShapeCtl::balance,
        ShapeCtl::sound};
    // Where a kind has them: the direction and the tape.
    const std::vector<ShapeCtl> where_had{ShapeCtl::direction, ShapeCtl::tape_on, ShapeCtl::tape_length,
                                          ShapeCtl::tape_rewind, ShapeCtl::tape_mode, ShapeCtl::tape_left};
    for (const auto& size : sizes) {
        const Rect area{0, 0, size.w, size.h};
        for (const bool b : {false, true}) {
            INFO(size.w << "x" << size.h << " B " << b);
            ShapeSoundView base;
            base.b = b;
            const int pages = pun::ui::layout_shape_controls(area, 0, EnvView::amp, base).pages;
            for (int page = 0; page < pages; ++page) {
                const auto ref = pun::ui::layout_shape_controls(area, page, EnvView::amp, base);
                for (const auto& kind : kinds()) {
                    auto view = kind.view;
                    view.b = b;
                    const auto l = pun::ui::layout_shape_controls(area, page, EnvView::amp, view);
                    INFO(kind.name << " page " << page);
                    CHECK(l.pages == ref.pages); // the same pages: the layout doesn't jump
                    CHECK(l.page_kinds == ref.page_kinds);
                    CHECK(l.page_tiles == ref.page_tiles);
                    CHECK(l.shape.source == ref.shape.source);
                    CHECK(l.shape.track == ref.shape.track);
                    for (const auto c : shared) {
                        INFO(pun::ui::shape_ctl_spec(c).name);
                        CHECK(l.shown[idx(c)] == ref.shown[idx(c)]);
                        CHECK(l.rects[idx(c)] == ref.rects[idx(c)]);
                    }
                    for (const auto c : where_had) {
                        INFO(pun::ui::shape_ctl_spec(c).name);
                        if (l.shown[idx(c)]) {
                            CHECK(l.rects[idx(c)] == ref.rects[idx(c)]);
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("shape fixed layout: the rows in the same places at 220 and 400; the lanes, one lane, the pages",
          "[ui][shape][layout]")
{
    ShapeSoundView view;
    view.b = true;
    const auto at220 = pun::ui::layout_shape_controls({0, 0, 1440, 652}, 0, EnvView::amp, view);
    const auto at400 = pun::ui::layout_shape_controls({0, 0, 1440, 472}, 0, EnvView::amp, view);
    const auto at64 = pun::ui::layout_shape_controls({0, 0, 1440, 808}, 0, EnvView::amp, view);
    CHECK(at220.shape.mode == ShapeMode::lanes);
    CHECK(at400.shape.mode == ShapeMode::lane);
    CHECK(at64.shape.mode == ShapeMode::lanes);
    // 64: the waves taller, at most max_wave_h.
    CHECK(at64.shape.strips[0].wave.h > at220.shape.strips[0].wave.h);
    CHECK(at64.shape.strips[0].wave.h <= pun::ui::shape::max_wave_h);
    // A's row: the same x and sizes at 220 and 400 (one lane: A's, edited).
    for (const auto c : {ShapeCtl::rec_into_a, ShapeCtl::keep_into_a_1, ShapeCtl::keep_into_a_2, ShapeCtl::keep_into_a_4,
                         ShapeCtl::load_into_a, ShapeCtl::osc_into_a}) {
        INFO(pun::ui::shape_ctl_spec(c).name);
        REQUIRE(at220.shown[idx(c)]);
        REQUIRE(at400.shown[idx(c)]);
        CHECK(at400.rects[idx(c)].x == at220.rects[idx(c)].x);
        CHECK(at400.rects[idx(c)].w == at220.rects[idx(c)].w);
        CHECK(at400.rects[idx(c)].h == at220.rects[idx(c)].h);
        CHECK(at64.rects[idx(c)].x == at220.rects[idx(c)].x);
    }
    // In the lanes, B's row under A's, both right-aligned in their bands (B's
    // longer: B Offset, REMOVE B); in one lane, B's hidden (the Sound choice
    // takes the lane to B).
    CHECK(at220.rects[idx(ShapeCtl::remove_b)].right() == at220.rects[idx(ShapeCtl::osc_into_a)].right());
    CHECK(at220.rects[idx(ShapeCtl::rec_into_b)].x < at220.rects[idx(ShapeCtl::rec_into_a)].x);
    CHECK(at220.rects[idx(ShapeCtl::rec_into_b)].y > at220.rects[idx(ShapeCtl::rec_into_a)].y);
    CHECK_FALSE(at400.shown[idx(ShapeCtl::rec_into_b)]);
    CHECK(at400.shown[idx(ShapeCtl::sound)]);
    CHECK_FALSE(at220.shown[idx(ShapeCtl::sound)]);
    // SOURCE and TRACK in the same places at 220 and 400 (their rows' y aside).
    CHECK(at400.shape.source.x == at220.shape.source.x);
    CHECK(at400.shape.track.x == at220.shape.track.x);
    CHECK(at400.rects[idx(ShapeCtl::cutoff)].x == at220.rects[idx(ShapeCtl::cutoff)].x);
    // B edited at 400: B's row where it is at 220 (x), in the one lane's band.
    view.target = SoundSlot::b;
    const auto b400 = pun::ui::layout_shape_controls({0, 0, 1440, 472}, 0, EnvView::amp, view);
    for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::load_into_b, ShapeCtl::b_offset, ShapeCtl::remove_b}) {
        INFO(pun::ui::shape_ctl_spec(c).name);
        CHECK(b400.rects[idx(c)].x == at220.rects[idx(c)].x);
    }
    CHECK(b400.rects[idx(ShapeCtl::rec_into_b)].y == at400.rects[idx(ShapeCtl::rec_into_a)].y);
}

TEST_CASE("shape fixed layout: 1280's three fixed pages, A-B, SOURCE and TRACK, their tiles", "[ui][shape][layout]")
{
    const Rect area{0, 0, 960, 372};
    for (const auto& kind : kinds()) {
        for (const bool b : {false, true}) {
            INFO(kind.name << " B " << b);
            auto view = kind.view;
            view.b = b;
            const auto l = pun::ui::layout_shape_controls(area, 0, EnvView::amp, view);
            CHECK(l.shape.mode == ShapeMode::pages);
            REQUIRE(l.pages == 3);
            CHECK(l.rows == 3);
            CHECK(l.page_kinds == std::vector<ShapePage>{ShapePage::ab, ShapePage::source, ShapePage::track});
            CHECK(l.page_button.empty());
            for (std::size_t t = 0; t < l.page_tiles.size(); ++t) {
                REQUIRE_FALSE(l.page_tiles[t].empty());
                CHECK(l.page_tiles[t].w >= 44);
                if (t > 0) {
                    CHECK(l.page_tiles[t].y > l.page_tiles[t - 1].y);
                    CHECK(l.page_tiles[t].x == l.page_tiles[0].x);
                }
            }
            const auto ab = pun::ui::layout_shape_controls(area, 0, EnvView::amp, view);
            const auto source = pun::ui::layout_shape_controls(area, 1, EnvView::amp, view);
            const auto track = pun::ui::layout_shape_controls(area, 2, EnvView::amp, view);
            // A·B: the edited sound's row with Sound; the balance on every page.
            CHECK(ab.shown[idx(ShapeCtl::sound)]);
            CHECK(ab.shown[idx(ShapeCtl::rec_into_a)]);
            CHECK_FALSE(ab.shown[idx(ShapeCtl::envelope)]);
            for (const auto* p : {&ab, &source, &track}) {
                CHECK(p->shown[idx(ShapeCtl::balance)]);
            }
            // SOURCE: no row, no TRACK; TRACK: the envelope, the filter, FM, VARI.
            CHECK_FALSE(source.shown[idx(ShapeCtl::rec_into_a)]);
            CHECK_FALSE(source.shown[idx(ShapeCtl::envelope)]);
            CHECK(track.shown[idx(ShapeCtl::envelope)]);
            CHECK(track.shown[idx(ShapeCtl::cutoff)]);
            CHECK(track.shown[idx(ShapeCtl::fm_amount)]);
            CHECK(track.shown[idx(ShapeCtl::vari)]);
            CHECK_FALSE(track.shown[idx(ShapeCtl::rec_into_a)]);
            // The strip and the zone in the same places on every page.
            CHECK(source.shape.source == ab.shape.source);
            CHECK(track.shape.source == ab.shape.source);
            CHECK(source.shape.strips == ab.shape.strips);
        }
    }
    // A shorter block: fewer rows a page, more pages, one button stepping.
    const auto short_l = pun::ui::layout_shape_controls({0, 0, 1440, 312}, 0);
    CHECK(short_l.shape.mode == ShapeMode::pages);
    CHECK(short_l.pages >= 3);
    CHECK(short_l.pages == static_cast<int>(short_l.page_kinds.size()));
}

TEST_CASE("shape fixed layout: on B with no B, one lane and pages show B's empty lane, B's row, SOURCE's ghost",
          "[ui][shape][layout]")
{
    // Issue #447 (amends ADR 0466 items 7, 8): the Sound toggle goes to B
    // with no B.
    const auto zone = pun::ui::demo_shape_zone(pun::ui::ShapeDemo{}, 48000.0); // A only
    const auto view = pun::ui::shape_sound_view(zone, SoundSlot::b);
    CHECK(view.empty_b);
    CHECK_FALSE(view.b);
    CHECK(view.target == SoundSlot::a); // nothing of B's to edit
    CHECK_FALSE(view.osc);
    CHECK_FALSE(view.speech);
    CHECK_FALSE(pun::ui::shape_sound_view(zone, SoundSlot::a).empty_b);

    // The toggle reads the sound chosen, not dimmed by a reason.
    pun::ui::ShapeCtlContext ctx;
    ctx.target = SoundSlot::b;
    const auto on_b = pun::ui::shape_ctl_states(zone, {}, ctx);
    CHECK(on_b[idx(ShapeCtl::sound)].index == 1);
    CHECK(on_b[idx(ShapeCtl::sound)].reason.empty());
    CHECK(on_b[idx(ShapeCtl::rec_into_b)].reason.empty());
    CHECK(on_b[idx(ShapeCtl::load_into_b)].reason.empty());
    CHECK(on_b[idx(ShapeCtl::b_offset)].reason == "NO B");
    ctx.target = SoundSlot::a;
    CHECK(pun::ui::shape_ctl_states(zone, {}, ctx)[idx(ShapeCtl::sound)].index == 0);

    // 220's B row with no B: where B's row goes at 400.
    const auto at220 = pun::ui::layout_shape_controls({0, 0, 1440, 652}, 0, EnvView::amp,
                                                      pun::ui::shape_sound_view(zone, SoundSlot::a));
    const auto no_b_ghost = [](const pun::ui::ShapeControlsLayout& l) {
        const auto it = std::find_if(l.ghosts.begin(), l.ghosts.end(),
                                     [](const pun::ui::ShapeGhost& g) { return g.reason == "NO B"; });
        return it == l.ghosts.end() ? Rect{} : it->rect;
    };
    const auto check_b_row = [&](const pun::ui::ShapeControlsLayout& l) {
        CHECK(l.shown[idx(ShapeCtl::sound)]);
        for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::keep_into_b_1, ShapeCtl::keep_into_b_2,
                             ShapeCtl::keep_into_b_4, ShapeCtl::load_into_b, ShapeCtl::osc_into_b, ShapeCtl::b_offset}) {
            INFO(pun::ui::shape_ctl_spec(c).name);
            CHECK(l.shown[idx(c)]);
            CHECK(l.rects[idx(c)].w >= l.rects[idx(c)].h - pun::ui::shape_ctl::label_h); // never narrower than tall
        }
        CHECK_FALSE(l.shown[idx(ShapeCtl::rec_into_a)]);
        CHECK_FALSE(l.shown[idx(ShapeCtl::remove_b)]);
        const Rect ghost = no_b_ghost(l);
        REQUIRE_FALSE(ghost.empty());
        CHECK(ghost.y == l.rects[idx(ShapeCtl::rec_into_b)].y);
        CHECK(ghost.x > l.rects[idx(ShapeCtl::b_offset)].x);
        // B's (empty) lane or strip, not A's.
        CHECK(l.shape.shown(1));
        CHECK_FALSE(l.shape.shown(0));
        CHECK_FALSE(l.shape.lanes[1].frame.empty());
        CHECK(l.shape.lanes[0].frame.empty());
    };

    // 400: one lane, B's, its row where B's row is at 220.
    const auto at400 = pun::ui::layout_shape_controls({0, 0, 1440, 472}, 0, EnvView::amp, view);
    REQUIRE(at400.shape.mode == ShapeMode::lane);
    check_b_row(at400);
    for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::load_into_b, ShapeCtl::osc_into_b, ShapeCtl::b_offset}) {
        INFO(pun::ui::shape_ctl_spec(c).name);
        CHECK(at400.rects[idx(c)].x == at220.rects[idx(c)].x);
    }
    CHECK(no_b_ghost(at400).x == no_b_ghost(at220).x);
    // SOURCE: B's ghost, nothing to edit; TRACK as ever.
    for (const auto c : {ShapeCtl::play, ShapeCtl::time_mode, ShapeCtl::direction, ShapeCtl::tape_on,
                         ShapeCtl::set_root, ShapeCtl::osc_wave, ShapeCtl::speech_mode}) {
        INFO(pun::ui::shape_ctl_spec(c).name);
        CHECK_FALSE(at400.shown[idx(c)]);
    }
    CHECK(at400.zones[0].legend.find("B") != std::string::npos);
    CHECK(at400.zones[0].legend.find("NO B") != std::string::npos);
    CHECK_FALSE(at400.captions.empty());
    for (const auto& cap : at400.captions) {
        CHECK(inside(cap.rect, at400.shape.source));
    }
    CHECK(at400.shown[idx(ShapeCtl::cutoff)]);
    CHECK(at400.shown[idx(ShapeCtl::vari)]);
    CHECK(at400.shown[idx(ShapeCtl::balance)]);

    // 1280: B's strip; the A·B page B's row, SOURCE's page the ghost.
    const Rect area{0, 0, 960, 372};
    const auto ab = pun::ui::layout_shape_controls(area, 0, EnvView::amp, view);
    REQUIRE(ab.shape.mode == ShapeMode::pages);
    REQUIRE(ab.pages == 3);
    check_b_row(ab);
    for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::b_offset}) {
        CHECK(inside(ab.rects[idx(c)], ab.shape.source));
    }
    CHECK(inside(no_b_ghost(ab), ab.shape.source));
    const auto source = pun::ui::layout_shape_controls(area, 1, EnvView::amp, view);
    CHECK_FALSE(source.shown[idx(ShapeCtl::play)]);
    CHECK_FALSE(source.shown[idx(ShapeCtl::rec_into_b)]);
    CHECK_FALSE(source.captions.empty());
    const auto track = pun::ui::layout_shape_controls(area, 2, EnvView::amp, view);
    CHECK(track.shown[idx(ShapeCtl::cutoff)]);

    // Nothing apart overlaps (the rows, the ghosts, the captions).
    for (const auto* l : {&at400, &ab, &source}) {
        std::vector<Rect> rs;
        for (std::size_t i = 0; i < l->rects.size(); ++i) {
            if (l->shown[i] && static_cast<ShapeCtl>(i) != ShapeCtl::balance) {
                rs.push_back(l->rects[i]);
            }
        }
        for (const auto& g : l->ghosts) {
            rs.push_back(g.rect);
        }
        for (const auto& c : l->captions) {
            rs.push_back(c.rect);
        }
        for (std::size_t i = 0; i < rs.size(); ++i) {
            for (std::size_t j = i + 1; j < rs.size(); ++j) {
                CHECK_FALSE(overlap(rs[i], rs[j]));
            }
        }
    }

    // The knobs: no SOURCE panel on B with no B; A/B and TRACK stay.
    for (const auto g : {pun::ui::ShapeGroup::pitch, pun::ui::ShapeGroup::loop, pun::ui::ShapeGroup::warp,
                         pun::ui::ShapeGroup::tape, pun::ui::ShapeGroup::speech}) {
        CHECK(pun::ui::shape_group_controls(g, EnvView::amp, view).empty());
    }
    CHECK_FALSE(pun::ui::shape_group_controls(pun::ui::ShapeGroup::ab, EnvView::amp, view).empty());
    CHECK_FALSE(pun::ui::shape_group_controls(pun::ui::ShapeGroup::filter, EnvView::amp, view).empty());
}

TEST_CASE("shape fixed layout: the knob panels in the block's order, A/B, SOURCE, TRACK", "[ui][shape][panel_knobs]")
{
    const auto ids = [](const ShapeSoundView& view) {
        const auto l = pun::ui::layout_shape_controls({0, 0, 1440, 652}, 0, EnvView::amp, view);
        std::vector<std::string> out;
        for (const auto& p : pun::ui::shape_knob_panels(l, l.shown, EnvView::amp, view)) {
            out.push_back(p.id);
        }
        return out;
    };
    ShapeSoundView sample;
    sample.b = true;
    CHECK(ids(sample) == std::vector<std::string>{"shape_ab", "shape_pitch", "shape_loop", "shape_tape", "shape_env",
                                                  "shape_filter", "shape_fm"});
    ShapeSoundView speech;
    speech.speech = true;
    const auto sp = ids(speech);
    REQUIRE(sp.size() >= 4);
    CHECK(sp.front() == "shape_ab");
    CHECK(sp[1] == "shape_speech");
    CHECK(sp[sp.size() - 3] == "shape_env");
    CHECK(sp.back() == "shape_fm");
    // A/B's knobs: Sound, B Offset, the balance; VARI after FM.
    CHECK(pun::ui::shape_group_controls(pun::ui::ShapeGroup::ab, EnvView::amp, sample) ==
          std::vector<ShapeCtl>{ShapeCtl::sound, ShapeCtl::b_offset, ShapeCtl::balance});
    CHECK(pun::ui::shape_group_controls(pun::ui::ShapeGroup::fm, EnvView::amp, sample).back() == ShapeCtl::vari);
    // The knob order is the same at every size (the panels follow the
    // controls, not the page).
    for (const auto& size : sizes) {
        const Rect area{0, 0, size.w, size.h};
        const auto l = pun::ui::layout_shape_controls(area, 0, EnvView::amp, sample);
        const auto panels = pun::ui::shape_knob_panels(l, l.shown, EnvView::amp, sample);
        std::vector<std::string> got;
        for (const auto& p : panels) {
            got.push_back(p.id);
        }
        INFO(size.w << "x" << size.h);
        CHECK(got == ids(sample));
    }
}
