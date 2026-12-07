// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Synced lengths as modulation targets in the app (issue #301, ADR 0345,
// 0346, 0347): the target list's names, texts and reasons; the brackets on
// the list's entries; and without a window, the editor with the engine
// rendering: assign mode on LFO's Rate, RANDOM's Every and STEP's Length (a
// choice tile), by pointer and by a held ASN pad and a panel knob; each
// control showing the length playing; an LFO switched between SYNC and FREE;
// the layout the same modulated or not at 1280 and 1920.

#include "AssignMode.h"
#include "Controls.h"
#include "ModBrackets.h"
#include "Modulators.h"
#include "PanelKnobs.h"
#include "Theme.h"

#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::LfoSetting;
using pun::engine::ModType;
using pun::ui::ModCtl;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

template <typename E>
std::size_t idx(E v)
{
    return static_cast<std::size_t>(v);
}

std::uint8_t k(ModType t)
{
    return static_cast<std::uint8_t>(t);
}

e::ModAddress length_of(std::size_t m, ModType t)
{
    return e::modulator_setting_address(m, e::modulator_length_setting(t));
}

std::string ctl(std::size_t m, ModCtl c)
{
    return u::mod_action_name({u::ModAction::Kind::ctl, m, c});
}

e::ModulatorSettings with(ModType t, std::size_t setting, float value)
{
    auto s = e::default_modulator_settings(t);
    s.values[setting] = value;
    return s;
}

// M1 a MACRO without smoothing; M2 an LFO (1/4), M3 a RANDOM on GRID (1/4),
// M4 a STEP (1/4); the MODULATORS tab, the brackets' driver and assign mode.
struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    std::optional<u::ViewModel> model;
    juce::Component root;
    std::optional<pun::app::ModulatorsComponent> mods;
    std::optional<pun::app::ModBracketsDriver> driver;
    std::optional<pun::app::AssignOverlay> overlay;
    double now = 0.0;

    explicit Rig(int width = 1096)
    {
        engine.prepare(48000.0, 512);
        model.emplace(engine, [this](const e::Command& c) { return engine.push_command(c); });
        auto macro = with(ModType::macro, idx(e::MacroSetting::value), 0.0f);
        macro.values[idx(e::MacroSetting::smoothing_ms)] = 0.0f;
        REQUIRE(model->set_modulator(0, macro));
        REQUIRE(model->set_modulator(1, with(ModType::lfo, idx(LfoSetting::division), 3.0f)));
        auto random = with(ModType::random, idx(e::RandomSetting::division), 2.0f);
        random.values[idx(e::RandomSetting::trigger)] = static_cast<float>(e::RandomTrigger::grid);
        REQUIRE(model->set_modulator(2, random));
        REQUIRE(model->set_modulator(3, with(ModType::step, idx(e::StepSetting::length), 2.0f)));
        root.setBounds(0, 0, width, 220);
        mods.emplace(*model);
        root.addAndMakeVisible(*mods);
        mods->setBounds(0, 0, width, 220);
        driver.emplace(*model, root);
        overlay.emplace(*model, root);
        frame();
    }

    void frame()
    {
        now += 40.0;
        const auto dirty = model->update(now);
        mods->tick(dirty, now);
        driver->tick(now, true);
        overlay->tick();
    }
    // A bar and a bit: past a grid line of every length up to 1 BAR.
    void play()
    {
        std::vector<float> l(512);
        std::vector<float> r(512);
        float* out[] = {l.data(), r.data()};
        for (int i = 0; i < 200; ++i) {
            engine.render(nullptr, 0, out, 2, 512);
            e::Event ev{};
            while (engine.pop_event(ev)) {
            }
        }
        frame();
    }
    void macro(float v)
    {
        REQUIRE(model->set_modulator_setting(0, idx(e::MacroSetting::value), v));
        play();
    }
    void select(std::size_t m)
    {
        mods->part_released(mods->tile(m), u::PressGesture::Release::tap, {64, 70});
        frame();
        REQUIRE(mods->tab_ui().selected() == m);
    }
    void assign(const e::ModAddress& t, float from, float to)
    {
        e::ModAssignment a;
        a.target = t;
        a.from = from;
        a.to = to;
        REQUIRE(model->assign_modulation(a));
    }
    const pun::app::AssignOverlay::Item* item(const std::string& action)
    {
        const auto& items = overlay->items();
        const auto it = std::find_if(items.begin(), items.end(), [&](const auto& i) { return i.action == action; });
        return it == items.end() ? nullptr : &*it;
    }
    std::optional<e::ModRange> range(const e::ModAddress& t)
    {
        const auto a = u::find_assignment(*model, 0, t);
        return a ? std::optional<e::ModRange>(u::mod_range_of(*a)) : std::nullopt;
    }
    u::ModTargetRow row(std::size_t i)
    {
        const auto rows = u::mod_target_rows(*model, 0);
        REQUIRE(i < rows.size());
        return rows[i];
    }
};


