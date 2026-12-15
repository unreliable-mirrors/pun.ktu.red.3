// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/input_mapping.hpp>

#include <algorithm>
#include <charconv>
#include <vector>

namespace pun::engine {

Action play_note_action(int note, int velocity, bool follows_octave)
{
    Action a;
    a.type = ActionType::play_note;
    a.note = note;
    a.velocity = velocity;
    a.follows_octave = follows_octave;
    return a;
}

Action octave_action(int delta)
{
    Action a;
    a.type = ActionType::octave_shift;
    a.octave_delta = delta;
    return a;
}

Action parameter_action(ParameterId parameter, bool add_control_number)
{
    Action a;
    a.type = ActionType::set_parameter;
    a.parameter = parameter;
    a.add_control_number = add_control_number;
    return a;
}

Action scene_action(int scene)
{
    Action a;
    a.type = ActionType::launch_scene;
    a.scene = scene;
    return a;
}

Action panic_action(bool hold, int presses)
{
    Action a;
    a.type = hold ? ActionType::panic_hold : ActionType::panic;
    a.presses = presses >= 2 ? 2 : 1;
    return a;
}

Action app_action(std::string name)
{
    Action a;
    a.type = ActionType::app;
    a.app = std::move(name);
    return a;
}

Action app_value_action(std::string name)
{
    Action a = app_action(std::move(name));
    a.app_value = true;
    return a;
}

std::string macro_knob_action(int k)
{
    return "mod_macro_k" + std::to_string(k);
}

Mapping default_mapping()
{
    Mapping m;
    m.name = "Default";
    int note = default_keyboard_base_note;
    for (char key : default_keyboard_keys) {
        m.bindings.push_back({std::string("key:") + key, play_note_action(note++, default_keyboard_velocity, true)});
    }
    m.bindings.push_back({"key:Up", octave_action(1)});
    m.bindings.push_back({"key:Down", octave_action(-1)});
    for (int scene = 1; scene <= scene_key_count; ++scene) {
        m.bindings.push_back({scene_key_control(scene), scene_action(scene)});
    }
    m.bindings.push_back({"key:Escape", panic_action(false, 2)}); // Esc Esc (issue #53)
    m.bindings.push_back({"midi:*:note:*", play_note_action(-1)});
    for (int k = 1; k <= macro_knob_count; ++k) { // issue #128: before the catch-all CC pattern
        m.bindings.push_back(
            {"midi:*:cc:" + std::to_string(macro_knob_first_cc + k - 1), app_value_action(macro_knob_action(k))});
    }
    m.bindings.push_back({"midi:*:cc:*",parameter_action(midi_cc_parameter_base, true)});
    m.bindings.push_back({"midi:*:pitch", parameter_action(midi_pitch_parameter)});
    m.bindings.push_back({"midi:*:pressure", parameter_action(midi_pressure_parameter)});
    return m;
}

std::string scene_key_control(int scene)
{
    return "key:Shift+" + std::to_string(scene);
}

Mapping upgrade_mapping(Mapping mapping)
{
    // The number keys before issue #375: key:1 .. key:9, key:0 -> scenes 1-10.
    const auto old_scene_key = [](const Binding& b) {
        if (b.action.type != ActionType::launch_scene || b.control.size() != 5 || !b.control.starts_with("key:")) {
            return false;
        }
        const char digit = b.control[4];
        return digit >= '0' && digit <= '9' && b.action.scene == (digit == '0' ? 10 : digit - '0');
    };
    const auto first = std::find_if(mapping.bindings.begin(), mapping.bindings.end(), old_scene_key);
    if (first == mapping.bindings.end()) {
        return mapping;
    }
    const auto at = first - mapping.bindings.begin();
    std::erase_if(mapping.bindings, old_scene_key);
    const auto has = [&](const std::string& control) {
        return std::any_of(mapping.bindings.begin(), mapping.bindings.end(),
                           [&](const Binding& b) { return b.control == control; });
    };
    std::vector<Binding> keys;
    for (int scene = 1; scene <= scene_key_count; ++scene) {
        if (!has(scene_key_control(scene))) {
            keys.push_back({scene_key_control(scene), scene_action(scene)});
        }
    }
    mapping.bindings.insert(mapping.bindings.begin() + at, keys.begin(), keys.end());
    return mapping;
}

bool control_matches(std::string_view pattern, std::string_view control) noexcept
{
    if (control.empty()) {
        return false;
    }
    for (;;) {
        const auto p_end = pattern.find(':');
        const auto c_end = control.find(':');
        const auto p = pattern.substr(0, p_end);
        const auto c = control.substr(0, c_end);
        if (p != "*" && p != c) {
            return false;
        }
        const bool p_last = p_end == std::string_view::npos;
        const bool c_last = c_end == std::string_view::npos;
        if (p_last || c_last) {
            return p_last && c_last;
        }
        pattern.remove_prefix(p_end + 1);
        control.remove_prefix(c_end + 1);
    }
}

std::optional<int> last_number(std::string_view control) noexcept
{
    const auto colon = control.rfind(':');
    const auto tail = colon == std::string_view::npos ? control : control.substr(colon + 1);
    int value = 0;
    const auto [end, error] = std::from_chars(tail.data(), tail.data() + tail.size(), value);
    if (error != std::errc{} || end != tail.data() + tail.size() || tail.empty()) {
        return std::nullopt;
    }
    return value;
}

std::optional<MidiCc> midi_cc_of(std::string_view control) noexcept
{
    // midi:ch<N>:cc:<M>
    if (!control.starts_with("midi:ch")) {
        return std::nullopt;
    }
    control.remove_prefix(7);
    const auto colon = control.find(':');
    if (colon == std::string_view::npos || control.substr(colon).substr(0, 4) != ":cc:") {
        return std::nullopt;
    }
    const auto number = [](std::string_view s) -> std::optional<int> {
        int v = 0;
        const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v);
        if (s.empty() || error != std::errc{} || end != s.data() + s.size()) {
            return std::nullopt;
        }
        return v;
    };
    const auto channel = number(control.substr(0, colon));
    const auto cc = number(control.substr(colon + 4));
    if (!channel || !cc || *cc < 0 || *cc > 127) {
        return std::nullopt;
    }
    return MidiCc{*channel, *cc};
}

