// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// --demo-settings and --demo-recover (issue #388): the made-up devices, MIDI
// inputs and recovery offer, and SETTINGS drawn on them (the real
// SettingsComponent on its own engine and adapter with made-up drivers):
// only the demo's names are listed, its device open at 48 kHz / 128 frames,
// CUE OUT on outputs 3/4, the demo's MIDI inputs instead of the system's.

#include "SettingsWindow.h"

#include <pun/ui/demo_device.hpp>
#include <pun/ui/demo_settings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>
#include <vector>

namespace u = pun::ui;

TEST_CASE("demo settings: the made-up devices, MIDI inputs and recovery offer", "[ui][demo-settings]")
{
    CHECK(u::demo_settings::output_devices[0] == u::demo_device::name);
    CHECK(u::demo_settings::input_devices[0] == u::demo_device::name);
    CHECK(u::demo_settings::outputs_of(u::demo_device::name) == 4);
    CHECK(u::demo_settings::outputs_of("Speakers") == 2);
    bool rate = false;
    for (const double r : u::demo_settings::sample_rates) {
        rate = rate || r == u::demo_device::sample_rate;
    }
    CHECK(rate);
    bool buffer = false;
    for (const int b : u::demo_settings::buffer_sizes) {
        buffer = buffer || b == u::demo_device::buffer_size;
    }
    CHECK(buffer);
    CHECK(u::demo_settings::midi_inputs.size() == 3);
    CHECK(u::demo_settings::recover_offer() == "RECOVER LATE SET (23:41)");
}

namespace {

void combo_boxes(juce::Component& c, std::vector<juce::ComboBox*>& out)
{
    if (auto* box = dynamic_cast<juce::ComboBox*>(&c)) {
        out.push_back(box);
    }
    for (auto* child : c.getChildren()) {
        combo_boxes(*child, out);
    }
}

} // namespace

TEST_CASE("demo settings ui: SETTINGS on made-up drivers lists only the demo's devices and MIDI inputs",
          "[ui][demo-settings][settings]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::app::DemoSettingsPicture picture("pun.ktu.red/3");

    const auto status = picture.adapter().status();
    REQUIRE(status.open);
    CHECK(status.type_name == "Windows Audio");
    CHECK(status.output_device == "Audio Interface");
    CHECK(status.sample_rate == u::demo_device::sample_rate);
    CHECK(status.buffer_size == u::demo_device::buffer_size);
    CHECK(status.device_outputs == 4);
    CHECK(status.cue_pair == u::demo_settings::cue_pair);

    auto& settings = picture.content();
    std::vector<std::string> cue;
    for (const auto& c : settings.cue_choices()) {
        cue.push_back(c.name);
    }
    CHECK(cue == std::vector<std::string>{"NONE", "OUT 3/4", "SPEAKERS 1/2", "HEADPHONES 1/2"});
    CHECK(settings.cue_box().getText() == "OUT 3/4");

    // The MIDI inputs are the demo's, in the selector's place.
    REQUIRE(settings.demo_midi_list() != nullptr);
    CHECK(settings.demo_midi_list()->getListBoxModel()->getNumRows() == 3);
    picture.setSize(picture.getWidth(), picture.getHeight()); // laid out
    CHECK(settings.demo_midi_list()->getHeight() > 0);

    // CUE OUT sits right under the panel's last row, the MIDI inputs (issue
    // #391), and SETTINGS ends below it: no empty room between them.
    CHECK(settings.panel_bottom() == settings.demo_midi_list()->getBottom());
    CHECK(settings.cue_label().getY() >= settings.panel_bottom());
    CHECK(settings.cue_label().getY() - settings.panel_bottom() <= 16);
    CHECK(settings.cue_box().getY() > settings.panel_bottom());
    CHECK(settings.getHeight() - settings.cue_label().getBottom() <= 16);
    CHECK(picture.getHeight() == settings.getHeight() + 34);
    // Taller or shorter, the content keeps its own height (a parent's size
    // doesn't stretch it), CUE OUT still right under the panel.
    const int height = settings.getHeight();
    settings.setSize(settings.getWidth(), height + 300);
    CHECK(settings.getHeight() == height);
    CHECK(settings.cue_label().getY() - settings.panel_bottom() <= 16);

    // Every device box lists the demo's devices only.
    std::set<std::string> devices{"<< none >>"};
    for (const auto d : u::demo_settings::output_devices) {
        devices.emplace(d);
    }
    for (const auto d : u::demo_settings::input_devices) {
        devices.emplace(d);
    }
    std::vector<juce::ComboBox*> boxes;
    combo_boxes(picture, boxes);
    int device_boxes = 0;
    for (auto* box : boxes) {
        bool lists_demo = false;
        for (int i = 0; i < box->getNumItems(); ++i) {
            lists_demo = lists_demo || box->getItemText(i) == "Audio Interface";
        }
        if (!lists_demo) {
            continue;
        }
        ++device_boxes;
        for (int i = 0; i < box->getNumItems(); ++i) {
            CHECK(devices.contains(box->getItemText(i).toStdString()));
        }
    }
    CHECK(device_boxes == 2); // output and input
}