int lavender_pixels(juce::Component& c)
{
    const auto img = c.createComponentSnapshot(c.getLocalBounds(), false, 1.0f);
    int n = 0;
    for (int y = 0; y < img.getHeight(); ++y) {
        for (int x = 0; x < img.getWidth(); ++x) {
            n += img.getPixelAt(x, y) == pun::app::theme::lavender ? 1 : 0;
        }
    }
    return n;
}

} // namespace

TEST_CASE("mod lengths: names, values and ranges read as the controls write them", "[ui][modulators]")
{
    const auto lfo = length_of(1, ModType::lfo);
    const auto step = length_of(8, ModType::step);
    const auto random = length_of(6, ModType::random);
    CHECK(u::mod_target_name(lfo, k(ModType::lfo)) == "M02 RATE");
    CHECK(u::mod_target_name(step, k(ModType::step)) == "M09 LENGTH");
    CHECK(u::mod_target_name(random, k(ModType::random)) == "M07 EVERY");

    // Every entry, with the control's own text.
    const std::vector<std::string> lfo_texts{"1/32", "1/16", "1/8", "1/4", "1/2", "1 BAR", "2 BARS", "4 BARS", "8 BARS"};
    for (std::size_t i = 0; i < lfo_texts.size(); ++i) {
        CHECK(u::mod_target_value_text(lfo, k(ModType::lfo), static_cast<float>(i) / 8.0f) == lfo_texts[i]);
    }
    const std::vector<std::string> grid_texts{"1/16", "1/8", "1/4", "1/2", "1 BAR"};
    for (std::size_t i = 0; i < grid_texts.size(); ++i) {
        CHECK(u::mod_target_value_text(step, k(ModType::step), static_cast<float>(i) / 4.0f) == grid_texts[i]);
        CHECK(u::mod_target_value_text(random, k(ModType::random), static_cast<float>(i) / 4.0f) == grid_texts[i]);
    }
    CHECK(u::mod_target_value_text(lfo, k(ModType::lfo), 0.43f) == "1/4"); // 3.44: the nearest

    // The range: the lengths it reaches, stopping at the ends.
    CHECK(u::mod_range_unit_text(lfo, k(ModType::lfo), 3.0f / 8.0f, {0.0f, -0.25f}) == "1/4 .. 1/16");
    CHECK(u::mod_range_unit_text(lfo, k(ModType::lfo), 3.0f / 8.0f, {-1.0f, 1.0f}) == "1/32 .. 8 BARS");
    CHECK(u::mod_range_unit_text(step, k(ModType::step), 0.5f, {-0.25f, 0.25f}) == "1/8 .. 1/2");
    CHECK(u::mod_range_unit_text(random, k(ModType::random), 0.0f, {0.0f, 0.1f}) == "1/16 .. 1/16"); // under half an entry

    // FEEL: the LFO's Rate writes it, STEP's Length doesn't (its Feel tile does).
    const auto triplet = with(ModType::lfo, idx(LfoSetting::feel), static_cast<float>(e::LfoFeel::triplet));
    CHECK(u::mod_range_unit_text(lfo, k(ModType::lfo), 3.0f / 8.0f, {0.0f, 0.25f}, &triplet) == "1/4T .. 1 BAR T");
    const auto dotted = with(ModType::step, idx(e::StepSetting::feel), static_cast<float>(e::LfoFeel::dotted));
    CHECK(u::mod_target_value_text(step, k(ModType::step), 0.25f, &dotted) == "1/8");
    // A FREE LFO's lengths are still lengths; its FREE Rate stays in Hz.
    const auto free = with(ModType::lfo, idx(LfoSetting::rate_mode), static_cast<float>(e::LfoRateMode::free));
    CHECK(u::mod_length_text(free, 2) == "1/8");
    CHECK(u::mod_target_value_text(e::modulator_setting_address(1, idx(LfoSetting::free_hz)), k(ModType::lfo), 1.0f) ==
          "40.0 HZ");
    CHECK(u::mod_length_text(e::default_modulator_settings(ModType::env), 0).empty());

    // A row before a readout: lengths, from the player's own.
    e::ModAssignment a;
    a.target = lfo;
    a.to = 0.25f;
    u::ModTargetContext c;
    c.modulator = &triplet; // the default length, 1 BAR
    const auto r = u::mod_target_row(a, nullptr, k(ModType::lfo), c);
    CHECK(r.active);
    CHECK(r.range == "1 BAR T .. 4 BARS T");
}

