// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CUE on a second output device through the real MASTER (issue #104, ADR
// 0128): a 2-output main device and fake "Headphones" beside it (fake
// drivers only; no real DirectSound). The picker lists the device after
// NONE, a tap opens it through the device adapter and saves it with the
// device settings; CUE OUT shows it; unplugged: CUE OUT · LOST, the problem
// once for the message slot, cued tracks on MAIN; plugged in again: open;
// NONE closes it; the saved choice opens again on the next start.

#include "CueOutputs.h"
#include "MasterTab.h"

#include "support/desktop_window.hpp"
#include "support/fake_audio_device.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::MasterPart;
using pun::app::MasterTabComponent;
using pun::platform::AudioDeviceAdapter;
using pun::test::FakeDeviceType;
using pun::ui::MasterCtl;
using Mode = pun::ui::MasterUi::Mode;

namespace {

// WASAPI shared with "Speakers" (2 outputs, the main device) and
// "Headphones"; no cue fallback types (DirectSound stays untouched).
AudioDeviceAdapter::Options fake_drivers(FakeDeviceType*& type)
{
    AudioDeviceAdapter::Options o;
    o.device_types = [&type](juce::OwnedArray<juce::AudioIODeviceType>& list) {
        type = new FakeDeviceType(pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"});
        list.add(type);
    };
    o.cue_device_types = [](juce::OwnedArray<juce::AudioIODeviceType>&) {};
    return o;
}

} // namespace

TEST_CASE("master cue device ui: the picker opens another output device, a lost one shows and is reported once",
          "[ui][master][cue][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    FakeDeviceType* type = nullptr;
    AudioDeviceAdapter adapter(engine, fake_drivers(type));
    REQUIRE(adapter.open() == "");
    REQUIRE(type != nullptr);
    REQUIRE(adapter.status().device_outputs == 2);

    juce::Component window;
    MasterTabComponent tab(model);
    // 220 px tall, as master_tab_ui_test (a covered point gets no mouse events).
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    // As the app wires it (Main.cpp).
    juce::String pick_error;
    int picks = 0;
    tab.on_pick_cue = [&](const pun::ui::OutputChoice& choice) {
        ++picks;
        pick_error = pun::app::pick_cue(adapter, choice);
        model.report_outputs(pun::app::cue_outputs_view(adapter));
    };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    pun::ui::CueProblemWatch watch;
    std::vector<std::string> posted;
    double now = 0.0;
    const auto frame = [&] { // the app's poll, then a frame
        now += 20.0;
        model.report_outputs(pun::app::cue_outputs_view(adapter));
        if (const auto text = watch.update(pun::app::cue_problem_text(adapter.status())); !text.empty()) {
            posted.push_back(text);
        }
        tab.tick(model.update(now), now);
    };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };

    // A 2-output device, but another output device: CUE is available.
    const auto& outs = model.state().outputs;
    REQUIRE(outs.cue_devices == std::vector<std::string>{"HEADPHONES 1/2"});
    CHECK_FALSE(tab.knob(MasterCtl::cue_mix).unavailable());
    CHECK(pun::ui::cue_output_text(outs) == "NONE");

    // The picker: NONE, HEADPHONES 1/2.
    tap(tab.part(MasterPart::Kind::cue_out));
    REQUIRE(tab.tab_ui().mode() == Mode::pick_cue);
    REQUIRE(pun::ui::cue_output_choices(outs).size() == 2);
    tap(tab.part(MasterPart::Kind::pick, 1));
    CHECK(picks == 1);
    CHECK(pick_error.isEmpty());
    CHECK(tab.tab_ui().mode() == Mode::controls);
    auto s = adapter.status();
    CHECK(s.cue_device_name == "Headphones");
    CHECK(s.cue_device_open);
    CHECK(s.cue_live);
    CHECK(adapter.cue_device() != nullptr);
    CHECK(outs.cue_device == "HEADPHONES 1/2");
    CHECK(outs.cue_device_open);
    CHECK(pun::ui::cue_output_text(outs) == "HEADPHONES 1/2");
    CHECK(pun::ui::cue_out_title(outs, true) == "CUE OUT");
    // Saved with the device settings (the setup becomes the player's).
    auto saved = adapter.state();
    REQUIRE(saved != nullptr);
    CHECK(saved->getStringAttribute("cueDeviceName") == "Headphones");
    CHECK(posted.empty());

    // A cued track: on the second device, not on MAIN.
    REQUIRE(model.set_track_cue(0, true));
    CHECK(engine.cue_output() != pun::engine::Engine::cue_output_none);

    // Unplugged: LOST, the problem once, the cue back on MAIN; CUE OUT can
    // still be changed.
    type->remove_device("Headphones");
    frame();
    frame();
    s = adapter.status();
    CHECK_FALSE(s.cue_device_open);
    CHECK(engine.cue_output() == pun::engine::Engine::cue_output_none);
    REQUIRE(posted.size() == 1);
    CHECK(posted[0] == "CUE DEVICE LOST: HEADPHONES. CUED TRACKS ARE ON MAIN.");
    CHECK(outs.cue_devices.empty());
    CHECK(outs.cue_device == "HEADPHONES 1/2");
    CHECK(pun::ui::cue_out_title(outs, false) == "CUE OUT \xc2\xb7 LOST");
    CHECK_FALSE(tab.knob(MasterCtl::cue_mix).unavailable());

    // Plugged in again: open, the message not repeated.
    type->add_device("Headphones");
    frame();
    CHECK(adapter.status().cue_device_open);
    CHECK(outs.cue_device_open);
    CHECK(pun::ui::cue_out_title(outs, true) == "CUE OUT");
    CHECK(posted.size() == 1);

    // NONE closes it; with nothing chosen and nothing else, NEEDS 4 OUTS.
    tap(tab.part(MasterPart::Kind::cue_out));
    REQUIRE(tab.tab_ui().mode() == Mode::pick_cue);
    tap(tab.part(MasterPart::Kind::pick, 0));
    CHECK(adapter.status().cue_device_name.isEmpty());
    CHECK(adapter.cue_device() == nullptr);
    CHECK(pun::ui::cue_output_text(outs) == "NONE");
    type->remove_device("Headphones");
    frame();
    CHECK(tab.knob(MasterCtl::cue_mix).unavailable());
    CHECK(tab.knob(MasterCtl::cue_mix).reason() == "NEEDS 4 OUTS");
    tap(tab.part(MasterPart::Kind::cue_out));
    CHECK(tab.tab_ui().mode() == Mode::controls);
    CHECK(posted.size() == 1);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();

    // The next start: the saved choice opens again.
    adapter.close();
    FakeDeviceType* type2 = nullptr;
    pun::engine::Engine engine2;
    AudioDeviceAdapter again(engine2, fake_drivers(type2));
    REQUIRE(again.open(saved.get()) == "");
    const auto restored = pun::app::cue_outputs_view(again);
    CHECK(restored.cue_device == "HEADPHONES 1/2");
    CHECK(restored.cue_device_open);
}
