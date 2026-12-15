// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETTINGS' CUE OUT (issue #287, ADR 0128, 0132): the same choices as
// MASTER's picker, through the real SettingsComponent and device adapter on
// fake drivers (no real device). A 2-output main device and fake
// "Headphones" beside it: the box lists NONE and the device; a pick opens it
// through the app's pick (saved with the device settings); a choice made in
// MASTER shows at the next refresh; unplugged, the problem shows in the
// note; NEEDS 4 OUTS only with neither a pair nor another device. A 4-output
// main device: the pairs before the other devices.

#include "CueOutputs.h"
#include "SettingsWindow.h"

#include "support/desktop_window.hpp"
#include "support/fake_audio_device.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/ui/master_tab.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using pun::app::SettingsComponent;
using pun::platform::AudioDeviceAdapter;
using pun::test::FakeDeviceType;

namespace {

// WASAPI shared with "Speakers" (the main device, `outputs` outputs) and
// "Headphones"; no cue fallback types (DirectSound stays untouched).
AudioDeviceAdapter::Options fake_drivers(FakeDeviceType*& type, int outputs = 2)
{
    AudioDeviceAdapter::Options o;
    o.device_types = [&type, outputs](juce::OwnedArray<juce::AudioIODeviceType>& list) {
        type = new FakeDeviceType(pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"});
        pun::test::FakeDeviceOptions speakers;
        speakers.outputs = outputs;
        type->set_device_options("Speakers", speakers);
        list.add(type);
    };
    o.cue_device_types = [](juce::OwnedArray<juce::AudioIODeviceType>&) {};
    return o;
}

std::vector<std::string> names(const SettingsComponent& settings)
{
    std::vector<std::string> out;
    for (const auto& c : settings.cue_choices()) {
        out.push_back(c.name);
    }
    return out;
}

// What the box shows: the selected item, else its nothing-selected text.
std::string shown(SettingsComponent& settings)
{
    auto& box = settings.cue_box();
    return (box.getSelectedId() != 0 ? box.getText() : box.getTextWhenNothingSelected()).toStdString();
}

} // namespace

TEST_CASE("settings cue ui: CUE OUT lists the other output devices, picks through the app and shows the problem",
          "[ui][settings][cue][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    FakeDeviceType* type = nullptr;
    AudioDeviceAdapter adapter(engine, fake_drivers(type));
    REQUIRE(adapter.open() == "");
    REQUIRE(type != nullptr);
    REQUIRE(adapter.status().device_outputs == 2);

    SettingsComponent settings(adapter);
    // CUE OUT right under the selector's last row, the content ending below
    // it (issue #391).
    CHECK(settings.cue_label().getY() >= settings.panel_bottom());
    CHECK(settings.cue_label().getY() - settings.panel_bottom() <= 16);
    CHECK(settings.getHeight() - settings.cue_label().getBottom() <= 16);
    // As the app wires it (Main.cpp: MASTER's pick, then the settings saved).
    int picks = 0;
    std::unique_ptr<juce::XmlElement> saved;
    settings.on_pick_cue = [&](const pun::ui::OutputChoice& choice) {
        ++picks;
        const auto error = pun::app::pick_cue(adapter, choice);
        saved = adapter.state();
        return error;
    };
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    settings.setTopLeftPosition(area.getTopLeft());
    pun::test::show_on_desktop(settings);
    auto& box = settings.cue_box();

    // A 2-output device, but another output device: NONE and the device.
    CHECK(names(settings) == std::vector<std::string>{"NONE", "HEADPHONES 1/2"});
    CHECK(box.getNumItems() == 2);
    CHECK(box.isEnabled());
    CHECK(shown(settings) == "NONE");
    CHECK(settings.cue_note().getText().isEmpty());

    // A pick (the box's menu sends its change at once): the device opens,
    // through the app's pick, and is saved.
    box.setSelectedId(2, juce::sendNotificationSync);
    CHECK(picks == 1);
    auto s = adapter.status();
    CHECK(s.cue_device_name == "Headphones");
    CHECK(s.cue_device_open);
    CHECK(adapter.cue_device() != nullptr);
    REQUIRE(saved != nullptr);
    CHECK(saved->getStringAttribute("cueDeviceName") == "Headphones");
    CHECK(shown(settings) == "HEADPHONES 1/2");
    CHECK(settings.cue_note().getText().isEmpty());

    // A choice made in MASTER (the adapter's): shown at the next refresh.
    REQUIRE(pun::app::pick_cue(adapter, pun::ui::cue_output_choices(pun::app::cue_outputs_view(adapter))[0]).isEmpty());
    settings.refresh_cue();
    CHECK(shown(settings) == "NONE");
    REQUIRE(pun::app::pick_cue(adapter, pun::ui::cue_output_choices(pun::app::cue_outputs_view(adapter))[1]).isEmpty());
    settings.refresh_cue();
    CHECK(box.getSelectedId() == 2);
    CHECK(shown(settings) == "HEADPHONES 1/2");

    // Unplugged: the problem in the note; the chosen device still shown and
    // CUE OUT can still be changed.
    type->remove_device("Headphones");
    settings.refresh_cue();
    CHECK_FALSE(adapter.status().cue_device_open);
    CHECK(settings.cue_note().getText() == "CUE DEVICE LOST: HEADPHONES. CUED TRACKS ARE ON MAIN.");
    CHECK(names(settings) == std::vector<std::string>{"NONE"});
    CHECK(box.getSelectedId() == 0);
    CHECK(shown(settings) == "HEADPHONES 1/2");
    CHECK(box.isEnabled());

    // Plugged in again: open, the note clear.
    type->add_device("Headphones");
    settings.refresh_cue();
    CHECK(adapter.status().cue_device_open);
    CHECK(settings.cue_note().getText().isEmpty());
    CHECK(box.getSelectedId() == 2);

    // A device that does not open: the adapter's problem in the note.
    box.setSelectedId(1, juce::sendNotificationSync);
    CHECK(picks == 2);
    type->fail_to_open("Headphones");
    box.setSelectedId(2, juce::sendNotificationSync);
    CHECK(picks == 3);
    s = adapter.status();
    CHECK_FALSE(s.cue_device_open);
    REQUIRE(s.cue_problem.isNotEmpty());
    CHECK(settings.cue_note().getText() == s.cue_problem.toUpperCase());
    CHECK(settings.cue_note().getText().contains("DID NOT OPEN"));
    type->open_again("Headphones");

    // NONE, and nothing else to cue on: NEEDS 4 OUTS, nothing to pick.
    box.setSelectedId(1, juce::sendNotificationSync);
    CHECK(adapter.status().cue_device_name.isEmpty());
    CHECK(settings.cue_note().getText().isEmpty());
    type->remove_device("Headphones");
    settings.refresh_cue();
    CHECK(box.getNumItems() == 0);
    CHECK_FALSE(box.isEnabled());
    CHECK(shown(settings) == "NEEDS 4 OUTS");
    CHECK(picks == 4);

    settings.removeFromDesktop();
}

TEST_CASE("settings cue ui: a 4-output device lists its pairs before the other devices", "[ui][settings][cue][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    FakeDeviceType* type = nullptr;
    AudioDeviceAdapter adapter(engine, fake_drivers(type, 6));
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.status().device_outputs == 6);

    SettingsComponent settings(adapter); // unwired: pick_cue alone
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    settings.setTopLeftPosition(area.getTopLeft());
    pun::test::show_on_desktop(settings);
    auto& box = settings.cue_box();

    CHECK(names(settings) == std::vector<std::string>{"NONE", "OUT 3/4", "OUT 5/6", "HEADPHONES 1/2"});
    box.setSelectedId(3, juce::sendNotificationSync);
    CHECK(adapter.cue_pair() == 2);
    CHECK(adapter.status().cue_device_name.isEmpty());
    CHECK(shown(settings) == "OUT 5/6");

    // The device replaces the pair.
    box.setSelectedId(4, juce::sendNotificationSync);
    CHECK(adapter.cue_pair() == 0);
    CHECK(adapter.status().cue_device_name == "Headphones");
    CHECK(shown(settings) == "HEADPHONES 1/2");

    // With the device gone the pairs stay: CUE OUT is still available.
    box.setSelectedId(1, juce::sendNotificationSync);
    type->remove_device("Headphones");
    settings.refresh_cue();
    CHECK(names(settings) == std::vector<std::string>{"NONE", "OUT 3/4", "OUT 5/6"});
    CHECK(box.isEnabled());

    settings.removeFromDesktop();
}