InputMapper::InputMapper(Mapping mapping) : mapping_(std::move(mapping))
{
    index();
}

void InputMapper::set_mapping(Mapping mapping)
{
    mapping_ = std::move(mapping);
    index();
    octave_ = std::clamp(octave_, std::min(mapping_.octave_min, 0), std::max(mapping_.octave_max, 0));
}

void InputMapper::index()
{
    exact_.clear();
    patterns_.clear();
    for (std::size_t i = 0; i < mapping_.bindings.size(); ++i) {
        const std::string& control = mapping_.bindings[i].control;
        if (control.find('*') == std::string::npos) {
            exact_.try_emplace(control, i); // the first exact binding of an id wins
        } else {
            patterns_.push_back(i);
        }
    }
}

const Binding* InputMapper::find(std::string_view control) const
{
    if (control.empty()) {
        return nullptr;
    }
    if (const auto it = exact_.find(control); it != exact_.end()) {
        return &mapping_.bindings[it->second];
    }
    for (std::size_t i : patterns_) {
        if (control_matches(mapping_.bindings[i].control, control)) {
            return &mapping_.bindings[i];
        }
    }
    return nullptr;
}

void InputMapper::handle(const ControlEvent& event, std::vector<Command>& out)
{
    handle(event, out, nullptr);
}

void InputMapper::handle(const ControlEvent& event, std::vector<Command>& out, std::vector<AppAction>* app)
{
    // A release ends whatever its press started, whatever it is bound to now.
    if (event.type == ControlEventType::release) {
        release_note(event, out);
        app_edge(event, Action{}, false, app);
        return;
    }
    const Binding* binding = find(event.control.view());
    // A free knob (issue #131, ADR 0151): a CC no one learned.
    if (app != nullptr && event.type == ControlEventType::axis &&
        (binding == nullptr || (binding->action.type != ActionType::app && !exact_.contains(event.control.view())))) {
        if (const auto cc = midi_cc_of(event.control.view()); cc && is_free_knob_cc(cc->cc)) {
            AppAction knob{std::string(free_knob_action), true, event.time, event.value, true};
            knob.channel = cc->channel;
            knob.cc = cc->cc;
            app->push_back(std::move(knob));
        }
    }
    if (binding == nullptr) {
        return;
    }
    const Action& action = binding->action;
    switch (action.type) {
    case ActionType::app:
        if (action.app_value && event.type == ControlEventType::axis) {
            // A value action (issue #83): every move, with its value.
            if (app != nullptr) {
                AppAction moved{action.app, true, event.time, event.value, true};
                if (const auto cc = midi_cc_of(event.control.view())) { // issue #128: its CC, for a fallback
                    moved.channel = cc->channel;
                    moved.cc = cc->cc;
                }
                app->push_back(std::move(moved));
            }
        } else if (event.type == ControlEventType::press) {
            app_edge(event, action, true, app);
        } else if (event.type == ControlEventType::axis) {
            app_edge(event, action, event.value >= 0.5f, app);
        }
        break;
    case ActionType::play_note:
        if (event.type == ControlEventType::press) {
            press_note(event, action, out);
        }
        break;
    case ActionType::octave_shift:
        if (event.type == ControlEventType::press) {
            octave_ = std::clamp(octave_ + action.octave_delta, std::min(mapping_.octave_min, 0),
                                 std::max(mapping_.octave_max, 0));
        }
        break;
    case ActionType::set_parameter: {
        ParameterId parameter = action.parameter;
        if (action.add_control_number) {
            const auto number = last_number(event.control.view());
            if (!number || *number < 0) {
                return;
            }
            parameter += static_cast<ParameterId>(*number);
        }
        out.push_back(Command::make_set_parameter(parameter, event.value, 0));
        break;
    }
    case ActionType::launch_scene:
        // Issue #88: the app launches the scene (the SCENES view knows the
        // order); reported as the app action "scene_launch_<n>", press and
        // release, and no command.
        if (event.type == ControlEventType::press && action.scene > 0) {
            app_edge(event, app_action("scene_launch_" + std::to_string(action.scene)), true, app);
        }
        break;
    case ActionType::panic:
    case ActionType::panic_hold:
        if (event.type != ControlEventType::press) {
            break;
        }
        if (action.presses >= 2) {
            // Esc Esc: the second press of the same control in time.
            const bool second = first_pressed_ && first_press_ == event.control &&
                                event.time - first_press_time_ >= 0.0 &&
                                event.time - first_press_time_ <= double_press_seconds;
            first_pressed_ = !second;
            first_press_ = event.control;
            first_press_time_ = event.time;
            if (!second) {
                break;
            }
        }
        out.push_back(Command::make_panic(action.type == ActionType::panic_hold));
        break;
    }
}

