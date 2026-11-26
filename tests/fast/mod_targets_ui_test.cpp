// The MODULATORS editor's target list (issue #124): without a window, its
// callbacks (depth, BI / UNI, SEL, the two-step bin, scroll, page, the free
// knob's touch), learn picks and learned depths drive the engine at 1920 x
// 400; at 1280 x 220 the TARGETS toggle swaps the controls for the list.
// Through a real window at 1280 x 220: the toggle tapped, a depth dragged
// and a target removed with the bin and its check.

#include "Modulators.h"
#include "Theme.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using Catch::Approx;
using pun::app::ModPart;
using pun::app::ModulatorsComponent;
using pun::engine::ModPolarity;
using pun::ui::ModRowZone;

namespace {

void setup(pun::ui::ViewModel& model, const char* name)
{
    const auto demo = pun::ui::parse_modulators_demo(name);
    REQUIRE(demo);
    pun::ui::demo_modulators_setup(model, *demo);
}

bool takes_clicks(juce::Component& c)
{
    bool self = false;
    bool children = false;
    c.getInterceptsMouseClicks(self, children);
    return self;
}


} // namespace

TEST_CASE("mod targets ui: the list's callbacks, scroll, learn and the free knob drive the engine", "[ui][modulators]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    setup(model, "targets");
    ModulatorsComponent tab(model);
    std::string touched;
    tab.on_knob_touch = [&](const std::string& a) { touched = a; };
    tab.setBounds(0, 0, 1736, 400); // 1920 at 400
    tab.set_height(pun::ui::BottomHeight::grown);
    tab.setVisible(true);
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();
    tab.show_demo(*pun::ui::parse_modulators_demo("targets"));
    frame();
    const auto depth = [&](std::size_t i) { return pun::ui::mod_depth_of(pun::ui::mod_assignments_of(model.modulators(), 0).at(i)); }; // M1's row i

    // M1's 14 targets: the list beside the controls, 7 rows shown.
    REQUIRE(tab.tab_ui().selected() == 0);
    auto& list = tab.target_list();
    const auto& ed = tab.tab_layout().ed;
    REQUIRE(list.isVisible());
    CHECK(tab.getLocalArea(list.getParentComponent(), list.getBounds()) ==
          juce::Rectangle<int>(ed.targets.x, ed.targets.y, ed.targets.w, ed.targets.h));
    CHECK(list.list_layout().fit == 7);
    REQUIRE(list.shown_rows() == 7);
    CHECK(list.first() == 0);
    CHECK(list.shown(0).row.name == "T01 LEVEL");
    CHECK(list.shown(3).row.name == "T02 CUTOFF");
    CHECK(list.shown(3).sel); // SEL at 400 for a per-track target
    CHECK_FALSE(list.shown(5).sel); // MASTER LEVEL
    CHECK(list.shown(5).stripe == pun::app::theme::master);
    CHECK(list.shown(6).stripe == pun::app::theme::lavender); // M11 VALUE
    CHECK(list.shown(0).stripe == pun::app::theme::track_colour(0));
    CHECK(tab.tab_layout().ed.targets_swap.empty()); // no TARGETS toggle at 1920
    CHECK_FALSE(takes_clicks(tab.part(ModPart::Kind::ed_name)));

    // Depth: the slider's drag writes the engine.
    list.on_depth(3, -0.5f);
    frame();
    CHECK(depth(3) == Approx(-0.5f));
    CHECK(pun::ui::mod_depth_of(list.shown(3).row.assignment) == Approx(-0.5f));
    // The free knob: a press on a slider makes its row the target.
    list.on_depth_touch(2);
    CHECK(touched == "mod_sel_target_03_depth");
    const auto r = tab.knob_rect(touched);
    REQUIRE(r);
    CHECK(tab.getLocalBounds().contains(*r));
    CHECK(tab.knob_normal(*pun::ui::parse_mod_action(touched)) == Approx(pun::ui::mod_depth_normal(depth(2))));
    // A learned depth: 0..1 over -100..+100%.
    {
        pun::engine::AppAction v;
        v.name = "mod_sel_target_02_depth";
        v.continuous = true;
        v.value = 0.0f;
        tab.perform(*pun::ui::parse_mod_action(v.name), v);
        frame();
        CHECK(depth(1) == -1.0f);
        CHECK(pun::ui::mod_depth_of(list.shown(1).row.assignment) == -1.0f);
    }
    // BI -> UNI.
    REQUIRE(pun::ui::mod_polarity_of(engine.modulation().assignments()[0]) == ModPolarity::bi);
    list.on_tap(0, ModRowZone::polarity);
    frame();
    CHECK(pun::ui::mod_polarity_of(engine.modulation().assignments()[0]) == ModPolarity::uni);
    // SEL: T02 CUTOFF follows the selected track, at the bank's end.
    list.on_tap(3, ModRowZone::sel);
    frame();
    CHECK(list.shown(3).row.name == "T05 FX2 DRIVE");
    CHECK(engine.modulation().assignments().back().follow_selected);
    // The bin: armed, then the check removes that one; the cross cancels.
    const auto count = engine.modulation().assignment_count();
    list.on_tap(1, ModRowZone::bin);
    frame();
    CHECK(engine.modulation().assignment_count() == count);
    list.on_tap(1, ModRowZone::cross);
    frame();
    list.on_tap(1, ModRowZone::check); // not armed: nothing
    frame();
    CHECK(engine.modulation().assignment_count() == count);
    list.on_tap(1, ModRowZone::bin);
    frame();
    list.on_tap(1, ModRowZone::check);
    frame();
    CHECK(engine.modulation().assignment_count() == count - 1);
    CHECK(model.modulators().targets[0] == 13);
    CHECK(list.shown(1).row.name == "T03 SEND A");

    // Scroll and page: 13 rows, 7 shown.
    list.on_scroll(20);
    frame();
    CHECK(list.first() == 6);
    CHECK(list.shown(6).row.name == "SEL CUTOFF");
    list.on_scroll(-2);
    frame();
    CHECK(list.first() == 4);
    list.on_page();
    frame();
    CHECK(list.first() == 6);
    list.on_page(); // from the last page: the top
    frame();
    CHECK(list.first() == 0);

    // MIDI learn: a press on a row's slider picks its depth.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    {
        const auto row = list.row_layout(4).slider;
        const auto p = tab.getLocalPoint(&list, juce::Point<int>(row.x + 10, row.y + 10)).toFloat();
        tab.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, {}, 0.0f, 0.0f, 0.0f, 0.0f,
                                       0.0f, &tab, &tab, juce::Time(), {}, juce::Time(), 1, false));
        CHECK(learn.target() == "mod_sel_target_05_depth");
    }
    learn.stop();
    frame();

    // Another modulator: its own list from the top; none: the empty line.
    tab.show_demo(*pun::ui::parse_modulators_demo("note")); // M6: no targets
    frame();
    CHECK(list.isVisible());
    CHECK(list.shown_rows() == 0);
    CHECK_FALSE(tab.knob_normal(*pun::ui::parse_mod_action("mod_sel_target_01_depth")));
    CHECK_FALSE(tab.knob_rect("mod_sel_target_01_depth"));

    // 1280 x 220: no place for the list; the number is the TARGETS toggle.
    tab.show_demo(*pun::ui::parse_modulators_demo("lfo")); // M2: one target, toggle closed
    tab.set_height(pun::ui::BottomHeight::normal);
    tab.setBounds(0, 0, 1096, 220);
    frame();
    CHECK_FALSE(tab.tab_layout().ed.targets_swap.empty());
    CHECK_FALSE(list.isVisible());
    CHECK(tab.knob(pun::ui::ModCtl::lfo_rate)->isVisible());
    auto& name = tab.part(ModPart::Kind::ed_name);
    CHECK(takes_clicks(name));
    tab.part_released(name, pun::ui::PressGesture::Release::tap, {10, 10});
    frame();
    CHECK(tab.tab_ui().targets_open());
    REQUIRE(list.isVisible());
    CHECK_FALSE(tab.knob(pun::ui::ModCtl::lfo_rate)->isVisible());
    CHECK_FALSE(tab.part(ModPart::Kind::scope).isVisible());
    const auto& sw = tab.tab_layout().ed.targets_swap;
    CHECK(tab.getLocalArea(list.getParentComponent(), list.getBounds()) == juce::Rectangle<int>(sw.x, sw.y, sw.w, sw.h));
    CHECK(list.list_layout().fit == 3);
    REQUIRE(list.shown_rows() == 1);
    CHECK_FALSE(list.shown(0).sel); // no SEL at 220
    // The learned toggle closes it again.
    {
        pun::engine::AppAction v;
        v.name = "mod_targets";
        tab.perform(*pun::ui::parse_mod_action(v.name), v);
        frame();
    }
    CHECK_FALSE(tab.tab_ui().targets_open());
    CHECK_FALSE(list.isVisible());
    CHECK(tab.knob(pun::ui::ModCtl::lfo_rate)->isVisible());
}

