// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's groups as panels (issue #237, ADR 0275) through a real window's
// peer: a tap on a group (a tile, its choice, the gap between its sections)
// focuses it; unlearned CCs then turn its continuous controls by knob number
// (the envelope's A, D, S, R; FM's Ratio, Fine, Amount, Feedback; the
// filter's), relatively; the envelope switch changes the envelope's knobs
// (FM: VEL fifth); a tap on the wave puts its S and E on the knobs; the
// focus follows the selected track, its controls following the sound's kind
// (an oscillator's pitch is Oct and Cents), and is cleared where the group
// isn't (a keymap has no pitch).

#include "FreeKnob.h"
#include "PanelKnobs.h"
#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <vector>

using Catch::Approx;
using pun::app::FreeKnobController;
using pun::app::PanelKnobController;
using pun::app::ShapeComponent;
using pun::engine::ControlEvent;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;

namespace {

// The knobs as the frame wires them (see panel_knobs_ui_test).
struct Knobs {
    pun::engine::InputMapper mapper;
    pun::ui::KnobOrder order;
    pun::ui::ModBank bank{};
    FreeKnobController& free;

    void cc(int number, int value, double now, const std::function<void(const pun::engine::AppAction&)>& perform)
    {
        (void)order.hear("TEST", number);
        std::vector<pun::engine::Command> out;
        std::vector<pun::engine::AppAction> app;
        mapper.handle(ControlEvent::axis("midi:ch1:cc:" + std::to_string(number), static_cast<float>(value) / 127.0f),
                      out, &app);
        for (const auto& a : app) {
            if (a.name == pun::engine::free_knob_action) {
                free.turn(a, now);
            } else {
                perform(a);
            }
        }
    }
    [[nodiscard]] std::optional<int> number(const pun::engine::AppAction& k) const
    {
        return order.knob("TEST", k.cc, [&](int c) { return pun::ui::knob_learned(mapper, bank, k.channel, c); });
    }
    [[nodiscard]] int count() const
    {
        return order.count("TEST", [&](int c) { return pun::ui::knob_learned(mapper, bank, 1, c); });
    }
};

std::shared_ptr<const pun::engine::Keymap> two_zone_keymap()
{
    std::vector<float> v(4800, 0.2f);
    std::vector<pun::engine::KeymapZone> zones;
    for (int r = 0; r < 2; ++r) {
        pun::engine::KeymapZone z;
        z.sample = pun::engine::Sample::make_mono(48000.0, v);
        z.key_lo = static_cast<std::uint8_t>(36 + r * 12);
        z.key_hi = static_cast<std::uint8_t>(47 + r * 12);
        z.root_key = static_cast<std::uint8_t>(40 + r * 12);
        zones.push_back(z);
    }
    return pun::engine::Keymap::make(std::move(zones));
}

} // namespace

