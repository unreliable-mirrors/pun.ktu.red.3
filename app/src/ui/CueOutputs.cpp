// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "CueOutputs.h"

#include <algorithm>

namespace pun::app {

using platform::CueChoice;

ui::OutputsView cue_outputs_view(platform::AudioDeviceAdapter& adapter)
{
    const auto status = adapter.status();
    ui::OutputsView o{status.open ? status.device_outputs : -1, status.cue_pair};
    if (status.cue_devices > 0) {
        for (const auto& c : adapter.cue_choices()) {
            if (c.kind == CueChoice::Kind::device) {
                o.cue_devices.push_back(c.label.toUpperCase().toStdString());
            }
        }
    }
    if (status.cue_device_name.isNotEmpty()) {
        o.cue_device = adapter.cue_choice().label.toUpperCase().toStdString();
        o.cue_device_open = status.cue_device_open;
    }
    return o;
}

juce::String pick_cue(platform::AudioDeviceAdapter& adapter, const ui::OutputChoice& choice)
{
    if (!choice.is_device()) {
        CueChoice c;
        c.kind = choice.pair > 0 ? CueChoice::Kind::pair : CueChoice::Kind::none;
        c.pair = std::max(choice.pair, 0);
        return adapter.choose_cue(c);
    }
    const auto name = juce::String(juce::CharPointer_UTF8(choice.name.c_str()));
    for (const auto& c : adapter.cue_choices()) {
        if (c.kind == CueChoice::Kind::device && c.label.toUpperCase() == name) {
            return adapter.choose_cue(c);
        }
    }
    return "CUE device not found: " + name + ". Cued tracks are on MAIN.";
}

std::string cue_problem_text(const platform::DeviceStatus& status)
{
    return status.cue_problem.toUpperCase().toStdString();
}

} // namespace pun::app
