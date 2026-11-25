// The MODULATORS tab's editor (issue #121), the plain part: each type's
// controls (LFO, RANDOM, MACRO; none yet for ENV, NOTE, STEP), their values
// and the settings they write, their readouts and dimming, the learn names
// (knobs value actions, choices presses), the editor's layout at 1280 / 1920
// for 220 / 400, the demo states; and with an engine: knobs, choices, a
// type change (defaults, ON and assignments kept), learned values and the
// free knob's reading.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::LfoSetting;
using pun::engine::MacroSetting;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::RandomSetting;
using pun::ui::BottomHeight;
using pun::ui::ModAction;
using pun::ui::ModCtl;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

template <typename E>
std::size_t at(E e)
{
    return static_cast<std::size_t>(e);
}

ModulatorSettings defaults(ModType type)
{
    return pun::engine::default_modulator_settings(type);
}

} // namespace

TEST_CASE("modulator editor: each type's controls", "[ui][modulators]")
{
    using pun::ui::mod_type_choices;
    using pun::ui::mod_type_knobs;
    CHECK(std::vector<ModCtl>(mod_type_choices(ModType::lfo).begin(), mod_type_choices(ModType::lfo).end()) ==
          std::vector<ModCtl>{ModCtl::lfo_shape, ModCtl::lfo_rate_mode, ModCtl::lfo_feel, ModCtl::lfo_retrigger});
    CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::lfo).begin(), mod_type_knobs(ModType::lfo).end()) ==
          std::vector<ModCtl>{ModCtl::lfo_rate, ModCtl::lfo_phase, ModCtl::lfo_track});
    CHECK(mod_type_choices(ModType::random).size() == 1);
    CHECK(mod_type_knobs(ModType::random).size() == 4);
    CHECK(mod_type_choices(ModType::macro).empty());
    CHECK(mod_type_knobs(ModType::macro).size() == 2);
    for (const auto t : {ModType::none, ModType::env, ModType::note, ModType::step}) {
        CHECK(mod_type_choices(t).empty());
        CHECK(mod_type_knobs(t).empty());
        CHECK_FALSE(pun::ui::mod_type_has_controls(t));
    }
    for (const auto t : {ModType::lfo, ModType::random, ModType::macro}) {
        CHECK(pun::ui::mod_type_has_controls(t));
        // At most 4 a row (the layout's columns); each its type's, choices on
        // top, knobs below.
        CHECK(mod_type_choices(t).size() <= pun::ui::mods::ctl_cols);
        CHECK(mod_type_knobs(t).size() <= pun::ui::mods::ctl_cols);
        for (const auto c : mod_type_choices(t)) {
            CHECK(pun::ui::mod_ctl_type(c) == t);
            CHECK(pun::ui::mod_ctl_is_choice(c));
            CHECK_FALSE(pun::ui::mod_ctl_choices(c).empty());
        }
        for (const auto c : mod_type_knobs(t)) {
            CHECK(pun::ui::mod_ctl_type(c) == t);
            CHECK_FALSE(pun::ui::mod_ctl_is_choice(c));
        }
    }
    // Every control is in its type's list once; keys and labels are set.
    std::set<std::string> keys;
    for (std::size_t i = 0; i < pun::ui::mod_ctl_count; ++i) {
        const auto c = static_cast<ModCtl>(i);
        const auto t = pun::ui::mod_ctl_type(c);
        const auto ch = mod_type_choices(t);
        const auto kn = mod_type_knobs(t);
        const auto n = std::count(ch.begin(), ch.end(), c) + std::count(kn.begin(), kn.end(), c);
        CHECK(n == 1);
        CHECK_FALSE(pun::ui::mod_ctl_label(c).empty());
        CHECK(keys.insert(std::string(pun::ui::mod_ctl_key(c))).second);
    }
    CHECK(pun::ui::mod_editor_types.size() == 6);
    CHECK(pun::ui::mod_editor_types[0] == ModType::lfo);
    CHECK(pun::ui::mod_editor_types[5] == ModType::macro);
}

