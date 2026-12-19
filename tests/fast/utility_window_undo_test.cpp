// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The utility window (--utility) and the set's UNDO (issue #465): its set
// edits go through the view model's step functions or are steps of their
// own (SHAPE's fields, + ADD LAST, the step grid, a RECENT CLIPS load);
// the test sound and test clip it makes as it opens, MUTE and REC's arming
// are not steps. Every control that edits the set is driven here with the
// guard on (the history opened) and none is a violation; the steps undo and
// redo. The step grid has no UNDO / REDO of its own any more (they called
// the engine's clip history, which #466 removes).

#include "support/fake_audio_device.hpp"
#include "support/test_samples.hpp"

#include "DeviceSetupComponent.h"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::SetHistory;

namespace pun::app {

// The window's controls, as a press, a turn or a typed value sends them
// (the callbacks JUCE runs; no mouse needed).
struct UtilityWindowProbe {
    static void click(juce::Button& b, bool toggle = false)
    {
        if (toggle) {
            b.setToggleState(!b.getToggleState(), juce::dontSendNotification);
        }
        REQUIRE(b.onClick);
        b.onClick();
    }
    static void turn(juce::Slider& s, double value) { s.setValue(value, juce::sendNotificationSync); }
    static void pick(juce::ComboBox& c, int id) { c.setSelectedId(id, juce::sendNotificationSync); }
    static void type(juce::TextEditor& t, const juce::String& text)
    {
        t.setText(text, false);
        REQUIRE(t.onReturnKey);
        t.onReturnKey();
    }

    // One named action: what it does to the set's UNDO.
    struct Action {
        std::string name;
        std::function<void(DeviceSetupComponent&)> run;
        bool step = true; // false: not a step (or no change)
    };