TEST_CASE("shape panels ui: a tapped SHAPE group's controls on knobs 1..N; FM, the envelope switch, the wave; "
          "following the track and the sound's kind",
          "[ui][panel_knobs][shape][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // Track 1: a 4 s sample; track 2: an oscillator; track 3: a keymap.
    std::vector<float> v(192000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(i) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.amp = {0.05, 0.5, 0.6f, 0.4};
    REQUIRE(model.publish_zone(0, z));
    REQUIRE(model.make_osc(1));
    pun::engine::SamplerZone km;
    km.keymap = two_zone_keymap();
    REQUIRE(km.keymap != nullptr);
    REQUIRE(model.publish_zone(2, km));

    // SHAPE as wide as at 1920, with every row on one page.
    juce::Component window;
    ShapeComponent shape(model);
    window.setSize(1440, 520);
    shape.setBounds(0, 0, 1440, 520);
    window.addAndMakeVisible(shape);
    FreeKnobController free(window);
    PanelKnobController panels(window);
    double now = 0.0;
    const auto read = [&](const std::string& action) { return shape.knob_normal(action); };
    const auto perform = [&](const pun::engine::AppAction& a) { shape.perform(a); };
    free.read = read;
    free.perform = perform;
    panels.read = read;
    panels.perform = perform;
    panels.clock = [&] { return now; };
    panels.add_source(shape, [&] { return shape.knob_panels(); });
    Knobs knobs{pun::engine::InputMapper(pun::engine::default_mapping()), {}, {}, free};
    panels.knob_number = [&](const pun::engine::AppAction& k) { return knobs.number(k); };
    panels.knob_count = [&] { return knobs.count(); };
    free.panel_turn = [&](const pun::engine::AppAction& k, float delta, double t) { return panels.turn(k, delta, t); };

    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        now += 20.0;
        shape.tick(model.update(now), now);
        free.tick(now);
        panels.tick(now);
    };
    frame();
    frame();
    auto& controls = shape.controls();
    REQUIRE(controls.pages() == 1);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> p) {
        time += 400;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(), juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
        frame();
    };
    const auto control = [&](ShapeCtl c) -> pun::app::Control& {
        auto* p = controls.control(c);
        REQUIRE(p != nullptr);
        return *p;
    };
    const auto tap = [&](ShapeCtl c) {
        auto& k = control(c);
        REQUIRE(k.isShowing());
        tap_at(window.getLocalPoint(&k, k.getLocalBounds().getCentre()));
    };
    // A control's place (its label line and its 44 px), in the window.
    const auto bounds = [&](ShapeCtl c) {
        const auto& r = controls.controls_layout().rects[static_cast<std::size_t>(c)];
        return window.getLocalArea(&controls, juce::Rectangle<int>(r.x, r.y, r.w, r.h));
    };
    const auto cc = [&](int number, int value) { knobs.cc(number, value, now, perform); };
    const auto zone = [&](std::size_t t = 0) { return engine.track_zone(t).value(); };

    // The knobs: CC 20-25 turned once each (their first messages only set where they are).
    for (int k = 20; k <= 25; ++k) {
        cc(k, 64);
    }
    frame();
    CHECK(zone().amp.attack_seconds == Approx(0.05));
    CHECK_FALSE(panels.focus_model().has_focus());

    // A tap on Decay focuses the envelope: the frame round Envelope .. Release
    // (the VEL place too), K1-K4 on Attack, Decay, Sustain, Release.
    tap(ShapeCtl::decay);
    REQUIRE(panels.focus_model().id() == "shape_env");
    {
        const auto box = panels.frame_bounds();
        CHECK(box.contains(bounds(ShapeCtl::envelope)));
        CHECK(box.contains(bounds(ShapeCtl::release)));
        CHECK_FALSE(box.contains(bounds(ShapeCtl::rec_into_a)));
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 4);
        CHECK(tags[0]->text() == "K1");
        CHECK(tags[3]->text() == "K4");
        const auto attack = bounds(ShapeCtl::attack);
        CHECK(tags[0]->getRight() == attack.getRight());
        CHECK(tags[0]->getY() == attack.getY()); // the label row
        CHECK(panels.tag_of("shape_attack") == 1);
        CHECK(panels.tag_of("shape_release") == 4);
    }
    // Knob 1 turns Attack up, knob 3 Sustain down, knob 4 Release up.
    cc(20, 84);
    cc(22, 44);
    cc(23, 84);
    frame();
    frame();
    CHECK(zone().amp.attack_seconds > 0.05);
    CHECK(zone().amp.sustain_level < 0.6f);
    CHECK(zone().amp.release_seconds > 0.4);
    CHECK(zone().amp.decay_seconds == Approx(0.5)); // knob 2 not turned
    // Knob 6 (past the four) stays free: the free knob's.
    const auto amp = zone().amp;
    cc(25, 100);
    frame();
    frame();
    CHECK(zone().amp.attack_seconds == Approx(amp.attack_seconds));

    // The switch to FM (a tap on it keeps the focus): the FM envelope's A, D,
    // S, R, then VEL fifth.
    tap(ShapeCtl::envelope);
    tap(ShapeCtl::envelope);
    REQUIRE(controls.env_view() == EnvView::fm);
    CHECK(panels.focus_model().id() == "shape_env");
    CHECK(panels.shown_tags().size() == 5);
    CHECK(panels.tag_of("shape_fm_vel") == 5);
    const auto fm_env = zone().fm.envelope;
    cc(20, 100);
    cc(24, 100);
    frame();
    frame();
    CHECK(zone().fm.envelope.attack_seconds > fm_env.attack_seconds);
    CHECK(zone().fm.env_velocity > 0.0f);
    CHECK(zone().amp.attack_seconds == Approx(amp.attack_seconds)); // the amp's untouched

    // The FM row: a tap on Feedback; Ratio, Fine, Amount, Feedback on 1-4.
    tap(ShapeCtl::fm_feedback);
    REQUIRE(panels.focus_model().id() == "shape_fm");
    CHECK(panels.shown_tags().size() == 4);
    CHECK(panels.tag_of("shape_fm_ratio") == 1);
    CHECK(panels.tag_of("shape_fm_feedback") == 4);
    cc(20, 120);
    cc(21, 80);
    cc(22, 110);
    cc(23, 90);
    frame();
    frame();
    CHECK(zone().fm.ratio > 1.0);
    CHECK(std::fmod(zone().fm.ratio, 0.5) == Approx(0.0)); // on its steps
    CHECK(zone().fm.fine_cents > 0.0);
    CHECK(zone().fm.amount > 0.0);
    CHECK(zone().fm.feedback > 0.0);

    // The filter: its type choice focuses it; Cutoff, Reso, Env.
    tap(ShapeCtl::filter_type);
    REQUIRE(panels.focus_model().id() == "shape_filter");
    const auto filter = zone().filter;
    cc(21, 120);
    frame();
    frame();
    CHECK(zone().filter.resonance > filter.resonance);
    CHECK(zone().filter.cutoff_hz == Approx(filter.cutoff_hz));

    // The gap between TIME and ROOT is the pitch group's.
    {
        const auto readout = bounds(ShapeCtl::time_readout);
        const auto down = bounds(ShapeCtl::root_down);
        REQUIRE(down.getX() > readout.getRight());
        tap_at({(readout.getRight() + down.getX()) / 2, down.getCentreY()});
    }
    REQUIRE(panels.focus_model().id() == "shape_pitch");
    CHECK(panels.tag_of("shape_time") == 1);
    CHECK(panels.tag_of("shape_root_fine") == 2);

    // The wave: S and E on knobs 1 and 2 (no loop).
    {
        const auto& w = shape.shape_layout().strips[0].wave;
        tap_at(window.getLocalPoint(&shape, juce::Point<int>(w.x + w.w / 3, w.y + w.h / 2)));
    }
    REQUIRE(panels.focus_model().id() == "shape_wave_a");
    CHECK(panels.shown_tags().size() == 2);
    CHECK(panels.tag_of("shape_a_start") == 1);
    CHECK(panels.tag_of("shape_a_end") == 2);
    const auto end0 = shape.knob_normal("shape_a_end");
    REQUIRE(end0);
    cc(21, 60); // knob 2: E moves in
    frame();
    frame();
    REQUIRE(shape.knob_normal("shape_a_end"));
    CHECK(*shape.knob_normal("shape_a_end") < *end0 - 0.2f);

    // FM again, then track 2 (an oscillator): FM's knobs drive its FM.
    tap(ShapeCtl::fm_amount);
    REQUIRE(panels.focus_model().id() == "shape_fm");
    const auto t1_amount = zone(0).fm.amount;
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK(panels.focus_model().id() == "shape_fm");
    cc(22, 127);
    frame();
    frame();
    CHECK(zone(1).fm.amount > 0.0);
    CHECK(zone(0).fm.amount == Approx(t1_amount));

    // Its pitch group: Oct and Cents (no wave panel: one cycle drawn).
    tap(ShapeCtl::a_oct);
    REQUIRE(panels.focus_model().id() == "shape_pitch");
    CHECK(panels.tag_of("shape_a_oct") == 1);
    CHECK(panels.tag_of("shape_a_cents") == 2);
    cc(21, 100);
    frame();
    frame();
    CHECK(zone(1).osc.cents > 0.0);
    {
        const auto all = panels.panels();
        CHECK(pun::ui::panel_by_id(all, "shape_wave_a") == nullptr);
    }

    // Track 3 (a keymap): no pitch group, so the focus is cleared.
    REQUIRE(model.select_track(2));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());
    CHECK(panels.frame_bounds().isEmpty());
    // Its envelope, filter and FM are groups.
    tap(ShapeCtl::cutoff);
    REQUIRE(panels.focus_model().id() == "shape_filter");
    const auto km_filter = zone(2).filter;
    cc(21, 127);
    frame();
    frame();
    CHECK(zone(2).filter.resonance > km_filter.resonance);

    // MIDI learn's pause is the controller's (panel_knobs_ui_test); a track
    // with no sound: SHAPE has no panels, the focus goes.
    REQUIRE(model.select_track(5));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());

    window.removeFromDesktop();
}