TEST_CASE("modulator editor: values to settings and back, readouts, dimming", "[ui][modulators]")
{
    using namespace pun::ui;
    // LFO Rate: synced, the 9 divisions (1 BAR the default) with its feel.
    auto lfo = defaults(ModType::lfo);
    {
        const auto spec = mod_ctl_spec(ModCtl::lfo_rate, lfo);
        CHECK(spec.min == 0.0f);
        CHECK(spec.max == 8.0f);
        CHECK(spec.def == 5.0f);
        CHECK(spec.decimals == 0);
        CHECK(mod_ctl_setting(ModCtl::lfo_rate, lfo) == at(LfoSetting::division));
        CHECK(mod_ctl_value(ModCtl::lfo_rate, lfo) == 5.0f);
        CHECK(mod_ctl_text(ModCtl::lfo_rate, lfo, 5.0f) == "1 BAR");
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, lfo, 2.4f) == 2.0f);
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, lfo, 11.0f) == 8.0f);
        auto t = lfo;
        t.values[at(LfoSetting::feel)] = 1.0f; // triplet
        CHECK(mod_ctl_text(ModCtl::lfo_rate, t, 2.0f) == "1/8T");
    }
    // FREE: 0..1 of the engine's log scale (0.01..40 Hz); 1 Hz the default.
    auto free = lfo;
    free.values[at(LfoSetting::rate_mode)] = 1.0f;
    free.values[at(LfoSetting::free_hz)] = 1.0f;
    {
        const auto spec = mod_ctl_spec(ModCtl::lfo_rate, free);
        CHECK(spec.max == 1.0f);
        CHECK(mod_ctl_setting(ModCtl::lfo_rate, free) == at(LfoSetting::free_hz));
        const float u = mod_ctl_value(ModCtl::lfo_rate, free);
        CHECK(u > 0.0f);
        CHECK(u < 1.0f);
        CHECK(spec.def == Approx(u));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, u) == Approx(1.0f).epsilon(1e-4));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, 0.0f) == Approx(0.01f));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, 1.0f) == Approx(40.0f));
        CHECK(mod_ctl_text(ModCtl::lfo_rate, free, u) == "1.00 HZ");
        CHECK(mod_ctl_text(ModCtl::lfo_rate, free, 1.0f) == "40.0 HZ");
    }
    // Phase in degrees; Track T01..T16, then SEL.
    CHECK(mod_ctl_spec(ModCtl::lfo_phase, lfo).max == 360.0f);
    CHECK(mod_ctl_text(ModCtl::lfo_phase, lfo, 90.0f) == "90 DEG");
    CHECK(mod_ctl_spec(ModCtl::lfo_track, lfo).max == 16.0f);
    CHECK(mod_ctl_text(ModCtl::lfo_track, lfo, 1.0f) == "T02");
    CHECK(mod_ctl_text(ModCtl::lfo_track, lfo, 16.0f) == "SEL");
    CHECK(mod_ctl_setting_value(ModCtl::lfo_track, lfo, 16.0f) == 255.0f);
    CHECK(mod_ctl_setting_value(ModCtl::lfo_track, lfo, 2.4f) == 2.0f);
    {
        auto t = lfo;
        t.values[at(LfoSetting::note_track)] = 255.0f;
        CHECK(mod_ctl_value(ModCtl::lfo_track, t) == 16.0f);
    }
    // Choices.
    CHECK(mod_ctl_index(ModCtl::lfo_shape, lfo) == 0);
    CHECK(mod_ctl_choices(ModCtl::lfo_shape)[4] == "S&H");
    CHECK(mod_ctl_choices(ModCtl::lfo_retrigger).size() == 3);
    CHECK(mod_ctl_index(ModCtl::lfo_rate_mode, free) == 1);
    // Dimmed where not heard: Feel in FREE, Track unless NOTE retriggers.
    CHECK_FALSE(mod_ctl_dim(ModCtl::lfo_feel, lfo));
    CHECK(mod_ctl_dim(ModCtl::lfo_feel, free));
    CHECK(mod_ctl_dim(ModCtl::lfo_track, lfo));
    {
        auto t = lfo;
        t.values[at(LfoSetting::retrigger)] = 1.0f; // NOTE
        CHECK_FALSE(mod_ctl_dim(ModCtl::lfo_track, t));
    }

    // RANDOM: GRID by default (Track dimmed), every 1/4, seed 0, no smoothing.
    auto rnd = defaults(ModType::random);
    CHECK(mod_ctl_index(ModCtl::random_trigger, rnd) == 1);
    CHECK(mod_ctl_dim(ModCtl::random_track, rnd));
    CHECK_FALSE(mod_ctl_dim(ModCtl::random_division, rnd));
    CHECK(mod_ctl_text(ModCtl::random_division, rnd, mod_ctl_value(ModCtl::random_division, rnd)) == "1/4");
    CHECK(mod_ctl_spec(ModCtl::random_division, rnd).max == 4.0f);
    CHECK(mod_ctl_spec(ModCtl::random_seed, rnd).max == 9999.0f);
    CHECK(mod_ctl_setting_value(ModCtl::random_seed, rnd, 41.6f) == 42.0f);
    CHECK(mod_ctl_text(ModCtl::random_seed, rnd, 42.0f) == "42");
    CHECK(mod_ctl_value(ModCtl::random_smoothing, rnd) == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, rnd, 0.0f) == 0.0f); // the bottom is 0 ms
    CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, rnd, 1.0f) == Approx(5000.0f));
    CHECK(mod_ctl_text(ModCtl::random_smoothing, rnd, 1.0f) == "5.0 S");
    {
        auto t = rnd;
        t.values[at(RandomSetting::smoothing_ms)] = 30.0f;
        const float u = mod_ctl_value(ModCtl::random_smoothing, t);
        CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, t, u) == Approx(30.0f).epsilon(1e-3));
        CHECK(mod_ctl_text(ModCtl::random_smoothing, t, u) == "30 MS");
        t.values[at(RandomSetting::trigger)] = 0.0f; // NOTE
        CHECK(mod_ctl_dim(ModCtl::random_division, t));
        CHECK_FALSE(mod_ctl_dim(ModCtl::random_track, t));
    }

    // MACRO: its value in %, smoothing on the log scale (20 ms default).
    auto mac = defaults(ModType::macro);
    mac.values[at(MacroSetting::value)] = 0.62f;
    CHECK(mod_ctl_value(ModCtl::macro_value, mac) == Approx(62.0f));
    CHECK(mod_ctl_text(ModCtl::macro_value, mac, 62.0f) == "62%");
    CHECK(mod_ctl_setting_value(ModCtl::macro_value, mac, 25.0f) == Approx(0.25f));
    CHECK(mod_ctl_setting_value(ModCtl::macro_value, mac, 140.0f) == 1.0f);
    const float su = mod_ctl_value(ModCtl::macro_smoothing, mac);
    CHECK(mod_ctl_spec(ModCtl::macro_smoothing, mac).def == Approx(su));
    CHECK(mod_ctl_text(ModCtl::macro_smoothing, mac, su) == "20 MS");
    CHECK(mod_ctl_setting_value(ModCtl::macro_smoothing, mac, 1.0f) == Approx(10000.0f));

    // Every knob's value maps back to its own setting (within the rounding).
    for (const auto t : {ModType::lfo, ModType::random, ModType::macro}) {
        const auto s = defaults(t);
        for (const auto c : mod_type_knobs(t)) {
            const float v = mod_ctl_value(c, s);
            CHECK(mod_ctl_setting_value(c, s, v) == Approx(s.values[mod_ctl_setting(c, s)]).margin(1e-3));
            const auto spec = mod_ctl_spec(c, s);
            CHECK(v >= spec.min);
            CHECK(v <= spec.max);
        }
    }
}