TEST_CASE("mod lengths: brackets stand on the list's entries, the line on the length playing", "[ui][mod-brackets]")
{
    u::ViewModel::ModulatorsView view;
    const auto t = length_of(1, ModType::lfo);
    e::ModAssignmentReadout r;
    r.target = t;
    r.resolved = t;
    r.kind = k(ModType::lfo);
    r.active = true;
    r.base = 3.0f / 8.0f;
    r.lo = 0.30f; // 2.4
    r.hi = 0.70f; // 5.6
    r.value = 0.70f;
    view.readouts.push_back(r);
    view.length[1] = 4; // the change still waits for its line
    const u::ValueSpec rate{0.0f, 8.0f, 5.0f, 0, u::Curve::linear, ""};
    auto b = u::mod_brackets_of(view, t, rate);
    REQUIRE(b.total == 1);
    CHECK(b.shown[0].span.lo == Approx(2.0f / 8.0f));
    CHECK(b.shown[0].span.hi == Approx(6.0f / 8.0f));
    REQUIRE(b.value);
    CHECK(*b.value == Approx(4.0f / 8.0f));
    CHECK(b.length == 4);
    // Geometry: a mark by the brackets, clear of the text; on a 44 px tile
    // MAX and MIN share one line under it.
    b.max_mark = b.min_mark = true;
    const auto g = u::layout_mod_brackets({0.0f, 0.0f, 50.0f, 44.0f}, u::ModBracketAxis::vertical, b, 20.0f, 20.0f);
    REQUIRE(g.value);
    CHECK(g.value->a.x >= 36.0f);
    REQUIRE(g.max_at);
    REQUIRE(g.min_at);
    CHECK_FALSE(g.mark_words);
    CHECK(g.max_at->y == g.min_at->y);
    CHECK(g.max_at->y >= 20.0f);
    b = u::mod_brackets_of(view, t, rate);
    view.length[1] = 6;
    CHECK_FALSE(u::mod_brackets_of(view, t, rate) == b); // repainted

    // Another setting: as before, no length.
    view.readouts[0].target = view.readouts[0].resolved = e::modulator_setting_address(1, idx(LfoSetting::phase_deg));
    b = u::mod_brackets_of(view, view.readouts[0].resolved, {0.0f, 360.0f, 0.0f, 0, u::Curve::linear, "DEG"});
    REQUIRE(b.total == 1);
    CHECK(b.shown[0].span.lo == Approx(0.30f).margin(0.001));
    CHECK_FALSE(b.length);
}

