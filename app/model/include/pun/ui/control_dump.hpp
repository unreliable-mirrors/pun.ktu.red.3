// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The controls' dump (issue #377, ADR 0407): every control a manual chapter
// can name, read from the tables the UI model draws and formats them with
// (track_fx_controls, shape_ctl_spec, master_ctl_spec, midi_fx_controls,
// mod_type_rows ...), so it can't drift from the screen. The defaults are a
// fresh engine's (a new set, a new effect, a new modulator). The app writes
// it with --dump-controls=<file>; the site's `bun run manual-check` compares
// the manual's control tables with it. Controls drawn outside those tables
// are added by hand (issue #379: MACRO's Knob, SCENE's Default, VISUALS' GIF
// and LOAD GIF...); the tests check the modulators against their panel
// knobs' lists and the VIS strip against its parts.
//
// Message thread only (it builds an engine of its own; no device).

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

struct DumpedRange {
    float min = 0.0f;       // in the control's own units (some are steps or 0..1 of a log scale:
    float max = 1.0f;       // the texts are what the screen says)
    std::string unit;       // "%", "MS", "DB" (as printed; "" when the text has none)
    std::string min_text;   // the readout at min and at max: "0%", "95%" (min: the control's bottom;
                            // a reversed one's is its largest value, issue #405)
    std::string max_text;
    int decimals = 0;
    std::string curve;      // "linear", "exponential"
    friend bool operator==(const DumpedRange&, const DumpedRange&) = default;
};

struct DumpedControl {
    // The panel or effect it belongs to, outermost first: {"TRACK FX", "DELAY"},
    // {"SHAPE", "ENVELOPES", "AMP"}, {"MASTER", "COMP"}, {"SPEECH"}.
    std::vector<std::string> path;
    std::string name;          // exactly as on screen ("Fdbk", "Rate Mode", "ON")
    std::string key;           // its MIDI learn name where it has one ("feedback", "shape_cutoff")
    std::string kind;          // "knob", "choice", "switch" (OFF / ON), "button", "display"
    std::string level;         // "400": shown only at the 400 px height; "" otherwise
    // Only while another control is set so ({"Rate Mode", "FREE"}): a range
    // that changes with it. Empty: the control as a new one has it.
    std::vector<std::pair<std::string, std::string>> when;
    // Shown only for these sounds (SHAPE: "SAMPLE", "SLICES", "BARS", "WARP",
    // "OSC", "SPEECH", "KEYMAP", "STEREO"); empty: for every one.
    std::vector<std::string> shown_for;
    std::optional<DumpedRange> range;  // knobs
    std::vector<std::string> choices;  // choices and switches
    std::optional<float> default_value; // a knob's value, a choice's index
    std::string default_text;           // as the screen shows it

    // The path joined with "/": "TRACK FX/DELAY".
    [[nodiscard]] std::string area() const;
};

// Every control, sorted by area, then in the order on screen; a control's
// `when` variants follow it.
[[nodiscard]] std::vector<DumpedControl> dump_controls();

// As JSON (UTF-8, pretty-printed, "\n" line ends):
// {"app": ..., "version": ..., "format": 1, "controls": [{"area", "path", "name", ...}]}.
[[nodiscard]] std::string controls_json(const std::vector<DumpedControl>& controls, std::string_view app,
                                        std::string_view version);

} // namespace pun::ui
