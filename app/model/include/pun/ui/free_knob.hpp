// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A free knob turns the control touched last (issue #131, ADR 0151).
//
// - The target: the last continuous control clicked, dragged or tapped (a
//   tile or slider knob, a SHAPE handle), named by its learn action
//   ("shape_cutoff", "trackfx_fx1_drive", "master_level"...). Actions with no
//   track follow the selected track, so the target does too. It stays until
//   another is touched, or until clear() (its control went away).
// - The knobs: every MIDI CC the mapper reports as engine::free_knob_action.
//   Relative motion: a knob's first message only sets where it is; each later
//   one moves the target by (new - old) / 127 of its 0..1, clamped. A knob at
//   its end can't push further; turning it back frees it.
// - What the target reads back may lag what was set (the engine's status
//   comes a frame later) or be rounded (steps): while it reads back what it
//   read right after the last move, the next move goes on from the value set,
//   so fast turns and small steps add up.
// - The KNOB tag: shown while a free knob moved the target in the last
//   free_knob_tag_ms, or while its control is dragged.
//
// JUCE-free; message thread only.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pun::ui {

inline constexpr double free_knob_tag_ms = 3000.0;

class FreeKnob {
public:
    FreeKnob() noexcept;

    // A continuous control was touched: its action becomes the target.
    void touch(std::string_view action);
    // Its control went away.
    void clear() noexcept;
    [[nodiscard]] const std::string& target() const noexcept { return target_; }
    [[nodiscard]] bool has_target() const noexcept { return !target_.empty(); }

    // One message from a knob: CC `cc` (0-127) on `channel` (1-16) at `value`
    // (0-127). Returns how far the knob moved, as a share of a 0..1 range
    // ((new - old) / 127), or nullopt for its first message, no motion or an
    // invalid knob. Positions are kept whether there is a target or not.
    [[nodiscard]] std::optional<float> turn(int channel, int cc, int value);

    // The target's new 0..1: `now` is what it reads now, `delta` what turn()
    // returned. Clamped to 0..1.
    [[nodiscard]] float moved(float now, float delta) const noexcept;
    // After the target was set to `set` (moved()'s result), what it reads
    // back right away; `now_ms` the time (the tag).
    void wrote(float set, float read_back, double now_ms) noexcept;

    // The KNOB tag on the target.
    [[nodiscard]] bool tag_shown(double now_ms, bool dragging) const noexcept;

    // A value 0..1 as a CC value 0..127.
    [[nodiscard]] static int cc_value(float normal) noexcept;

private:
    std::string target_;
    std::array<std::int8_t, 16 * 128> last_{}; // -1: not heard yet
    bool written_ = false;
    float set_ = 0.0f;       // the last value set
    float read_back_ = 0.0f; // and what the target read right after
    double used_ms_ = -1.0e18;
};

} // namespace pun::ui