TEST_CASE("mod lengths ui: assign mode takes Rate, Every and Length by tap, drag and a held pad", "[ui][assign]")
{
    Rig r;
    const struct {
        std::size_t m;
        ModType type;
        ModCtl ctl;
    } cases[] = {{1, ModType::lfo, ModCtl::lfo_rate},
                 {2, ModType::random, ModCtl::random_division},
                 {3, ModType::step, ModCtl::step_length}};
    r.overlay->latch(0);
    for (const auto& c : cases) {
        INFO(u::mod_ctl_label(c.ctl));
        r.select(c.m);
        const auto action = ctl(c.m, c.ctl);
        const auto target = length_of(c.m, c.type);
        const auto own = r.model->modulators().settings[c.m].values[target.param];
        REQUIRE(r.item(action) != nullptr);
        CHECK(r.item(action)->address == target);
        CHECK(r.item(action)->rect.getWidth() >= 44);
        CHECK(r.item(action)->rect.getHeight() >= 44);
        const auto at = r.item(action)->rect.getCentre();
        r.overlay->press_at(at);
        r.overlay->release_at(at);
        r.frame();
        CHECK(r.range(target) == e::default_mod_range(ModType::macro));
        r.overlay->press_at(at);
        r.overlay->drag_to(at.translated(0, -10));
        r.overlay->drag_to(at.translated(0, -25));
        r.overlay->release_at(at.translated(0, -25));
        r.frame();
        REQUIRE(r.range(target));
        CHECK(r.range(target)->to > e::default_mod_range(ModType::macro).to);
        CHECK(r.model->modulators().settings[c.m].values[target.param] == own); // the control didn't move
    }
    // STEP's other choices aren't outlined.
    for (const auto c : {ModCtl::step_count, ModCtl::step_feel, ModCtl::step_retrigger}) {
        CHECK(r.item(ctl(3, c)) == nullptr);
    }
    r.overlay->end();

    // A held ASN pad and a panel knob: Length is assigned, Feel steps.
    const auto target = length_of(3, ModType::step);
    REQUIRE(r.model->remove_modulation(0, target, false));
    r.frame();
    pun::app::PanelKnobController panels(r.root);
    int feels = 0;
    int lengths = 0;
    panels.add_source(*r.mods, [&] { return r.mods->knob_panels(); });
    panels.read = [](const std::string&) -> std::optional<float> { return 0.5f; };
    panels.perform = [](const e::AppAction&) {};
    panels.read_choice = [&](const std::string& name) { return r.mods->choice_index(*u::parse_mod_action(name)); };
    panels.set_choice = [&](const std::string& name, int) {
        feels += name == ctl(3, ModCtl::step_feel) ? 1 : 0;
        lengths += name == ctl(3, ModCtl::step_length) ? 1 : 0;
    };
    panels.intercept = [&](const e::AppAction& knob, const std::string& name, float delta) {
        return r.overlay->free_turn(knob, name, delta);
    };
    const auto all = r.mods->knob_panels();
    REQUIRE(all.size() == 1);
    ModCtl turned = ModCtl::step_length;
    panels.knob_number = [&](const e::AppAction&) -> std::optional<int> {
        const auto& names = all[0].controls;
        return static_cast<int>(std::find(names.begin(), names.end(), ctl(3, turned)) - names.begin()) + 1;
    };
    panels.focus(all[0].id, r.now);
    e::AppAction knob;
    knob.name = e::free_knob_action;
    knob.continuous = true;
    r.overlay->pad(0, true, r.now);
    CHECK(panels.turn(knob, 30.0f / 127.0f, r.now));
    r.frame();
    REQUIRE(r.range(target));
    CHECK(r.range(target)->to == Approx(0.30f));
    CHECK(lengths == 0);
    turned = ModCtl::step_feel;
    CHECK(panels.turn(knob, 30.0f / 127.0f, r.now));
    CHECK(feels == 1);
    r.overlay->pad(0, false, r.now + 1000.0);
    turned = ModCtl::step_length; // not held: it steps as before
    CHECK(panels.turn(knob, 30.0f / 127.0f, r.now));
    CHECK(lengths == 1);
}

TEST_CASE("mod lengths ui: the controls show the length playing, the fill the player's own", "[ui][modulators]")
{
    Rig r;
    r.assign(length_of(1, ModType::lfo), 0.0f, 0.25f);    // 1/4 .. 1 BAR
    r.assign(length_of(2, ModType::random), 0.0f, -0.5f); // 1/4 .. 1/16
    r.assign(length_of(3, ModType::step), 0.0f, 0.5f);    // 1/4 .. 1 BAR
    r.macro(0.0f);
    CHECK(r.row(0).range == "1/4 .. 1 BAR");
    CHECK(r.row(1).range == "1/4 .. 1/16");
    CHECK(r.row(2).range == "1/4 .. 1 BAR");
    CHECK(r.row(0).value == "1/4");

    r.macro(1.0f);
    CHECK(r.row(0).value == "1 BAR");
    CHECK(r.row(1).value == "1/16");
    CHECK(r.row(2).value == "1 BAR");

    r.select(1);
    auto& rate = *r.mods->knob(ModCtl::lfo_rate);
    CHECK(rate.mod_brackets().length == 5);
    CHECK(rate.value() == 3.0f); // the fill
    r.select(2);
    CHECK(r.mods->knob(ModCtl::random_division)->mod_brackets().length == 0);
    r.select(3);
    auto& length = *r.mods->choice(ModCtl::step_length);
    CHECK(length.mod_brackets().total == 1);
    CHECK(length.mod_brackets().tag == "M1");
    CHECK(length.shown_text() == "1 BAR");
    CHECK(length.index() == 2);
    CHECK(length.mod_normal() == Approx(0.5f));
    CHECK(r.mods->choice(ModCtl::step_feel)->mod_brackets().empty());
    const int modulated = lavender_pixels(length);

    // The player's own change: the list's range and the control follow it.
    REQUIRE(u::set_mod_choice(*r.model, 3, ModCtl::step_length, 0)); // 1/16
    r.play();
    CHECK(length.index() == 0);
    CHECK(length.shown_text() == "1/4");
    CHECK(r.row(2).range == "1/16 .. 1/4");
    // Removed: the choice tile again.
    REQUIRE(r.model->remove_modulation(0, length_of(3, ModType::step), false));
    r.play();
    CHECK(length.mod_brackets().empty());
    CHECK(length.shown_text() == "1/16");
    CHECK(lavender_pixels(length) != modulated);
}