void InputMapper::app_edge(const ControlEvent& event, const Action& action, bool down, std::vector<AppAction>* app)
{
    const auto it = std::find_if(app_down_.begin(), app_down_.end(), [&](const AppDown& d) {
        return d.source == event.source && d.device == event.device && d.control == event.control;
    });
    if (down) {
        if (it != app_down_.end()) {
            return; // already down (a CC still above half, a repeated note on)
        }
        app_down_.push_back({event.source, event.device, event.control, action.app});
        if (app != nullptr) {
            app->push_back({action.app, true, event.time});
        }
        return;
    }
    if (it == app_down_.end()) {
        return;
    }
    // Up: the action its press started, whatever the control is bound to now.
    if (app != nullptr) {
        app->push_back({it->name, false, event.time});
    }
    app_down_.erase(it);
}

void InputMapper::press_note(const ControlEvent& event, const Action& action, std::vector<Command>& out)
{
    for (const HeldNote& h : held_) {
        if (h.source == event.source && h.device == event.device && h.control == event.control) {
            // Pressed again without a release (a repeated MIDI note on):
            // retrigger the note it holds.
            const float velocity = action.velocity > 0 ? static_cast<float>(action.velocity) / 127.0f : event.value;
            out.push_back(Command::make_note_on(h.note, std::clamp(velocity, 0.0f, 1.0f), 0));
            return;
        }
    }
    int note = action.note;
    if (note < 0) {
        const auto number = last_number(event.control.view());
        if (!number) {
            return;
        }
        note = *number;
    }
    if (action.follows_octave) {
        note += 12 * octave_;
    }
    if (note < 0 || note > 127) {
        return;
    }
    float velocity = action.velocity > 0 ? static_cast<float>(std::min(action.velocity, 127)) / 127.0f : event.value;
    velocity = std::clamp(velocity, 0.0f, 1.0f);
    if (velocity <= 0.0f) {
        return; // a press with no velocity plays nothing (MIDI note on 0 arrives as a release)
    }
    held_.push_back({event.source, event.device, event.control, static_cast<std::uint8_t>(note), velocity});
    last_velocity_ = velocity;
    ++holders_[note];
    out.push_back(Command::make_note_on(static_cast<std::uint8_t>(note), velocity, 0));
}

void InputMapper::release_note(const ControlEvent& event, std::vector<Command>& out)
{
    release_where(
        [&](const HeldNote& h) {
            return h.source == event.source && h.device == event.device && h.control == event.control;
        },
        out);
}

template <typename Predicate>
void InputMapper::release_where(Predicate predicate, std::vector<Command>& out)
{
    for (std::size_t i = 0; i < held_.size();) {
        if (predicate(held_[i])) {
            const std::uint8_t note = held_[i].note;
            held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
            if (--holders_[note] == 0) {
                out.push_back(Command::make_note_off(note, 0));
            }
        } else {
            ++i;
        }
    }
}

void InputMapper::release_device(std::uint32_t source, std::uint32_t device, std::vector<Command>& out)
{
    release_where([&](const HeldNote& h) { return h.source == source && h.device == device; }, out);
    std::erase_if(app_down_, [&](const AppDown& d) { return d.source == source && d.device == device; });
}

void InputMapper::release_source(std::uint32_t source, std::vector<Command>& out)
{
    release_where([&](const HeldNote& h) { return h.source == source; }, out);
    std::erase_if(app_down_, [&](const AppDown& d) { return d.source == source; });
}

void InputMapper::release_all(std::vector<Command>& out)
{
    release_where([](const HeldNote&) { return true; }, out);
    app_down_.clear();
}

} // namespace pun::engine