TEST_CASE("modulator editor: learn names, value actions and presses", "[ui][modulators]")
{
    using namespace pun::ui;
    CHECK(mod_action_name({ModAction::Kind::ctl, 2, ModCtl::lfo_rate}) == "mod_m03_lfo_rate");
    CHECK(mod_action_name({ModAction::Kind::ctl, 15, ModCtl::macro_value}) == "mod_m16_macro_value");
    for (std::size_t m = 0; m < 16; ++m) {
        for (std::size_t c = 0; c < mod_ctl_count; ++c) {
            const ModAction a{ModAction::Kind::ctl, m, static_cast<ModCtl>(c)};
            const auto name = mod_action_name(a);
            CHECK(parse_mod_action(name) == a);
            CHECK(is_mod_value_action(name) == !mod_ctl_is_choice(a.ctl));
        }
    }
    CHECK_FALSE(is_mod_value_action("mod_m01_on"));
    CHECK_FALSE(is_mod_value_action("mod_page"));
    CHECK_FALSE(is_mod_value_action("master_level"));
    CHECK_FALSE(parse_mod_action("mod_m01_lfo_nope"));
    CHECK_FALSE(parse_mod_action("mod_m17_lfo_rate"));
    CHECK(parse_mod_action("mod_m01_on")->kind == ModAction::Kind::on); // the tiles' names stay
}