TEST_CASE("mod lengths ui: an LFO's synced Rate and FREE Rate are two targets on one control", "[ui][modulators]")
{
    Rig r;
    const auto synced = length_of(1, ModType::lfo);
    const auto free = e::modulator_setting_address(1, idx(LfoSetting::free_hz));
    r.assign(synced, 0.0f, 0.25f);
    r.assign(free, 0.0f, 0.5f);
    r.macro(1.0f);
    r.select(1);
    auto& rate = *r.mods->knob(ModCtl::lfo_rate);
    CHECK(rate.mod_brackets().total == 1);
    CHECK(rate.mod_brackets().length == 5);
    CHECK(r.row(0).active);
    CHECK(r.row(0).value == "1 BAR");
    CHECK_FALSE(r.row(1).active);
    CHECK(r.row(1).name == "M02 RATE");
    CHECK(r.row(1).reason == "LFO IS SYNCED");

    REQUIRE(u::set_mod_choice(*r.model, 1, ModCtl::lfo_rate_mode, 1)); // FREE
    r.play();
    CHECK(rate.mod_brackets().total == 1);
    CHECK_FALSE(rate.mod_brackets().length); // the player's Hz, as before
    CHECK(rate.mod_brackets().shown[0].span.lo == Approx(rate.normal()).margin(0.002));
    CHECK_FALSE(r.row(0).active);
    CHECK(r.row(0).reason == "LFO IS FREE");
    CHECK(r.row(1).active);
    CHECK(r.row(1).value.ends_with(" HZ"));
    r.overlay->latch(0);
    r.frame();
    REQUIRE(r.item(ctl(1, ModCtl::lfo_rate)) != nullptr);
    CHECK(r.item(ctl(1, ModCtl::lfo_rate))->address == free);

    REQUIRE(u::set_mod_choice(*r.model, 1, ModCtl::lfo_rate_mode, 0)); // SYNC again
    r.play();
    CHECK(r.item(ctl(1, ModCtl::lfo_rate))->address == synced);
    CHECK(rate.mod_brackets().length == 5);
    CHECK(r.row(0).active);
    CHECK(r.row(1).reason == "LFO IS SYNCED");
}

TEST_CASE("mod lengths ui: the layout is the same modulated or not, at 1280 and 1920", "[ui][modulators]")
{
    for (const int width : {1096, 1736}) {
        INFO(width);
        Rig r(width);
        const auto bounds = [&] {
            std::vector<juce::Rectangle<int>> out;
            for (const std::size_t m : {1u, 2u, 3u}) {
                r.select(m);
                for (std::size_t c = 0; c < u::mod_ctl_count; ++c) {
                    const auto id = static_cast<ModCtl>(c);
                    const juce::Component* part = r.mods->choice(id);
                    if (part == nullptr) {
                        part = r.mods->knob(id);
                    }
                    if (part->isVisible()) {
                        out.push_back(part->getBounds());
                    }
                }
            }
            return out;
        };
        const auto before = bounds();
        for (const auto& [m, type] : {std::pair{1u, ModType::lfo}, {2u, ModType::random}, {3u, ModType::step}}) {
            r.assign(length_of(m, type), 0.0f, 0.5f);
        }
        r.macro(1.0f);
        CHECK(bounds() == before);
        CHECK(std::all_of(before.begin(), before.end(),
                          [](const auto& b) { return b.getWidth() >= 44 && b.getHeight() >= 44; }));
    }
}