    static std::vector<Action> actions()
    {
        using W = DeviceSetupComponent;
        return {
            // Track channel (the view model's step functions).
            {"level", [](W& w) { turn(w.level_, -6.0); }},
            {"pan", [](W& w) { turn(w.pan_, 0.5); }},
            {"mute", [](W& w) { click(w.mute_, true); }, false}, // played live (ADR 0477 item 6)
            {"mute off", [](W& w) { click(w.mute_, true); }, false},
            // TRACK FX.
            {"add filter", [](W& w) { w.add_track_fx(0, 0, e::EffectType::filter); }},
            {"filter cutoff", [](W& w) { turn(w.filt_cutoff_, 800.0); }},
            {"filter mix", [](W& w) { turn(w.filt_mix_, 50.0); }},
            {"fx slot off", [](W& w) { click(w.fx_slots_[0]); }},
            {"fx bypass", [](W& w) { click(w.fx_bypass_, true); }},
            // MIDI FX.
            {"add arp", [](W& w) { w.add_midi_fx(0, e::MidiFxType::arp); }},
            {"arp mode", [](W& w) { pick(w.arp_mode_, 2); }},
            {"midi fx slot off", [](W& w) { click(w.midi_fx_slots_[0]); }},
            {"midi fx bypass", [](W& w) { click(w.midi_fx_bypass_, true); }},
            // COMP.
            {"comp on", [](W& w) { click(w.comp_on_, true); }},
            {"comp auto", [](W& w) { click(w.comp_auto_, true); }},
            {"comp threshold", [](W& w) { turn(w.comp_params_[0], -24.0); }},
            // MASTER.
            {"master comp on", [](W& w) { click(w.mcomp_on_, true); }},
            {"master comp auto", [](W& w) { click(w.mcomp_auto_, true); }},
            {"master comp param", [](W& w) { turn(w.mcomp_params_[0], -30.0); }},
            {"limit off", [](W& w) { click(w.limit_on_, true); }},
            {"limit true peak", [](W& w) { click(w.limit_tp_, true); }},
            {"limit param", [](W& w) { turn(w.limit_params_[0], -2.0); }},
            {"master level", [](W& w) { turn(w.master_level_, -3.0); }},
            // CUE, CLICK: not the set's steps (as the frame's MASTER).
            {"cue mix", [](W& w) { turn(w.cue_mix_, 60.0); }, false},
            {"cue level", [](W& w) { turn(w.cue_level_, -6.0); }, false},
            {"track cue", [](W& w) { click(w.cue_, true); }, false},
            {"click", [](W& w) { click(w.click_, true); }, false},
            {"click level", [](W& w) { turn(w.click_level_, -12.0); }, false},
            {"click route", [](W& w) { pick(w.click_route_, 2); }, false},
            {"count in", [](W& w) { pick(w.count_in_, 2); }, false},
            // Transport.
            {"tempo", [](W& w) { type(w.tempo_, "100"); }},
            {"launch quantize", [](W& w) { pick(w.launch_quantize_, static_cast<int>(e::LaunchQuantize::beat)); }},
            {"add last bars", [](W& w) { pick(w.add_last_bars_, 4); }},
            {"play", [](W& w) { click(w.transport_play_); }, false},
            {"stop", [](W& w) { click(w.transport_stop_); }, false},
            {"panic", [](W& w) { click(w.panic_); }, false},
            {"panic hold", [](W& w) { click(w.panic_hold_); }, false},
            // The track's sound: root, SHAPE, loop, tape, amp, filter, A/B.
            {"root up", [](W& w) { click(w.root_up_); }},
            {"root fine", [](W& w) { type(w.fine_, "25"); }},
            {"set root armed", [](W& w) { click(w.set_root_); }, false},
            {"set root disarmed", [](W& w) { click(w.set_root_); }, false},
            {"shape start", [](W& w) { type(w.start_, "100"); }},
            {"direction", [](W& w) { click(w.direction_); }},
            {"loop on", [](W& w) { click(w.loop_, true); }},
            {"crossfade", [](W& w) { type(w.crossfade_, "20"); }},
            {"tape on", [](W& w) { click(w.tape_, true); }},
            {"amp attack", [](W& w) { type(w.amp_attack_, "30"); }},
            {"filter type", [](W& w) { click(w.filter_type_); }},
            {"filter cutoff field", [](W& w) { type(w.filter_cutoff_, "900"); }},
            {"balance", [](W& w) { type(w.balance_, "0.25"); }},
            // Takes and REC: STOP arms (a command), REC's arming is played
            // live (its pass is a step when it lands).
            {"take length", [](W& w) { pick(w.take_length_, 2); }, false},
            {"stop", [](W& w) { click(w.stop_); }, false},
            {"rec", [](W& w) { click(w.rec_); }, false},
            {"add last (nothing played)", [](W& w) { click(w.add_last_); }, false},
            // Clips: the test clip launched; the step grid's edits.
            {"launch test clip", [](W& w) { click(w.clip_play_); }, false},
            {"x2", [](W& w) { click(w.step_grid_.double_); }},
            {"transpose", [](W& w) { click(w.step_grid_.trans_up_); }},
            {"shift", [](W& w) { click(w.step_grid_.shift_right_); }},
            {"link", [](W& w) { click(w.step_grid_.link_); }},
            {"clear armed", [](W& w) { click(w.step_grid_.clear_); }, false},
            {"clear", [](W& w) { click(w.step_grid_.clear_); }},
            {"stop clip", [](W& w) { click(w.clip_stop_); }, false},
            // Another track: its channel.
            {"select track 2", [](W& w) { pick(w.track_, 2); }, false},
            {"level track 2", [](W& w) { turn(w.level_, -12.0); }},
        };
    }

    static void show_test_clip(DeviceSetupComponent& w) { w.step_grid_.show(w.test_clip_, 0); }
    static e::ClipId test_clip(const DeviceSetupComponent& w) { return w.test_clip_; }
};

} // namespace pun::app

namespace {

e::EngineConfig config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

pun::platform::AudioDeviceAdapter::Options fake_drivers()
{
    pun::platform::AudioDeviceAdapter::Options o;
    o.device_types = [](juce::OwnedArray<juce::AudioIODeviceType>& list) {
        list.add(new pun::test::FakeDeviceType(pun::platform::wasapi_shared_type_name, {"Speakers"}));
    };
    o.cue_device_types = [](juce::OwnedArray<juce::AudioIODeviceType>&) {};
    return o;
}

} // namespace