TEST_CASE("modulator editor: layout at 1280 / 1920 for 220 / 400", "[ui][modulators]")
{
    using namespace pun::ui;
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto& E = L.ed;
            REQUIRE_FALSE(L.editor.empty());
            CHECK(E.area == L.editor);
            CHECK(L.editor.x == 600);
            // The header: number, six type squares, CLEAR (each >= 44 px
            // tall, the squares >= 40 wide), in a row, inside.
            std::vector<Rect> parts{E.name, E.clear, E.scope, E.controls};
            for (const auto& t : E.types) {
                parts.push_back(t);
                CHECK(t.h == 44);
                CHECK(t.w >= mods::ed_type_min);
                CHECK(t.y == E.area.y);
            }
            CHECK(E.clear.w == 88);
            CHECK(E.clear.right() == E.area.right());
            if (!E.summary.empty()) {
                parts.push_back(E.summary);
            }
            if (!E.targets.empty()) {
                parts.push_back(E.targets);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], E.area));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            // The scope beside the controls, larger than a tile's trace.
            CHECK(E.scope.y == E.area.y + mods::ed_head_h + mods::ed_gap);
            CHECK(E.scope.w >= mods::scope_min_w);
            CHECK(E.scope.h >= 150);
            CHECK(E.controls.x > E.scope.right());
            // Choices on top, knobs below, 4 columns, each a 44 px target
            // under its label line.
            for (std::size_t i = 0; i < mods::ctl_cols; ++i) {
                CHECK(inside(E.choice[i], E.controls));
                CHECK(inside(E.knob[i], E.controls));
                CHECK(E.choice[i].h - 18 >= 44);
                CHECK(E.knob[i].h - 18 >= 44);
                CHECK(E.choice[i].w >= 44);
                CHECK(E.knob[i].y > E.choice[i].bottom());
                if (i > 0) {
                    CHECK(E.choice[i].x > E.choice[i - 1].right());
                }
            }
        }
    }
    // The target list's place (#124): right of the controls at 1920; below
    // at 1280 x 400; none at 1280 x 220.
    {
        const auto n = layout_modulators(1096, BottomHeight::normal, 0).ed;
        CHECK(n.targets.empty());
        CHECK(n.summary.empty());
        CHECK(n.scope.w == 1096 - 4 - 600 - 8 - 338);
        const auto g = layout_modulators(1096, BottomHeight::grown, 0).ed;
        CHECK(g.targets.y > g.controls.bottom());
        CHECK(g.targets.w == g.area.w);
        const auto w = layout_modulators(1736, BottomHeight::normal, 0).ed;
        CHECK(w.targets.x > w.controls.right());
        CHECK(w.targets.w >= mods::targets_min_w);
        CHECK(w.scope.w == mods::scope_max_w);
        CHECK_FALSE(w.summary.empty());
        CHECK(w.types[0].w == mods::ed_type_max);
        const auto wg = layout_modulators(1736, BottomHeight::grown, 0).ed;
        CHECK(wg.targets.x > wg.controls.right());
        CHECK(wg.scope.bottom() == wg.area.bottom()); // the scope takes the height
    }
    // Folded: no editor.
    CHECK(layout_modulators(1736, BottomHeight::folded, 0).ed.scope.empty());
    // The demo states that select a type for the editor.
    for (const auto& [name, m] : std::vector<std::pair<std::string, std::size_t>>{{"lfo", 1}, {"random", 6}, {"macro", 10}, {"env", 2}}) {
        const auto d = parse_modulators_demo(name);
        REQUIRE(d);
        CHECK(d->selected == m);
        CHECK(d->page == m / 8);
        CHECK(d->bank[m].type != ModType::none);
        CHECK(d->outputs);
    }
    CHECK(parse_modulators_demo("lfo")->bank[1].type == ModType::lfo);
    CHECK(parse_modulators_demo("random")->bank[6].type == ModType::random);
    CHECK(parse_modulators_demo("macro")->bank[10].type == ModType::macro);
    CHECK(parse_modulators_demo("env")->bank[2].type == ModType::env);
}

