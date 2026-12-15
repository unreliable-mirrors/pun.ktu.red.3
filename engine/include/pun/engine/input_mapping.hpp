// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The mapping layer (ADR 0005, issue #6): bindings from a control id to an
// action, as data, and the InputMapper that turns control events into
// engine commands. Device-agnostic and JUCE-free: it only sees control ids.
//
// Bindings:
//   - `control` is an exact id (`key:A`) or a pattern in which a `*`
//     segment matches any one segment (`midi:*:note:*`). An exact binding
//     wins over every pattern; among patterns the first in the list wins.
//     A control with no binding is ignored.
//   - Actions (Phase 1): play a note on the selected layer (there is one
//     sampler zone so far), shift the octave, set a parameter (a placeholder:
//     the engine accepts and ignores set_parameter), launch a scene
//     (issue #88: the app action scene_launch_<n>), PANIC or PANIC HOLD (#53: a
//     press sends Command::make_panic; `presses` 2 wants a double press,
//     the second within double_press_seconds, e.g. Esc Esc). An app action (issue
//     #79) names something the app does (PLAY, TAP, CLICK...): handle()
//     reports its press and release edges and sends no command.
//   - Free knobs (issue #131, ADR 0151): a MIDI CC with no exact (learned)
//     binding, and not bound to an app action by a pattern, is also
//     reported as the app action free_knob (see free_knob_action).
//
// Held notes: the mapper remembers which note each pressed control started,
// per (source, device, control), so a release always ends the note its
// press started, even after an octave shift or a mapping change. When two
// controls hold the same note, the note off goes out when the last of them
// is released (the engine's note off releases every voice of a key).
//
// Threads: one thread (the control/message thread) owns an InputMapper.
// Loading or replacing a mapping happens there too, never on the audio
// thread; the mapper never touches the engine except through the commands
// it emits.

#include <pun/engine/command.hpp>
#include <pun/engine/control_event.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pun::engine {

// Placeholder parameter ids for MIDI controllers until real parameters
// exist (the engine ignores set_parameter).
inline constexpr ParameterId midi_cc_parameter_base = 0x1000; // + controller number
inline constexpr ParameterId midi_pitch_parameter = 0x1100;
inline constexpr ParameterId midi_pressure_parameter = 0x1101;

enum class ActionType : std::uint8_t {
    play_note,
    octave_shift,
    set_parameter,
    launch_scene,
    panic,      // issue #53: every note off
    panic_hold, // issue #53: every note off, and clear the tails
    app,        // issue #79: a named action for the app (PLAY, TAP, CLICK...), reported, not a command
};

struct Action {
    ActionType type = ActionType::play_note;

    // play_note: the note, or -1 to take it from the control id's last
    // segment (MIDI pass-through: `midi:ch1:note:60` plays 60).
    int note = -1;
    // play_note: a fixed velocity 1..127, or 0 to use the event's.
    int velocity = 0;
    // play_note: add 12 x the mapper's octave shift.
    bool follows_octave = false;

    // octave_shift: octaves to add (clamped to the mapping's range).
    int octave_delta = 0;

    // set_parameter: the parameter; with add_control_number, plus the
    // control id's last segment (`midi:ch1:cc:7` -> parameter + 7).
    ParameterId parameter = 0;
    bool add_control_number = false;

    // launch_scene: the scene number, 1-based in the scenes' order (issue #88:
    // reported as the app action "scene_launch_<n>"; the app launches it).
    int scene = 0;

    // panic / panic_hold: 1, or 2 for a double press (Esc Esc).
    int presses = 1;

    // app (issue #79): the name of the app action (e.g. "play", "tap").
    std::string app;
    // app (issue #83): a value action. An axis (a CC) reports its value
    // every time it moves (AppAction::continuous), not press / release
    // edges, for the app to set a continuous parameter (a knob, a handle).
    bool app_value = false;

    friend bool operator==(const Action&, const Action&) = default;
};

struct Binding {
    std::string control;
    Action action;

    friend bool operator==(const Binding&, const Binding&) = default;
};

