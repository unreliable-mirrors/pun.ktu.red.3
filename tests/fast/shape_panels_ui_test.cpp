// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's groups as panels (issue #237, ADR 0275) through a real window's
// peer: a tap on a group (a tile, its choice, the gap between its sections)
// focuses it; unlearned CCs then turn its controls by knob number (the
// envelope's A, D, S, R; FM's Ratio, Fine, Amount, Feedback; the filter's),
// relatively; a tap on the wave puts its S and E on the knobs; the focus
// follows the selected track, its controls following the sound's kind (an
// oscillator's pitch is Sound, Wave, Oct, Vari and Cents; a keymap's Sound alone),
// and is cleared on a track with no sound.
// Issue #241 (ADR 0279): the groups' choices and switches join, stepping one
// option per 8 CC units: the envelope switch on K1 turned AMP to FM (the
// list recomputed, VEL sixth, the switch keeping K1), stopping at AMP; the
// filter type; the tape's ON and Mode; Time; an oscillator's Wave; a dotted
// Sound (no B) doesn't move. Their K tags sit in the label rows.

#include "FreeKnob.h"
#include "PanelKnobs.h"
#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/ui/free_knob.hpp>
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
    free.tag_inset = [&](const std::string& action) { return panels.tag_inset(action); };
    panels.read = read;
    panels.perform = perform;
    // Issue #241 (ADR 0279): SHAPE's choices and switches step.
    panels.read_choice = [&](const std::string& action) { return shape.choice_index(action); };
    panels.set_choice = [&](const std::string& action, int option) { shape.set_choice(action, option); };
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
    // Knob k (1-6) is CC 19 + k; where each is, so a turn is by CC units.
    std::array<int, 6> at{64, 64, 64, 64, 64, 64};
    const auto turn = [&](int k, int units) {
        auto& p = at[static_cast<std::size_t>(k - 1)];
        p += units;
        REQUIRE(p >= 0);
        REQUIRE(p <= 127);
        cc(19 + k, p);
        frame();
        frame();
    };
    // A tag in its control's label row (clear of a choice's lit option, an
    // ON square, a value).
    const auto tag_in_label_row = [&](int k, ShapeCtl c) {
        const auto b = bounds(c);
        for (const auto* t : panels.shown_tags()) {
            if (t->text() == juce::String("K") + juce::String(k)) {
                CHECK(t->getRight() == b.getRight());
                CHECK(t->getY() == b.getY());
                CHECK(t->getBottom() <= b.getY() + pun::ui::shape_ctl::label_h);
                return;
            }
        }
        FAIL("no tag K" << k);
    };

    // The knobs: CC 20-25 turned once each (their first messages only set where they are).
    for (int k = 20; k <= 25; ++k) {
        cc(k, 64);
    }
    frame();
    CHECK(zone().amp.attack_seconds == Approx(0.05));
    CHECK_FALSE(panels.focus_model().has_focus());

    // A tap on Decay focuses the envelope: its area round Envelope .. Release
    // (the VEL place too). Issue #241: the switch AMP / FILTER / FM is K1,
    // then Attack, Decay, Sustain, Release on K2-K5.
    tap(ShapeCtl::decay);
    REQUIRE(panels.focus_model().id() == "shape_env");
    {
        const auto box = panels.focus_area();
        CHECK(box.contains(bounds(ShapeCtl::envelope)));
        CHECK(box.contains(bounds(ShapeCtl::release)));
        CHECK_FALSE(box.contains(bounds(ShapeCtl::rec_into_a)));
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 5);
        CHECK(tags[0]->text() == "K1");
        CHECK(tags[4]->text() == "K5");
        CHECK(panels.tag_of("shape_envelope") == 1);
        CHECK(panels.tag_of("shape_attack") == 2);
        CHECK(panels.tag_of("shape_release") == 5);
        tag_in_label_row(1, ShapeCtl::envelope);
        tag_in_label_row(2, ShapeCtl::attack);
    }
    // Knob 2 turns Attack up, knob 4 Sustain down, knob 5 Release up.
    turn(2, 20);
    turn(4, -20);
    turn(5, 20);
    CHECK(zone().amp.attack_seconds > 0.05);
    CHECK(zone().amp.sustain_level < 0.6f);
    CHECK(zone().amp.release_seconds > 0.4);
    CHECK(zone().amp.decay_seconds == Approx(0.5)); // knob 3 not turned
    // Knob 6 (past the five) stays free: the free knob's.
    const auto amp = zone().amp;
    turn(6, 36);
    CHECK(zone().amp.attack_seconds == Approx(amp.attack_seconds));
    CHECK(controls.env_view() == EnvView::amp);

    // Issue #241: knob 1 turns the switch, one option per 8 CC units: 16
    // units right, AMP to FM. The list is the FM envelope's now (VEL sixth);
    // the switch keeps K1 and the focus.
    turn(1, 16);
    REQUIRE(controls.env_view() == EnvView::fm);
    CHECK(panels.focus_model().id() == "shape_env");
    CHECK(panels.shown_tags().size() == 6);
    CHECK(panels.tag_of("shape_envelope") == 1);
    CHECK(panels.tag_of("shape_fm_attack") == 2);
    CHECK(panels.tag_of("shape_fm_vel") == 6);
    tag_in_label_row(1, ShapeCtl::envelope);
    const auto fm_env = zone().fm.envelope;
    turn(2, 16);
    turn(6, 20);
    CHECK(zone().fm.envelope.attack_seconds > fm_env.attack_seconds);
    CHECK(zone().fm.env_velocity > 0.0f);
    CHECK(zone().amp.attack_seconds == Approx(amp.attack_seconds)); // the amp's untouched
    // 8 left: FILTER (its VEL sixth). 30 more left: AMP, stopped there (no
    // wrap), the turn past the end dropped: 8 right is FILTER again at once.
    turn(1, -8);
    CHECK(controls.env_view() == EnvView::filter);
    CHECK(panels.tag_of("shape_filter_vel") == 6);
    turn(1, -30);
    CHECK(controls.env_view() == EnvView::amp);
    CHECK(panels.shown_tags().size() == 5);
    turn(1, 8);
    CHECK(controls.env_view() == EnvView::filter);
    // Half a step waits; the rest of it steps.
    turn(1, 4);
    CHECK(controls.env_view() == EnvView::filter);
    turn(1, 4);
    CHECK(controls.env_view() == EnvView::fm);

    // Issue #358 (ADR 0378): on into PITCH: Pitch is K1, P.Decay K2, the
    // switch K3. The rest of that turn of knob 1 isn't Pitch's: it does
    // nothing until the knob rested.
    turn(1, 8);
    REQUIRE(controls.env_view() == EnvView::pitch);
    CHECK(panels.focus_model().id() == "shape_env");
    CHECK(panels.shown_tags().size() == 3);
    CHECK(panels.tag_of("shape_pitch_env") == 1);
    CHECK(panels.tag_of("shape_pitch_decay") == 2);
    CHECK(panels.tag_of("shape_envelope") == 3);
    tag_in_label_row(1, ShapeCtl::pitch_env);
    turn(1, 5);
    turn(1, 5);
    CHECK(zone().pitch_env.semitones == 0.0);
    turn(2, 20); // another knob at once
    CHECK(zone().pitch_env.decay_seconds > 0.1);
    now += PanelKnobController::step_rest_ms;
    frame();
    turn(1, 10);
    CHECK(zone().pitch_env.semitones > 0.0);
    CHECK(zone().pitch_env.semitones == std::round(zone().pitch_env.semitones));
    CHECK(controls.env_view() == EnvView::pitch);
    turn(1, -28);
    CHECK(zone().pitch_env.semitones < 0.0);
    turn(2, -20); // knobs 1-3 end where they started: each has 127 units of travel
    // The switch on knob 3, back to FM: K1 again.
    turn(3, -8);
    CHECK(controls.env_view() == EnvView::fm);
    CHECK(panels.tag_of("shape_envelope") == 1);
    const auto fm_decay = zone().fm.envelope.decay_seconds;
    turn(3, -8); // the same turn: not FM's Decay
    CHECK(zone().fm.envelope.decay_seconds == Approx(fm_decay));
    now += PanelKnobController::step_rest_ms;
    frame();
    turn(3, 16);

    // The FM row: a tap on Feedback; Ratio, Fine, Amount, Feedback on 1-4.
    tap(ShapeCtl::fm_feedback);
    REQUIRE(panels.focus_model().id() == "shape_fm");
    CHECK(panels.shown_tags().size() == 5); // issue #444: VARI after FM
    CHECK(panels.tag_of("shape_fm_ratio") == 1);
    CHECK(panels.tag_of("shape_fm_feedback") == 4);
    CHECK(panels.tag_of("shape_vari") == 5);
    turn(1, 40);
    turn(2, 16);
    turn(3, 30);
    turn(4, 26);
    CHECK(zone().fm.ratio > 1.0);
    CHECK(std::fmod(zone().fm.ratio, 0.5) == Approx(0.0)); // on its steps
    CHECK(zone().fm.fine_cents > 0.0);
    CHECK(zone().fm.amount > 0.0);
    CHECK(zone().fm.feedback > 0.0);

    // The filter: its type K1 (OFF / LP / HP / BP), Cutoff, Reso, Env.
    tap(ShapeCtl::cutoff);
    REQUIRE(panels.focus_model().id() == "shape_filter");
    CHECK(panels.tag_of("shape_filter") == 1);
    CHECK(panels.tag_of("shape_cutoff") == 2);
    tag_in_label_row(1, ShapeCtl::filter_type);
    REQUIRE(zone().filter.type == pun::engine::FilterType::off);
    turn(1, 8);
    CHECK(zone().filter.type == pun::engine::FilterType::low_pass);
    CHECK(controls.states()[static_cast<std::size_t>(ShapeCtl::filter_type)].index == 1);
    const auto filter = zone().filter;
    turn(3, 10);
    CHECK(zone().filter.resonance > filter.resonance);
    CHECK(zone().filter.cutoff_hz == Approx(filter.cutoff_hz));

    // The tape: its ON a switch (K1), Length, Rewind, Mode (RESTART / RESUME).
    tap(ShapeCtl::tape_rewind);
    REQUIRE(panels.focus_model().id() == "shape_tape");
    CHECK(panels.shown_tags().size() == 4);
    CHECK(panels.tag_of("shape_tape") == 1);
    CHECK(panels.tag_of("shape_tape_mode") == 4);
    tag_in_label_row(1, ShapeCtl::tape_on);
    tag_in_label_row(4, ShapeCtl::tape_mode);
    // Issue #243: Length draws its value ("8.0S") at its label row's right;
    // K2 sits just left of it, in the label row, never on it.
    const auto value_clear = [&](int k, ShapeCtl c) {
        auto* slider = dynamic_cast<pun::app::ValueControl*>(&control(c));
        REQUIRE(slider != nullptr);
        const auto value = window.getLocalArea(slider, slider->label_row_value());
        REQUIRE_FALSE(value.isEmpty());
        const auto b = bounds(c);
        for (const auto* t : panels.shown_tags()) {
            if (t->text() == juce::String("K") + juce::String(k)) {
                const auto tag = window.getLocalArea(t->getParentComponent(), t->getBounds());
                CHECK_FALSE(tag.intersects(value));
                CHECK(tag.getRight() == value.getX() - pun::ui::knob_tag_value_gap);
                CHECK(tag.getX() >= b.getX());
                CHECK(tag.getY() == b.getY());
                CHECK(tag.getBottom() <= b.getY() + pun::ui::shape_ctl::label_h);
                // The free knob's KNOB tag, on the same control, sits left of it.
                CHECK(panels.tag_inset(slider->knob_action()) == b.getRight() - tag.getX() + 2);
                return;
            }
        }
        FAIL("no tag K" << k);
    };
    CHECK(panels.tag_of("shape_tape_length") == 2);
    value_clear(2, ShapeCtl::tape_length);
    REQUIRE_FALSE(zone().tape.on);
    turn(1, 8);
    CHECK(zone().tape.on);
    turn(4, 8);
    CHECK(zone().tape.mode == pun::engine::TapeMode::resume);
    turn(1, -7);
    CHECK(zone().tape.on); // not a whole step yet
    turn(1, -1);
    CHECK_FALSE(zone().tape.on);
    // The free knob on Length too (a tap on it, then knob 6, past the four):
    // its KNOB tag left of K2, clear of the value; with the K tags gone (a
    // free turn doesn't show them), still clear of the value.
    {
        tap(ShapeCtl::tape_length);
        REQUIRE(panels.focus_model().id() == "shape_tape");
        auto& length = dynamic_cast<pun::app::ValueControl&>(control(ShapeCtl::tape_length));
        const auto in_window = [&](const juce::Component& c) {
            return window.getLocalArea(c.getParentComponent(), c.getBounds());
        };
        turn(6, -10);
        REQUIRE(free.tag().isVisible());
        REQUIRE(panels.tag_of("shape_tape_length") == 2);
        const auto value = window.getLocalArea(&length, length.label_row_value());
        CHECK_FALSE(in_window(free.tag()).intersects(value));
        for (const auto* t : panels.shown_tags()) {
            CHECK_FALSE(in_window(free.tag()).intersects(in_window(*t)));
        }
        now += pun::ui::free_knob_tag_ms;
        frame();
        CHECK(panels.shown_tags().empty());
        turn(6, -10);
        REQUIRE(free.tag().isVisible());
        CHECK(panels.shown_tags().empty());
        const auto value_now = window.getLocalArea(&length, length.label_row_value());
        CHECK_FALSE(in_window(free.tag()).intersects(value_now));
        CHECK(in_window(free.tag()).getRight() == value_now.getX() - pun::ui::knob_tag_value_gap);
        CHECK(in_window(free.tag()).getY() == bounds(ShapeCtl::tape_length).getY());
    }

    // The gap between TIME and ROOT is the pitch group's: Play, Time, Speed,
    // Fine (issue #444: Sound in A/B, VARI in FM).
    {
        const auto readout = bounds(ShapeCtl::time_readout);
        const auto down = bounds(ShapeCtl::root_down);
        REQUIRE(down.getX() > readout.getRight());
        tap_at({(readout.getRight() + down.getX()) / 2, down.getCentreY()});
    }
    REQUIRE(panels.focus_model().id() == "shape_pitch");
    CHECK(panels.tag_of("shape_sound") == 0);
    CHECK(panels.tag_of("shape_play") == 1);
    CHECK(panels.tag_of("shape_time_mode") == 2);
    CHECK(panels.tag_of("shape_time") == 3);
    CHECK(panels.tag_of("shape_root_fine") == 4);
    CHECK(panels.tag_of("shape_vari") == 0);
    CHECK(controls.target() == SoundSlot::a);
    // Time: SPEED to BARS and back.
    turn(2, 8);
    CHECK(zone().shape.mode == pun::engine::TimeMode::bars);
    turn(2, -8);
    CHECK(zone().shape.mode == pun::engine::TimeMode::speed);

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
    turn(2, -30); // knob 2: E moves in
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
    turn(3, 10);
    CHECK(zone(1).fm.amount > 0.0);
    CHECK(zone(0).fm.amount == Approx(t1_amount));

    // Its pitch group: Wave, Oct and Cents (no wave panel: one cycle drawn);
    // its loop group FREE (issue #444: Sound in A/B, VARI in FM, no DIRECTION).
    tap(ShapeCtl::a_oct);
    REQUIRE(panels.focus_model().id() == "shape_pitch");
    CHECK(panels.tag_of("shape_osc_wave") == 1);
    CHECK(panels.tag_of("shape_a_oct") == 2);
    CHECK(panels.tag_of("shape_a_cents") == 3);
    const auto cents0 = zone(1).osc.cents;
    turn(3, -20); // down: knob 3 has turned up a lot already
    CHECK(zone(1).osc.cents < cents0);
    const auto wave = zone(1).osc.wave;
    turn(1, 8);
    CHECK(zone(1).osc.wave != wave);
    CHECK(pun::ui::osc_wave_index(zone(1).osc.wave) == pun::ui::osc_wave_index(wave) + 1);
    {
        const auto all = panels.panels();
        CHECK(pun::ui::panel_by_id(all, "shape_wave_a") == nullptr);
        const auto* loop = pun::ui::panel_by_id(all, "shape_loop");
        REQUIRE(loop != nullptr);
        CHECK(loop->controls == std::vector<std::string>{"shape_osc_free"});
    }

    // Track 3 (a keymap): no pitch group (TIME and ROOT hidden; issue #444:
    // Sound in A/B, VARI in FM).
    REQUIRE(model.select_track(2));
    frame();
    frame();
    {
        const auto all = panels.panels();
        const auto* pitch = pun::ui::panel_by_id(all, "shape_pitch");
        CHECK((pitch == nullptr || pitch->controls.empty()));
        const auto* fm = pun::ui::panel_by_id(all, "shape_fm");
        REQUIRE(fm != nullptr);
        CHECK(fm->controls.back() == "shape_vari");
    }
    // Its envelope, filter and FM are groups.
    tap(ShapeCtl::cutoff);
    REQUIRE(panels.focus_model().id() == "shape_filter");
    const auto km_filter = zone(2).filter;
    turn(3, 7);
    CHECK(zone(2).filter.resonance > km_filter.resonance);

    // MIDI learn's pause is the controller's (panel_knobs_ui_test); a track
    // with no sound: SHAPE has no panels, the focus goes.
    REQUIRE(model.select_track(5));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());

    window.removeFromDesktop();
}