TEST_CASE("mod targets ui: at 1280 x 220 the toggle, a depth drag and the bin through a real window; no focus",
          "[ui][modulators][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    setup(model, "bank");

    // The 1280 bottom row at 220 (a window at most 220 px tall: see the
    // MASTER tab's test).
    juce::Component window;
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto down = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        time += 1000; // apart: never a double-click with the tap before
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto depth = [&](std::size_t i) { return pun::ui::mod_depth_of(pun::ui::mod_assignments_of(model.modulators(), 0).at(i)); }; // M1's row i

    // M1 (3 targets: T01 LEVEL, T02 PAN, T03 SEND A at 25%): the list is
    // behind the TARGETS toggle, the number.
    REQUIRE(tab.tab_ui().selected() == 0);
    auto& list = tab.target_list();
    CHECK_FALSE(list.isVisible());
    auto& name = tab.part(ModPart::Kind::ed_name);
    click(name, name.getLocalBounds().getCentre());
    REQUIRE(tab.tab_ui().targets_open());
    REQUIRE(list.isShowing());
    REQUIRE(list.shown_rows() == 3);
    CHECK_FALSE(tab.knob(pun::ui::ModCtl::lfo_rate)->isVisible());
    CHECK_FALSE(list.getWantsKeyboardFocus());
    REQUIRE(depth(1) == Approx(0.25f));

    // T02 PAN's slider dragged 50 px right: +50% more depth (200 px is the
    // whole -100..+100% range).
    {
        const auto s = list.row_layout(1).slider;
        const auto from = window.getLocalPoint(&list, juce::Point<int>(s.x + s.w / 2, s.y + s.h / 2));
        time += 1000;
        mouse(from, down);
        for (int k = 1; k <= 5; ++k) {
            mouse(from + juce::Point<int>(10 * k, 0), down);
            frame();
        }
        mouse(from + juce::Point<int>(50, 0), juce::ModifierKeys());
        frame();
    }
    CHECK(depth(1) == Approx(0.75f).margin(0.03f));
    CHECK(pun::ui::mod_depth_of(list.shown(1).row.assignment) == Approx(depth(1)));

    // BI / UNI tapped.
    const auto pol = pun::ui::mod_polarity_of(engine.modulation().assignments()[1]);
    {
        const auto p = list.row_layout(1).polarity;
        click(list, {p.x + p.w / 2, p.y + p.h / 2});
    }
    CHECK(pun::ui::mod_polarity_of(engine.modulation().assignments()[1]) != pol);

    // The bin, then its check: T02 PAN goes; M1 keeps the other two.
    const auto before = engine.modulation().assignment_count();
    {
        const auto b = list.row_layout(1).bin;
        click(list, {b.x + b.w / 2, b.y + b.h / 2});
        CHECK(engine.modulation().assignment_count() == before);
        click(list, {b.x + b.w / 2, b.y + b.h / 2}); // the check, in the bin's place
    }
    CHECK(engine.modulation().assignment_count() == before - 1);
    CHECK(model.modulators().targets[0] == 2);
    REQUIRE(list.shown_rows() == 2);
    CHECK(list.shown(1).row.name == "T03 SEND A");

    // The toggle again: the controls back.
    click(name, name.getLocalBounds().getCentre());
    CHECK_FALSE(tab.tab_ui().targets_open());
    CHECK(tab.knob(pun::ui::ModCtl::lfo_rate)->isShowing());
    CHECK_FALSE(list.isVisible());
    window.removeFromDesktop();
}
