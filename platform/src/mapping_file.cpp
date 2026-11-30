// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/mapping_file.hpp>

#include <algorithm>
#include <cmath>

namespace pun::platform {

namespace {

const char* action_name(engine::ActionType type)
{
    switch (type) {
    case engine::ActionType::play_note: return "note";
    case engine::ActionType::octave_shift: return "octave";
    case engine::ActionType::set_parameter: return "parameter";
    case engine::ActionType::launch_scene: return "scene";
    case engine::ActionType::panic: return "panic";
    case engine::ActionType::panic_hold: return "panic_hold";
    case engine::ActionType::app: return "app";
    }
    return "";
}

juce::var binding_to_var(const engine::Binding& b)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("control", juce::String(b.control));
    const engine::Action& a = b.action;
    o->setProperty("action", action_name(a.type));
    switch (a.type) {
    case engine::ActionType::play_note:
        if (a.note >= 0) {
            o->setProperty("note", a.note);
        }
        if (a.velocity > 0) {
            o->setProperty("velocity", a.velocity);
        }
        if (a.follows_octave) {
            o->setProperty("follows_octave", true);
        }
        break;
    case engine::ActionType::octave_shift: o->setProperty("delta", a.octave_delta); break;
    case engine::ActionType::set_parameter:
        o->setProperty("parameter", static_cast<juce::int64>(a.parameter));
        if (a.add_control_number) {
            o->setProperty("add_control_number", true);
        }
        break;
    case engine::ActionType::launch_scene: o->setProperty("scene", a.scene); break;
    case engine::ActionType::panic:
    case engine::ActionType::panic_hold:
        if (a.presses >= 2) {
            o->setProperty("presses", a.presses);
        }
        break;
    case engine::ActionType::app:
        o->setProperty("name", juce::String(a.app)); // issue #79
        if (a.app_value) {
            o->setProperty("value", true); // issue #83: a value action (a CC sets a knob)
        }
        break;
    }
    return juce::var(o);
}

// An integer property in [min, max], or `fallback` when absent. Sets
// `error` if present but not a whole number in range.
int int_property(const juce::var& object, const char* name, int min, int max, int fallback, juce::String& error)
{
    const juce::var v = object.getProperty(name, juce::var());
    if (v.isVoid()) {
        return fallback;
    }
    if (!(v.isInt() || v.isInt64() || v.isDouble())) {
        error = juce::String("\"") + name + "\" is not a number";
        return fallback;
    }
    const double d = static_cast<double>(v);
    if (d != std::floor(d) || d < min || d > max) {
        error = juce::String("\"") + name + "\" must be a whole number from " + juce::String(min) + " to "
                + juce::String(max);
        return fallback;
    }
    return static_cast<int>(d);
}

bool bool_property(const juce::var& object, const char* name)
{
    const juce::var v = object.getProperty(name, juce::var());
    return v.isBool() ? static_cast<bool>(v) : false;
}

std::optional<engine::Binding> binding_from_var(const juce::var& v, juce::String& error)
{
    if (!v.isObject()) {
        error = "not an object";
        return std::nullopt;
    }
    const juce::String control = v.getProperty("control", juce::var()).toString();
    if (control.isEmpty() || control.length() > static_cast<int>(engine::ControlId::max_length)) {
        error = "\"control\" must be a control id of 1 to " + juce::String(engine::ControlId::max_length)
                + " characters";
        return std::nullopt;
    }
    const juce::String action = v.getProperty("action", juce::var()).toString();
    engine::Binding b;
    b.control = control.toStdString();
    if (action == "note") {
        const int note = int_property(v, "note", 0, 127, -1, error);
        const int velocity = int_property(v, "velocity", 1, 127, 0, error);
        b.action = engine::play_note_action(note, velocity, bool_property(v, "follows_octave"));
    } else if (action == "octave") {
        if (v.getProperty("delta", juce::var()).isVoid()) {
            error = "\"octave\" needs \"delta\"";
        }
        b.action = engine::octave_action(int_property(v, "delta", -10, 10, 0, error));
    } else if (action == "parameter") {
        if (v.getProperty("parameter", juce::var()).isVoid()) {
            error = "\"parameter\" needs \"parameter\"";
        }
        const int parameter = int_property(v, "parameter", 0, 0x7fffffff, 0, error);
        b.action = engine::parameter_action(static_cast<engine::ParameterId>(parameter),
                                            bool_property(v, "add_control_number"));
    } else if (action == "scene") {
        b.action = engine::scene_action(int_property(v, "scene", 0, 9999, 0, error));
    } else if (action == "panic" || action == "panic_hold") { // issue #53
        b.action = engine::panic_action(action == "panic_hold", int_property(v, "presses", 1, 2, 1, error));
    } else if (action == "app") { // issue #79: an app action (MIDI learn)
        const juce::String name = v.getProperty("name", juce::var()).toString();
        if (name.isEmpty()) {
            error = "\"app\" needs \"name\"";
        }
        b.action = bool_property(v, "value") ? engine::app_value_action(name.toStdString())
                                             : engine::app_action(name.toStdString());
    } else {
        error = "unknown action \"" + action + "\"";
    }
    if (error.isNotEmpty()) {
        return std::nullopt;
    }
    return b;
}

} // namespace