TEST_CASE("modulator editor: controls and the type square drive the engine", "[ui][modulators]")
{
    using namespace pun::ui;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto bank = [&](std::size_t m) { return engine.modulation().modulator(m); };

    // An empty slot: no control takes; a type square adds that type, on.
    CHECK_FALSE(set_mod_ctl(model, 0, ModCtl::lfo_phase, 90.0f));
    CHECK(set_mod_type(model, 0, ModType::lfo));
    CHECK(bank(0).type == ModType::lfo);
    CHECK(bank(0).on);
    CHECK_FALSE(set_mod_type(model, 0, ModType::lfo)); // the same type: nothing

    // Knobs and choices write their settings (and show at once).
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_phase, 90.0f));
    CHECK(bank(0).values[at(LfoSetting::phase_deg)] == 90.0f);
    CHECK(model.modulators().settings[0].values[at(LfoSetting::phase_deg)] == 90.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_rate, 2.0f));
    CHECK(bank(0).values[at(LfoSetting::division)] == 2.0f);
    CHECK(set_mod_choice(model, 0, ModCtl::lfo_shape, 4));
    CHECK(bank(0).values[at(LfoSetting::shape)] == 4.0f);
    CHECK(press_mod_choice(model, 0, ModCtl::lfo_shape)); // wraps to SINE
    CHECK(bank(0).values[at(LfoSetting::shape)] == 0.0f);
    CHECK_FALSE(set_mod_choice(model, 0, ModCtl::lfo_shape, 5));
    CHECK_FALSE(set_mod_ctl(model, 0, ModCtl::macro_value, 50.0f)); // not its type
    // FREE: the Rate knob is now Hz (the log scale).
    CHECK(set_mod_choice(model, 0, ModCtl::lfo_rate_mode, 1));
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_rate, 1.0f));
    CHECK(bank(0).values[at(LfoSetting::free_hz)] == Approx(40.0f));
    CHECK(bank(0).values[at(LfoSetting::division)] == 2.0f); // the synced rate kept
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_track, 16.0f));
    CHECK(bank(0).values[at(LfoSetting::note_track)] == 255.0f); // SEL

    // A learned knob (0..1 along the tile) and the free knob's reading.
    const ModAction phase{ModAction::Kind::ctl, 0, ModCtl::lfo_phase};
    CHECK(perform_mod_value(model, phase, 0.5f));
    CHECK(bank(0).values[at(LfoSetting::phase_deg)] == Approx(180.0f));
    CHECK(mod_knob_normal(model, phase) == Approx(0.5f));
    CHECK_FALSE(mod_knob_normal(model, {ModAction::Kind::ctl, 0, ModCtl::macro_value}));
    CHECK_FALSE(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::lfo_shape}, 1.0f)); // a choice
    // A learned press on a choice: the next choice.
    ModulatorsUi ui;
    CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::lfo_retrigger}));
    CHECK(bank(0).values[at(LfoSetting::retrigger)] == 1.0f);
    CHECK_FALSE(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::lfo_phase})); // a knob: no press

    // A type change: that type's defaults, ON and the assignments kept.
    pun::engine::ModAssignment a;
    a.modulator = 0;
    a.target = pun::engine::channel_address(0, pun::engine::ChannelParam::pan);
    REQUIRE(model.assign_modulation(a));
    REQUIRE(model.set_modulator_on(0, false));
    CHECK(set_mod_type(model, 0, ModType::random));
    CHECK(bank(0).type == ModType::random);
    CHECK_FALSE(bank(0).on);
    CHECK(bank(0).values == defaults(ModType::random).values);
    CHECK(model.modulators().targets[0] == 1);
    CHECK(set_mod_ctl(model, 0, ModCtl::random_seed, 1234.4f));
    CHECK(bank(0).values[at(RandomSetting::seed)] == 1234.0f);
    CHECK(set_mod_choice(model, 0, ModCtl::random_trigger, 0));
    CHECK(set_mod_ctl(model, 0, ModCtl::random_smoothing, 0.0f));
    CHECK(bank(0).values[at(RandomSetting::smoothing_ms)] == 0.0f);

    CHECK(set_mod_type(model, 0, ModType::macro));
    CHECK(set_mod_ctl(model, 0, ModCtl::macro_value, 62.0f));
    CHECK(bank(0).values[at(MacroSetting::value)] == Approx(0.62f));
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::macro_value}, 1.0f));
    CHECK(bank(0).values[at(MacroSetting::value)] == 1.0f);

    // ENV: no controls here yet (#122), but the type square sets it.
    CHECK(set_mod_type(model, 0, ModType::env));
    CHECK(bank(0).type == ModType::env);
    CHECK_FALSE(model.set_modulator_setting(16, 0, 0.0f));
}