struct Mapping {
    std::string name;
    std::vector<Binding> bindings;
    int octave_min = -4; // octave shift range
    int octave_max = 4;
    // Issue #128 (ADR 0064, 0165): an app-side setting saved with the
    // mapping, which the mapper ignores: the MACROs Mn that JUMP to a
    // hardware knob (bit n - 1); the others PICKUP.
    std::uint16_t macro_jump = 0;
    // Issue #236 (ADR 0275): app-side too, ignored by the mapper: the CCs
    // each MIDI input has sent (its knobs, whose order is by CC number), by
    // the input's name. `ccs` ascending, no repeats.
    struct InputKnobs {
        std::string input;
        std::vector<int> ccs;
        friend bool operator==(const InputKnobs&, const InputKnobs&) = default;
    };
    std::vector<InputKnobs> knob_ccs;

    friend bool operator==(const Mapping&, const Mapping&) = default;
};

// Factory helpers for building mappings in code.
[[nodiscard]] Action play_note_action(int note, int velocity = 0, bool follows_octave = false);
[[nodiscard]] Action octave_action(int delta);
[[nodiscard]] Action parameter_action(ParameterId parameter, bool add_control_number = false);
[[nodiscard]] Action scene_action(int scene);
[[nodiscard]] Action panic_action(bool hold = false, int presses = 1);
[[nodiscard]] Action app_action(std::string name);
// Issue #83: an app value action (see Action::app_value).
[[nodiscard]] Action app_value_action(std::string name);

// An app action's edge (issue #79): a bound control went down or up. A press
// or an axis rising to 0.5 or more is a press; a release or an axis falling
// below 0.5 is a release. The app does what the name says (the engine has
// no idea what "tap" means); MIDI learn binds app actions to controls.
// A value action (issue #83): `continuous`, with the axis value (0-1) every
// time it moves; `pressed` is true.
struct AppAction {
    std::string name;
    bool pressed = true;
    double time = 0.0; // the event's timestamp
    float value = 0.0f;      // issue #83: the axis value of a value action
    bool continuous = false; // issue #83: a value action's move, not an edge
    // Issue #131 (ADR 0151): a free knob (free_knob_action) is a MIDI CC with
    // no learned binding; its channel (1-16) and number. `value` is the CC's
    // value / 127 and `continuous` is true. Issue #128: a value action from a
    // MIDI CC carries them too (a macro knob with no macro hands its turn to
    // the free knob).
    int channel = 0;
    int cc = -1;
};

// Issue #131 (ADR 0151): a MIDI CC with no learned binding is reported as
// this app action, every move, carrying its channel, number and value; the
// app turns the control touched last with it. Except the mod wheel (CC 1),
// the pedals (64-69) and the channel mode messages (120-127).
inline constexpr std::string_view free_knob_action = "free_knob";
[[nodiscard]] constexpr bool is_free_knob_cc(int cc) noexcept
{
    return cc >= 0 && cc <= 119 && cc != 1 && (cc < 64 || cc > 69);
}
// `midi:ch<N>:cc:<M>` -> {N, M}.
struct MidiCc {
    int channel = 0;
    int cc = 0;
};
[[nodiscard]] std::optional<MidiCc> midi_cc_of(std::string_view control) noexcept;

// The macro knobs K1-K8 (issue #128, ADR 0064, 0165): the hardware knobs the
// MACROs go on. The default mapping binds CC 70-77 on any channel (the MIDI
// spec's sound controllers 1-8, the knob row of many pad controllers) to
// the app value actions "mod_macro_k1" .. "mod_macro_k8"; the app turns the
// Nth MACRO in bank order with Kn. Learned (exact) bindings win over them.
inline constexpr int macro_knob_count = 8;
inline constexpr int macro_knob_first_cc = 70;
// "mod_macro_k1" .. "mod_macro_k8" (k = 1..8).
[[nodiscard]] std::string macro_knob_action(int k);

// A double press: the second press within this many seconds of the first.
inline constexpr double double_press_seconds = 0.5;

// The computer keys of one octave, C to B (the original pun.ktu.red's
// layout, ADR 0019): A W S E D F T G Y H U J.
inline constexpr std::string_view default_keyboard_keys = "AWSEDFTGYHUJ";
inline constexpr int default_keyboard_base_note = 60; // key A = C4 at octave shift 0
inline constexpr int default_keyboard_velocity = 100;  // of 127