TEST_CASE("utility window undo: every set edit is a step or not one on purpose, never a violation (issue 465)",
          "[ui][undo][utility]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine(config());
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    double clock = 1000.0;
    std::vector<SetHistory::Violation> violations;
    SetHistory& h = model.history();
    h.set_clock([&] { return clock; });
    h.set_pointer_probe([] { return false; });
    h.set_violation_handler([&](const SetHistory::Violation& v) { violations.push_back(v); });
    h.opened(); // the guard on, as for the set the app starts with

    pun::platform::AudioDeviceAdapter adapter(engine, fake_drivers());
    pun::platform::InputManager inputs([&](const e::Command& c) { return engine.push_command(c); });
    const auto render = [&] {
        std::vector<float> left(512), right(512);
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, 512);
        clock += 20.0;
        (void)model.update(clock);
        h.tick();
    };

    // Opening the window makes the test sound and the test clip: not steps.
    pun::app::DeviceSetupComponent window(engine, model, adapter, inputs);
    window.setSize(1180, 1498);
    render();
    CHECK(violations.empty());
    CHECK(h.size() == 0);
    pun::app::UtilityWindowProbe::show_test_clip(window);

    std::size_t steps = 0;
    for (const auto& action : pun::app::UtilityWindowProbe::actions()) {
        INFO(action.name);
        clock += 1000.0; // no run of the edit before: each its own step
        const std::size_t before = h.size();
        const std::uint64_t top_before = h.top() != nullptr ? h.top()->id : 0;
        action.run(window);
        h.observe();
        render();
        CHECK(violations.empty());
        const bool made = h.size() > before || (h.top() != nullptr && h.top()->id != top_before);
        CHECK(made == action.step);
        if (made) {
            ++steps;
            const std::string label(h.undo_label());
            CHECK(!label.empty());
            CHECK(label == juce::String(label).toUpperCase().toStdString());
        }
    }
    CHECK(steps >= 40);

    // Every step undoes and redoes with no violation.
    const std::size_t made = h.size();
    for (std::size_t i = 0; i < made; ++i) {
        INFO("undo " << i << " " << h.undo_label());
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        render();
    }
    CHECK(violations.empty());
    for (std::size_t i = 0; i < made; ++i) {
        INFO("redo " << i << " " << h.redo_label());
        REQUIRE(h.redo() == SetHistory::Outcome::done);
        render();
    }
    CHECK(violations.empty());
}

TEST_CASE("utility window undo: the step grid's edits are steps of the set, undone with it (issue 465)",
          "[ui][undo][utility]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine(config());
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    double clock = 1000.0;
    std::vector<SetHistory::Violation> violations;
    SetHistory& h = model.history();
    h.set_clock([&] { return clock; });
    h.set_violation_handler([&](const SetHistory::Violation& v) { violations.push_back(v); });
    h.opened();
    pun::platform::AudioDeviceAdapter adapter(engine, fake_drivers());
    pun::platform::InputManager inputs([&](const e::Command& c) { return engine.push_command(c); });

    pun::app::DeviceSetupComponent window(engine, model, adapter, inputs);
    window.setSize(1180, 1498);
    pun::app::UtilityWindowProbe::show_test_clip(window);
    h.observe();
    REQUIRE(h.size() == 0);

    // The test clip, before and after x2.
    const e::ClipId id = pun::app::UtilityWindowProbe::test_clip(window);
    const auto contents = [&] { return engine.clip_store().get(id)->contents(); };
    const e::ClipContents before = contents();
    for (const auto& action : pun::app::UtilityWindowProbe::actions()) {
        if (action.name == "x2") {
            action.run(window);
        }
    }
    h.observe();
    REQUIRE(h.size() == 1);
    CHECK(std::string(h.undo_label()) == "X2 TEST CLIP");
    const e::ClipContents after = contents();
    CHECK(after.beats == 2 * before.beats);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(contents() == before);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(contents() == after);
    CHECK(violations.empty());
}
