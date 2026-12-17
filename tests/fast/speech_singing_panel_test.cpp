// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SPEECH panel's singing controls (issue #421, ADR 0434): two rows of
// their own, the second in groups with heads; what each MODE dims; the
// groups for the panel knobs; the pitch line drawn from the settings.

#include <pun/engine/speech_movement.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/speech_panel.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace pun::ui;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::SpeechControls;
using pun::engine::SpeechMode;
using pun::engine::SpeechSound;

namespace {

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

// A SPEECH in A; B a SAW when `b`.
SamplerZone speech_zone(SpeechMode mode, bool b)
{
    auto z = with_speech(SamplerZone{}, SoundSlot::a);
    auto s = z.speech->settings();
    s.mode = mode;
    s.text = "one two";
    z.speech = SpeechSound::make(s);
    return b ? with_osc(z, SoundSlot::b) : z;
}

ShapeCtlStates states_of(const SamplerZone& z)
{
    return shape_ctl_states(z, {}, ShapeCtlContext{});
}

bool overlap(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

// The first row, left to right (A's OCT and cents: the controls edit A).
const std::vector<ShapeCtl> row_one{ShapeCtl::sound,       ShapeCtl::speech_mode,  ShapeCtl::speech_words,
                                    ShapeCtl::direction,   ShapeCtl::speech_rate,  ShapeCtl::speech_blend,
                                    ShapeCtl::a_oct,       ShapeCtl::a_cents,      ShapeCtl::vari};
const std::vector<ShapeCtl> move{ShapeCtl::speech_correct,   ShapeCtl::speech_vibrato, ShapeCtl::speech_vib_rate,
                                 ShapeCtl::speech_vib_delay, ShapeCtl::speech_drift,   ShapeCtl::speech_scoop};
const std::vector<ShapeCtl> colour{ShapeCtl::speech_early, ShapeCtl::speech_bright, ShapeCtl::speech_breath};
const std::vector<ShapeCtl> robot{ShapeCtl::speech_carrier, ShapeCtl::speech_bands, ShapeCtl::speech_shift};

// The SHAPE blocks the layout tests use: 1280 x 800 (960 x 372) with A and
// with A/B, 1920 x 1080 (1440 x 652) with A and A/B, and 1440 x 520.
struct Size {
    int w;
    int h;
    bool b;
};
constexpr Size sizes[] = {{960, 372, false}, {960, 372, true}, {1440, 652, false}, {1440, 652, true}, {1440, 520, false}};

} // namespace

TEST_CASE("speech singing panel: every control in its row and group, apart, 44 px, inside, at every size",
          "[speech][shape][layout]")
{
    for (const auto& size : sizes) {
        CAPTURE(size.w, size.h, size.b);
        const auto z = speech_zone(SpeechMode::tune, size.b);
        const auto view = shape_sound_view(z, SoundSlot::a);
        REQUIRE(view.speech);
        const Rect area = layout_shape(size.w, size.h, size.b).controls;
        REQUIRE_FALSE(area.empty());
        std::vector<int> page_of(shape_ctl_count, -1);
        std::array<int, speech_head_count> head_page{-1, -1, -1};
        int pages = 1;
        for (int page = 0; page < pages; ++page) {
            const auto l = layout_shape_controls(area, page, EnvView::amp, view);
            pages = l.pages;
            std::vector<Rect> seen;
            for (std::size_t i = 0; i < shape_ctl_count; ++i) {
                if (!l.shown[i]) {
                    continue;
                }
                const auto& r = l.rects[i];
                INFO("control " << shape_ctl_spec(static_cast<ShapeCtl>(i)).name << " at " << r.x << "," << r.y
                                << " " << r.w << "x" << r.h << " page " << page);
                REQUIRE_FALSE(r.empty());
                CHECK(page_of[i] == -1); // on one page only
                page_of[i] = page;
                CHECK(r.w >= 44);
                CHECK(r.h - shape_ctl::label_h >= 44);
                CHECK(r.x >= area.x);
                CHECK(r.right() <= area.right());
                CHECK(r.bottom() <= area.bottom());
                for (const auto& o : seen) {
                    CHECK_FALSE(overlap(r, o));
                }
                if (!l.page_button.empty()) {
                    CHECK_FALSE(overlap(r, l.page_button));
                }
                seen.push_back(r);
            }
            for (std::size_t h = 0; h < speech_head_count; ++h) {
                const auto& r = l.heads[h];
                if (r.empty()) {
                    continue;
                }
                head_page[h] = page;
                for (const auto& o : seen) {
                    CHECK_FALSE(overlap(r, o));
                }
            }
            // The rows: the first's controls side by side; the groups
            // together on the next row (the same page where two rows fit).
            const auto y_of = [&](ShapeCtl c) { return l.rects[idx(c)].y; };
            if (l.shown[idx(ShapeCtl::speech_mode)]) {
                for (std::size_t k = 1; k < row_one.size(); ++k) {
                    CHECK(y_of(row_one[k]) == y_of(row_one[0]));
                    CHECK(l.rects[idx(row_one[k])].x > l.rects[idx(row_one[k - 1])].x);
                }
                CHECK(y_of(ShapeCtl::speech_mode) == area.y + shape_ctl::top);
            }
            for (const auto* group : {&move, &colour, &robot}) {
                if (!l.shown[idx(group->front())]) {
                    continue;
                }
                for (std::size_t k = 1; k < group->size(); ++k) {
                    CHECK(y_of((*group)[k]) == y_of(group->front()));
                    CHECK(l.rects[idx((*group)[k])].x > l.rects[idx((*group)[k - 1])].x);
                }
            }
            if (l.shown[idx(ShapeCtl::speech_correct)]) {
                // The second row is one row, heads first.
                CHECK(y_of(ShapeCtl::speech_early) == y_of(ShapeCtl::speech_correct));
                CHECK(y_of(ShapeCtl::speech_bands) == y_of(ShapeCtl::speech_correct));
                const std::array<ShapeCtl, 3> firsts{ShapeCtl::speech_correct, ShapeCtl::speech_early,
                                                     ShapeCtl::speech_carrier};
                for (std::size_t h = 0; h < speech_head_count; ++h) {
                    const auto& head = l.heads[h];
                    REQUIRE_FALSE(head.empty());
                    CHECK(head.y == y_of(firsts[h]));
                    CHECK(head.right() <= l.rects[idx(firsts[h])].x);
                    CHECK(std::string(speech_head_text(static_cast<SpeechHead>(h))).size() > 0);
                }
                CHECK(l.heads[0].right() < l.heads[1].x);
                CHECK(l.heads[1].right() < l.heads[2].x);
                if (l.shown[idx(ShapeCtl::speech_mode)]) {
                    CHECK(y_of(ShapeCtl::speech_correct) ==
                          y_of(ShapeCtl::speech_mode) + shape_ctl::row_h + shape_ctl::row_gap);
                }
            }
        }
        // Every control SPEECH has is somewhere, with the rest of SHAPE.
        for (const auto* group : {&row_one, &move, &colour, &robot}) {
            for (const auto c : *group) {
                INFO(shape_ctl_spec(c).name);
                CHECK(page_of[idx(c)] >= 0);
            }
        }
        for (std::size_t h = 0; h < speech_head_count; ++h) {
            CHECK(head_page[h] == page_of[idx(speech_head_controls(static_cast<SpeechHead>(h)).front())]);
        }
        for (const auto c : {ShapeCtl::envelope, ShapeCtl::attack, ShapeCtl::rec_into_a, ShapeCtl::load_into_a,
                             ShapeCtl::sounds, ShapeCtl::save_sound, ShapeCtl::osc_into_a, ShapeCtl::tape_on,
                             ShapeCtl::filter_type, ShapeCtl::cutoff, ShapeCtl::fm_ratio, ShapeCtl::balance,
                             ShapeCtl::rec_into_b, ShapeCtl::osc_into_b}) {
            INFO(shape_ctl_spec(c).name);
            CHECK(page_of[idx(c)] >= 0);
        }
        // Not SPEECH's: hidden.
        for (const auto c : {ShapeCtl::time_mode, ShapeCtl::time_readout, ShapeCtl::root_down, ShapeCtl::set_root,
                             ShapeCtl::loop_on, ShapeCtl::crossfade, ShapeCtl::tempo, ShapeCtl::warp,
                             ShapeCtl::b_oct, ShapeCtl::b_cents, ShapeCtl::osc_wave}) {
            INFO(shape_ctl_spec(c).name);
            CHECK(page_of[idx(c)] == -1);
        }
        // Where two rows fit, both SPEECH rows are on the first page.
        const int fit = (area.h - shape_ctl::top + shape_ctl::row_gap) / (shape_ctl::row_h + shape_ctl::row_gap);
        if (fit >= 2) {
            CHECK(page_of[idx(ShapeCtl::speech_mode)] == 0);
            CHECK(page_of[idx(ShapeCtl::speech_shift)] == 0);
        }
    }
}

TEST_CASE("speech singing panel: B's OCT and cents take A's places; the envelope views keep theirs",
          "[speech][shape][layout]")
{
    const auto z = with_speech(with_speech(SamplerZone{}, SoundSlot::a), SoundSlot::b);
    const Rect area = layout_shape(1440, 652, true).controls;
    const auto a = layout_shape_controls(area, 0, EnvView::amp, shape_sound_view(z, SoundSlot::a));
    const auto b = layout_shape_controls(area, 0, EnvView::amp, shape_sound_view(z, SoundSlot::b));
    CHECK(a.shown[idx(ShapeCtl::a_oct)]);
    CHECK_FALSE(a.shown[idx(ShapeCtl::b_oct)]);
    CHECK(b.shown[idx(ShapeCtl::b_oct)]);
    CHECK_FALSE(b.shown[idx(ShapeCtl::a_oct)]);
    CHECK(b.rects[idx(ShapeCtl::b_oct)] == a.rects[idx(ShapeCtl::a_oct)]);
    CHECK(b.rects[idx(ShapeCtl::b_cents)] == a.rects[idx(ShapeCtl::a_cents)]);
    for (const auto env : {EnvView::filter, EnvView::fm, EnvView::pitch}) {
        const auto l = layout_shape_controls(area, 0, env, shape_sound_view(z, SoundSlot::a));
        CHECK(l.rects[idx(ShapeCtl::filter_attack)] == a.rects[idx(ShapeCtl::attack)]);
        CHECK(l.rects[idx(ShapeCtl::pitch_env)] == a.rects[idx(ShapeCtl::attack)]);
        CHECK(l.rects[idx(ShapeCtl::speech_correct)] == a.rects[idx(ShapeCtl::speech_correct)]);
    }
    // A sample's layout has no SPEECH rows and no heads.
    const auto sample = layout_shape_controls(area, 0, EnvView::amp, {});
    for (const auto& h : sample.heads) {
        CHECK(h.empty());
    }
    CHECK_FALSE(sample.shown[idx(ShapeCtl::speech_correct)]);
    CHECK(sample.shown[idx(ShapeCtl::time_mode)]);
}

TEST_CASE("speech singing panel: ROBOT dims PITCH MOVEMENT and VOICE COLOUR, TUNE dims ROBOT; the first row lit",
          "[speech][shape]")
{
    const std::vector<ShapeCtl> always{ShapeCtl::speech_mode, ShapeCtl::speech_words, ShapeCtl::direction,
                                       ShapeCtl::speech_rate, ShapeCtl::speech_blend, ShapeCtl::vari};
    for (const bool b : {false, true}) {
        CAPTURE(b);
        const auto tune = states_of(speech_zone(SpeechMode::tune, b));
        const auto rob = states_of(speech_zone(SpeechMode::robot, b));
        for (const auto* group : {&move, &colour}) {
            for (const auto c : *group) {
                INFO(shape_ctl_spec(c).name);
                CHECK_FALSE(tune[idx(c)].dim);
                CHECK(rob[idx(c)].dim);
                CHECK(tune[idx(c)].reason.empty());
            }
        }
        for (const auto c : robot) {
            INFO(shape_ctl_spec(c).name);
            CHECK(tune[idx(c)].dim);
            CHECK_FALSE(rob[idx(c)].dim);
        }
        for (const auto c : always) {
            INFO(shape_ctl_spec(c).name);
            CHECK_FALSE(tune[idx(c)].dim);
            CHECK_FALSE(rob[idx(c)].dim);
        }
        // OCT and cents: lit, but in ROBOT while B carries.
        CHECK_FALSE(tune[idx(ShapeCtl::a_oct)].dim);
        CHECK(rob[idx(ShapeCtl::a_oct)].dim == b);
        CHECK(rob[idx(ShapeCtl::a_cents)].dim == b);
        // EARLY says it moves clips' notes, and is lit without one.
        CHECK(tune[idx(ShapeCtl::speech_early)].text == "CLIPS ONLY");
    }
}

TEST_CASE("speech singing panel: MODE cycles TUNE, ROBOT, WORLD; WORLD dims ROBOT and lights the singing groups",
          "[speech][shape][world]")
{
    // Issue #420: a third MODE, after ROBOT; a tap goes on to the next.
    CHECK(shape_ctl_choices(ShapeCtl::speech_mode) == std::vector<std::string>{"TUNE", "ROBOT", "WORLD"});
    for (const bool b : {false, true}) {
        CAPTURE(b);
        SamplerZone z = speech_zone(SpeechMode::tune, b);
        for (const SpeechMode m : {SpeechMode::robot, SpeechMode::world, SpeechMode::tune}) {
            const int next = (states_of(z)[idx(ShapeCtl::speech_mode)].index + 1) % 3;
            z = set_shape_choice(z, ShapeCtl::speech_mode, next, ShapeCtlContext{});
            REQUIRE(z.speech != nullptr);
            CHECK(z.speech->settings().mode == m);
            CHECK(states_of(z)[idx(ShapeCtl::speech_mode)].index == static_cast<int>(m));
        }
        const auto world = states_of(speech_zone(SpeechMode::world, b));
        for (const auto* group : {&move, &colour}) {
            for (const auto c : *group) {
                INFO(shape_ctl_spec(c).name);
                CHECK_FALSE(world[idx(c)].dim);
            }
        }
        for (const auto c : robot) {
            INFO(shape_ctl_spec(c).name);
            CHECK(world[idx(c)].dim);
        }
        CHECK_FALSE(world[idx(ShapeCtl::speech_blend)].dim);
        CHECK_FALSE(world[idx(ShapeCtl::a_oct)].dim);
    }
    // The pitch line as TUNE's, said to be WORLD's.
    SpeechControls c;
    c.vibrato = 40.0;
    const PitchLine tune = pitch_line_of(c, SpeechMode::tune);
    const PitchLine world = pitch_line_of(c, SpeechMode::world);
    CHECK(world.cents == tune.cents);
    CHECK_FALSE(world.flat);
    CHECK(world.world);
    CHECK_FALSE(tune.world);
}

TEST_CASE("speech singing panel: SPEECH's groups for the panel knobs; their areas apart", "[speech][shape][panel_knobs]")
{
    const auto z = speech_zone(SpeechMode::tune, true);
    const auto view = shape_sound_view(z, SoundSlot::a);
    using V = std::vector<ShapeCtl>;
    CHECK(shape_group_controls(ShapeGroup::speech, EnvView::amp, view) ==
          V{ShapeCtl::sound, ShapeCtl::speech_mode, ShapeCtl::speech_words, ShapeCtl::direction, ShapeCtl::speech_rate,
            ShapeCtl::speech_blend, ShapeCtl::a_oct, ShapeCtl::a_cents, ShapeCtl::vari});
    CHECK(shape_group_controls(ShapeGroup::speech_move, EnvView::amp, view) == move);
    CHECK(shape_group_controls(ShapeGroup::speech_colour, EnvView::amp, view) == colour);
    CHECK(shape_group_controls(ShapeGroup::speech_robot, EnvView::amp, view) ==
          V{ShapeCtl::speech_bands, ShapeCtl::speech_shift}); // CARRIER is a readout
    CHECK(shape_group_controls(ShapeGroup::pitch, EnvView::amp, view).empty());
    CHECK(shape_group_controls(ShapeGroup::loop, EnvView::amp, view).empty());
    CHECK(shape_group_id(ShapeGroup::speech_move) == "shape_speech_move");
    // A sample has none of them.
    CHECK(shape_group_controls(ShapeGroup::speech, EnvView::amp, {}).empty());
    CHECK(shape_group_controls(ShapeGroup::speech_robot, EnvView::amp, {}).empty());

    const Rect area = layout_shape(1440, 652, true).controls;
    const auto l = layout_shape_controls(area, 0, EnvView::amp, view);
    const auto panels = shape_knob_panels(l, l.shown, EnvView::amp, view);
    for (const auto& p : panels) {
        INFO(p.id);
        for (const auto& q : panels) {
            if (q.id == p.id) {
                continue;
            }
            for (const auto& a : p.areas) {
                for (const auto& b : q.areas) {
                    CHECK_FALSE(overlap(a, b));
                }
            }
        }
    }
    const auto* m = panel_by_id(panels, "shape_speech_move");
    REQUIRE(m != nullptr);
    REQUIRE(m->areas.size() == 1);
    const auto& head = l.heads[static_cast<std::size_t>(SpeechHead::move)];
    CHECK(panel_at(panels, head.x + head.w / 2, head.y + 30)->id == "shape_speech_move"); // its head focuses it
}

TEST_CASE("speech singing panel: the pitch line from the settings", "[speech]")
{
    using namespace pitch_line;
    const auto n = static_cast<std::size_t>(std::lround(after_seconds / step_seconds)) + 1;
    const auto at = [&](const PitchLine& p, double seconds) {
        return p.cents[static_cast<std::size_t>(std::lround(seconds / step_seconds))];
    };
    // Everything off and CORRECT at 0 ms: on the note, flat.
    SpeechControls c;
    c.correct_ms = 0.0;
    auto p = pitch_line_of(c, SpeechMode::tune);
    REQUIRE(p.cents.size() == n);
    CHECK_FALSE(p.flat);
    CHECK(std::all_of(p.cents.begin(), p.cents.end(), [](float v) { return v == 0.0f; }));
    // CORRECT OFF (the bottom): the voice's own intonation as it is.
    c.correct_ms = SpeechControls::max_correct_ms;
    p = pitch_line_of(c, SpeechMode::tune);
    for (const double t : {0.0, 0.3, 1.0, 1.5}) {
        CHECK(std::abs(at(p, t) - own_intonation(t)) < 0.01);
    }
    // A soft CORRECT: the own intonation at first, pulled onto the note.
    c.correct_ms = 40.0;
    p = pitch_line_of(c, SpeechMode::tune);
    CHECK(std::abs(at(p, 0.0) - own_intonation(0.0)) < 0.01);
    CHECK(std::abs(at(p, 0.3)) < 0.1);
    // SCOOP: from 60 cents under, onto the note in its time.
    c.correct_ms = 0.0;
    c.scoop_ms = 200.0;
    p = pitch_line_of(c, SpeechMode::tune);
    CHECK(std::abs(at(p, 0.0) - pun::engine::SpeechMovement::first_scoop * 100.0) < 0.01);
    CHECK(at(p, 0.1) > at(p, 0.0));
    CHECK(std::abs(at(p, 0.25)) < 0.01);
    // VIBRATO: nothing before VIB DELAY, its depth once faded in.
    c.scoop_ms = 0.0;
    c.vibrato = 40.0;
    c.vib_delay_ms = 300.0;
    p = pitch_line_of(c, SpeechMode::tune);
    for (double t = 0.0; t < 0.29; t += 0.01) {
        CHECK(at(p, t) == 0.0f);
    }
    const auto peak = *std::max_element(p.cents.begin() + 70, p.cents.end()); // from 0.7 s
    CHECK(peak > 35.0f);
    CHECK(peak <= 40.01f);
    // DRIFT: a wander within its amount.
    c.vibrato = 0.0;
    c.drift = 15.0;
    p = pitch_line_of(c, SpeechMode::tune);
    CHECK(std::any_of(p.cents.begin(), p.cents.end(), [](float v) { return std::abs(v) > 1.0f; }));
    CHECK(std::all_of(p.cents.begin(), p.cents.end(), [](float v) { return std::abs(v) <= 15.01f; }));
    // The same settings, the same line.
    CHECK(pitch_line_of(c, SpeechMode::tune) == p);
    // EARLY: the consonant box ahead of the beat by its share.
    c.early = 0.5;
    p = pitch_line_of(c, SpeechMode::tune);
    const auto [c0, c1] = pitch_line_consonant(p);
    CHECK(std::abs(c0 + 0.5 * consonant_seconds) < 1e-9);
    CHECK(std::abs(c1 - c0 - consonant_seconds) < 1e-9);
    CHECK(pitch_line_consonant(PitchLine{}).first == 0.0);
    // ROBOT: flat.
    p = pitch_line_of(c, SpeechMode::robot);
    CHECK(p.flat);
    CHECK(std::all_of(p.cents.begin(), p.cents.end(), [](float v) { return v == 0.0f; }));
    // Issue #430: no consonant box in ROBOT (EARLY does nothing there).
    CHECK_FALSE(pitch_line_has_consonant(p));
    CHECK(pitch_line_has_consonant(pitch_line_of(c, SpeechMode::tune)));
    CHECK(pitch_line_has_consonant(pitch_line_of(c, SpeechMode::world)));
}

TEST_CASE("speech singing panel: the pitch line under the syllables, where there is room", "[speech][layout]")
{
    using namespace pitch_line;
    // 1920's panel (1420 x 400): under the first row of boxes, at most max_h.
    const auto big = layout_speech_panel({10, 32, 1420, 400}, false);
    const auto r = layout_pitch_line(big.syllables, big.syllables.y + speech_panel::syllable_h);
    REQUIRE_FALSE(r.empty());
    CHECK(r.y == big.syllables.y + speech_panel::syllable_h + gap);
    CHECK(r.h == max_h);
    CHECK(r.bottom() <= big.syllables.bottom());
    CHECK(r.x == big.syllables.x);
    CHECK(r.w == big.syllables.w);
    // 1280 with A alone: under one row, between min_h and max_h.
    const auto mid = layout_speech_panel({10, 32, 940, 178}, false);
    const auto m = layout_pitch_line(mid.syllables, mid.syllables.y + speech_panel::syllable_h);
    if (!m.empty()) {
        CHECK(m.h >= min_h);
        CHECK(m.bottom() <= mid.syllables.bottom());
    }
    // 1280 with A and B: no room.
    const auto small = layout_speech_panel({10, 32, 940, 122}, false);
    CHECK(layout_pitch_line(small.syllables, small.syllables.y + speech_panel::syllable_h).empty());
    // Boxes down to the bottom: none.
    CHECK(layout_pitch_line(big.syllables, big.syllables.bottom()).empty());
    CHECK(layout_pitch_line({}, 0).empty());
}