// The built-in mapping:
//   key:A .. key:J (above) -> notes 60..71, velocity 100, follow the octave;
//   key:Up / key:Down      -> octave +1 / -1 (range -4..+4);
//   key:Shift+1 .. 8       -> scenes 1..8 (app actions scene_launch_<n>, issue #88;
//                             ADR 0406: the plain number keys 1-8 select tracks,
//                             the frame's; 9 and 0 do nothing);
//   key:Escape, twice      -> PANIC (Esc Esc, ADR 0066, 0070);
//   midi:*:note:*          -> that note, the device's velocity;
//   midi:*:cc:70 .. 77     -> the macro knobs K1-K8 (app value actions, issue #128);
//   midi:*:cc:*            -> set_parameter(midi_cc_parameter_base + cc);
//   midi:*:pitch           -> set_parameter(midi_pitch_parameter, -1..1);
//   midi:*:pressure        -> set_parameter(midi_pressure_parameter).
[[nodiscard]] Mapping default_mapping();

// The scene keys (ADR 0406): Shift+1 .. Shift+8, the computer keyboard
// source's "key:Shift+<n>".
inline constexpr int scene_key_count = 8;
[[nodiscard]] std::string scene_key_control(int scene);

// A mapping saved before issue #375 holds the old number-key scene bindings
// (key:1 .. key:9, key:0 -> scenes 1-10): they become the scene keys above,
// where the first of them was. Anything else is kept as it is.
[[nodiscard]] Mapping upgrade_mapping(Mapping mapping);

// True if `pattern` (segments, `*` = any one segment) matches `control`.
[[nodiscard]] bool control_matches(std::string_view pattern, std::string_view control) noexcept;

// The control id's last segment as a number, if it is one.
[[nodiscard]] std::optional<int> last_number(std::string_view control) noexcept;

class InputMapper {
public:
    explicit InputMapper(Mapping mapping = default_mapping());

    // Replaces the bindings. Held notes keep releasing the notes they
    // started; the octave shift is kept, clamped to the new range.
    void set_mapping(Mapping mapping);
    [[nodiscard]] const Mapping& mapping() const noexcept { return mapping_; }

    // Appends the commands for one event to `out` (sample offset 0, "as
    // soon as possible"; ADR 0016).
    void handle(const ControlEvent& event, std::vector<Command>& out);
    // As above; app actions (issue #79) are appended to `app` (ignored when null).
    void handle(const ControlEvent& event, std::vector<Command>& out, std::vector<AppAction>* app);

    // Note offs for every note held by one device / one source / anything.
    void release_device(std::uint32_t source, std::uint32_t device, std::vector<Command>& out);
    void release_source(std::uint32_t source, std::vector<Command>& out);
    void release_all(std::vector<Command>& out);

    [[nodiscard]] int octave() const noexcept { return octave_; }
    [[nodiscard]] std::size_t held_count() const noexcept { return held_.size(); }

    // The notes held at the input now (issue #79, ADR 0071: the KEYS readout),
    // in press order, and the velocity of the last note played (0..1).
    struct HeldNote {
        std::uint32_t source;
        std::uint32_t device;
        ControlId control;
        std::uint8_t note;
        float velocity;
    };
    [[nodiscard]] const std::vector<HeldNote>& held() const noexcept { return held_; }
    [[nodiscard]] float last_velocity() const noexcept { return last_velocity_; }

    // The binding a control resolves to, or nullptr.
    [[nodiscard]] const Binding* find(std::string_view control) const;

private:
    struct StringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    void index();
    void press_note(const ControlEvent& event, const Action& action, std::vector<Command>& out);
    void release_note(const ControlEvent& event, std::vector<Command>& out);
    void app_edge(const ControlEvent& event, const Action& action, bool down, std::vector<AppAction>* app);
    template <typename Predicate>
    void release_where(Predicate predicate, std::vector<Command>& out);

    Mapping mapping_;
    std::unordered_map<std::string, std::size_t, StringHash, std::equal_to<>> exact_;
    std::vector<std::size_t> patterns_;
    std::vector<HeldNote> held_;
    float last_velocity_ = 0.0f;
    struct AppDown {
        std::uint32_t source;
        std::uint32_t device;
        ControlId control;
        std::string name;
    };
    std::vector<AppDown> app_down_; // app-bound controls down now (issue #79)
    std::uint16_t holders_[128] = {}; // controls holding each note
    int octave_ = 0;
    // A double-press action's last first press (issue #53).
    ControlId first_press_{};
    double first_press_time_ = 0.0;
    bool first_pressed_ = false;
};

} // namespace pun::engine