juce::String mapping_to_json(const engine::Mapping& mapping)
{
    auto* root = new juce::DynamicObject();
    root->setProperty("format", mapping_format_name);
    root->setProperty("version", mapping_format_version);
    root->setProperty("name", juce::String(mapping.name));
    auto* range = new juce::DynamicObject();
    range->setProperty("min", mapping.octave_min);
    range->setProperty("max", mapping.octave_max);
    root->setProperty("octave_range", juce::var(range));
    juce::Array<juce::var> bindings;
    for (const auto& b : mapping.bindings) {
        bindings.add(binding_to_var(b));
    }
    root->setProperty("bindings", bindings);
    if (mapping.macro_jump != 0) { // issue #128: the MACROs that JUMP (1-based numbers)
        juce::Array<juce::var> jump;
        for (int n = 0; n < 16; ++n) {
            if ((mapping.macro_jump & (1u << n)) != 0) {
                jump.add(n + 1);
            }
        }
        root->setProperty("macro_jump", jump);
    }
    if (!mapping.knob_ccs.empty()) { // issue #236: the CCs each MIDI input has sent
        juce::Array<juce::var> inputs;
        for (const auto& k : mapping.knob_ccs) {
            auto* input = new juce::DynamicObject();
            input->setProperty("input", juce::String(juce::CharPointer_UTF8(k.input.c_str())));
            juce::Array<juce::var> ccs;
            for (const int cc : k.ccs) {
                ccs.add(cc);
            }
            input->setProperty("ccs", ccs);
            inputs.add(juce::var(input));
        }
        root->setProperty("knob_ccs", inputs);
    }
    return juce::JSON::toString(juce::var(root));
}

MappingLoadResult mapping_from_json(const juce::String& json)
{
    MappingLoadResult result;
    juce::var root;
    const juce::Result parsed = juce::JSON::parse(json, root);
    if (parsed.failed()) {
        result.problems.add("not valid JSON: " + parsed.getErrorMessage());
        return result;
    }
    if (!root.isObject()) {
        result.problems.add("not a mapping (the top level is not an object)");
        return result;
    }
    const juce::String format = root.getProperty("format", juce::var()).toString();
    if (format.isNotEmpty() && format != mapping_format_name) {
        result.problems.add("not a mapping (format \"" + format + "\")");
        return result;
    }
    const int version = static_cast<int>(root.getProperty("version", mapping_format_version));
    if (version > mapping_format_version) {
        result.problems.add("version " + juce::String(version) + " is newer than this build reads ("
                            + juce::String(mapping_format_version) + "); reading what it can");
    }
    const juce::var bindings = root.getProperty("bindings", juce::var());
    if (!bindings.isArray()) {
        result.problems.add("no \"bindings\" list");
        return result;
    }

    engine::Mapping m;
    m.name = root.getProperty("name", juce::var("")).toString().toStdString();
    const juce::var range = root.getProperty("octave_range", juce::var());
    if (range.isObject()) {
        juce::String error;
        m.octave_min = int_property(range, "min", -10, 0, m.octave_min, error);
        m.octave_max = int_property(range, "max", 0, 10, m.octave_max, error);
        if (error.isNotEmpty()) {
            result.problems.add("octave_range: " + error);
        }
    }
    if (const juce::var jump = root.getProperty("macro_jump", juce::var()); jump.isArray()) { // issue #128
        for (const juce::var& n : *jump.getArray()) {
            const int i = static_cast<int>(n);
            if (n.isInt() || n.isInt64() || n.isDouble()) {
                if (i >= 1 && i <= 16) {
                    m.macro_jump = static_cast<std::uint16_t>(m.macro_jump | (1u << (i - 1)));
                    continue;
                }
            }
            result.problems.add("macro_jump: " + n.toString() + " is not a modulator 1-16");
        }
    }
    if (const juce::var knobs = root.getProperty("knob_ccs", juce::var()); knobs.isArray()) { // issue #236
        for (const juce::var& v : *knobs.getArray()) {
            const juce::var ccs = v.getProperty("ccs", juce::var());
            const juce::String input = v.getProperty("input", juce::var()).toString();
            if (!v.isObject() || !ccs.isArray()) {
                result.problems.add("knob_ccs: an entry without \"input\" and \"ccs\" skipped");
                continue;
            }
            engine::Mapping::InputKnobs k;
            k.input = input.toStdString();
            for (const juce::var& n : *ccs.getArray()) {
                const int cc = static_cast<int>(n);
                if ((n.isInt() || n.isInt64() || n.isDouble()) && cc >= 0 && cc <= 127) {
                    k.ccs.push_back(cc);
                } else {
                    result.problems.add("knob_ccs: " + n.toString() + " is not a CC 0-127");
                }
            }
            std::sort(k.ccs.begin(), k.ccs.end());
            k.ccs.erase(std::unique(k.ccs.begin(), k.ccs.end()), k.ccs.end());
            m.knob_ccs.push_back(std::move(k));
        }
    }
    int index = 0;
    for (const juce::var& v : *bindings.getArray()) {
        juce::String error;
        if (auto b = binding_from_var(v, error)) {
            m.bindings.push_back(std::move(*b));
        } else {
            result.problems.add("binding " + juce::String(index) + " skipped: " + error);
        }
        ++index;
    }
    result.mapping = std::move(m);
    return result;
}

MappingLoadResult load_mapping_file(const juce::File& file)
{
    if (!file.existsAsFile()) {
        MappingLoadResult result;
        result.problems.add("no file " + file.getFullPathName());
        return result;
    }
    return mapping_from_json(file.loadFileAsString());
}

bool save_mapping_file(const engine::Mapping& mapping, const juce::File& file)
{
    if (!file.getParentDirectory().createDirectory()) {
        return false;
    }
    juce::TemporaryFile temp(file);
    if (!temp.getFile().replaceWithText(mapping_to_json(mapping) + "\n")) {
        return false;
    }
    return temp.overwriteTargetFileWithTemporary();
}

juce::File default_mapping_location()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("pun.ktu.red.3")
        .getChildFile("input-mapping.json");
}

} // namespace pun::platform
