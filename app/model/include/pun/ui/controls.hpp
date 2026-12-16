// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The control primitives' logic (issue #77; ADR 0019, 0025, 0052, 0059,
// 0060, 0064, 0066): plain state and maths behind the tile knob, slider
// knob, choice tile, ON square, edit strip and two-step delete, so they are
// unit tested without a window. The components in app/src/ui draw them.
//
// - ValueSpec: a control's range, default, curve and fixed decimals;
//   to_normal / from_normal / format_value.
// - KnobDrag: relative drag maths (Shift for fine, no jump when Shift
//   changes mid-drag).
// - PressGesture: tap, drag and long press (500 ms) from one pointer, for
//   mouse and touch alike.
// - TwoStepDelete: bin, then cross (cancel) and check (confirm).
// - EditStripState: which target's edit strip is open (one at a time).
// - mod_span: a modulator's lavender range bracket on a target.
// - LearnTag: a MIDI learn tag (follows the selected track, or pinned).
//
// Times in milliseconds from any monotonic clock; positions in pixels.
// Message thread only (UI code, not real-time).

#include <cstdint>
#include <optional>
#include <string>

namespace pun::ui {

// Hit targets are at least this big (0019: >= 44 px).
inline constexpr int min_target_px = 44;

// ---------------------------------------------------------------------------
// Values

enum class Curve : std::uint8_t {
    linear,
    exponential, // equal ratios per equal travel (Hz, ms); min must be > 0
};

struct ValueSpec {
    float min = 0.0f;
    float max = 1.0f;
    float def = 0.0f; // double-click resets to this
    int decimals = 2; // fixed (0019: readouts never jump in width)
    Curve curve = Curve::linear;
    std::string unit;     // printed after the number, e.g. "%", "DB"
    // The fill grows from 0 in the middle (Pan, Offset), not from min; on an
    // exponential range from the default (VARI's x1, issue #297).
    bool centred = false;
    // Issue #405 (ADR 0433): the control runs from max at the bottom (or
    // left) to min at the top. to_normal and from_normal turn it round, so
    // the knob, its fill, MIDI learn and modulation agree (CORRECT: OFF at
    // the bottom, 0 ms at the top). min < max still.
    bool reversed = false;
};

// The value as 0..1 along the control (clamped), and back.
[[nodiscard]] float to_normal(const ValueSpec& spec, float value) noexcept;
[[nodiscard]] float from_normal(const ValueSpec& spec, float normal) noexcept;
// True for a centred spec whose range spans 0 (Pan, Offset): the fill grows
// from 0. A dB fader (-60..+6) is not centred: it fills from the bottom.
// Issue #297: and for a centred exponential spec with its default inside
// the range (VARI: x1 in the middle).
[[nodiscard]] bool is_bipolar(const ValueSpec& spec) noexcept;
// Where a bipolar fill starts (the normal of 0; exponential: of the
// default), else 0.
[[nodiscard]] float fill_origin(const ValueSpec& spec) noexcept;

// Fixed decimals, padded on the left to the width of the widest value in
// the range, so the readout never changes width. A range below zero prints
// an explicit + for positive values. The unit follows the number.
[[nodiscard]] std::string format_value(const ValueSpec& spec, float value);

// ---------------------------------------------------------------------------
// Dragging a tile or slider knob

class KnobDrag {
public:
    // Pixels of travel for the whole range; Shift divides the speed by fine_factor.
    static constexpr float full_range_px = 200.0f;
    static constexpr float fine_factor = 10.0f;

    // `position` grows in the value's direction (the caller passes -y for
    // a vertical control).
    void begin(float normal, float position) noexcept;
    // Returns the new normal value (clamped to 0..1). Relative: each move
    // adds its own delta at the current speed, so pressing or releasing
    // Shift mid-drag never makes the value jump.
    float move(float position, bool fine) noexcept;
    void end() noexcept { active_ = false; }

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] float normal() const noexcept { return normal_; }

private:
    bool active_ = false;
    float normal_ = 0.0f;
    float last_ = 0.0f;
};

// ---------------------------------------------------------------------------
// Tap, drag and long press

class PressGesture {
public:
    static constexpr double long_press_ms = 500.0; // 0052
    static constexpr float slop_px = 6.0f;         // movement before a press is a drag

    enum class State : std::uint8_t { idle, pressed, dragging, long_pressed };
    enum class Release : std::uint8_t { none, tap, drag, long_press };

    void down(double now_ms, float x, float y) noexcept;
    // True once the press has moved past slop_px (it is then a drag and can
    // no longer become a long press).
    bool move(float x, float y) noexcept;
    // True exactly once, when a still press reaches long_press_ms. Call
    // from a timer while pressed() (and from move / up is not needed).
    bool update(double now_ms) noexcept;
    Release up(double now_ms) noexcept;
    void cancel() noexcept { state_ = State::idle; }

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool pressed() const noexcept { return state_ != State::idle; }

private:
    State state_ = State::idle;
    double down_ms_ = 0.0;
    float x_ = 0.0f;
    float y_ = 0.0f;
};

// ---------------------------------------------------------------------------
// Two-step delete (0019, from the original): a bin; tapped, it shows a
// cross (cancel) and a check (confirm). Left armed, it falls back to the
// bin after timeout_ms.

class TwoStepDelete {
public:
    static constexpr double timeout_ms = 4000.0;

    enum class State : std::uint8_t { bin, armed, deleted };

    void tap_bin(double now_ms) noexcept;
    // True when this tap deleted (only from armed).
    bool tap_confirm(double now_ms) noexcept;
    void tap_cancel() noexcept;
    // Times out an armed delete; true when it fell back to the bin.
    bool update(double now_ms) noexcept;
    void reset() noexcept { state_ = State::bin; }

    [[nodiscard]] State state() const noexcept { return state_; }

private:
    State state_ = State::bin;
    double armed_ms_ = 0.0;
};

// ---------------------------------------------------------------------------
// Edit strip (0052, 0059, 0060): opened on a target by a long press or a
// right-click; one at a time. Tap on the target itself selects, nothing else.

class EditStripState {
public:
    void open(int target) noexcept { open_ = target; }
    void close() noexcept { open_.reset(); }
    // A long press or right-click on `target`: opens its strip (another
    // target's strip closes); on the open one it stays open.
    void long_press(int target) noexcept { open_ = target; }

    [[nodiscard]] std::optional<int> open_for() const noexcept { return open_; }
    [[nodiscard]] bool is_open(int target) const noexcept { return open_ && *open_ == target; }

private:
    std::optional<int> open_;
};

// A choice tile: a tap moves to the next choice, wrapping.
[[nodiscard]] constexpr int next_choice(int index, int count) noexcept
{
    return count <= 0 ? 0 : (index + 1) % count;
}

// ---------------------------------------------------------------------------
// Lavender overlays

enum class Polarity : std::uint8_t {
    bipolar,  // LFO, RANDOM: swing around the value
    unipolar, // ENV, NOTE, STEP, MACRO: push from it
};

// One modulator's range on a target (0064), in normals. `depth` is -1..1;
// a negative depth inverts. The bracket stops at the edges: clipped_* say
// it reached a limit (drawn as a dotted stub, with MAX / MIN).
struct ModSpan {
    float lo = 0.0f;
    float hi = 0.0f;
    bool clipped_lo = false;
    bool clipped_hi = false;
    friend bool operator==(const ModSpan&, const ModSpan&) = default;
};
[[nodiscard]] ModSpan mod_span(float normal, float depth, Polarity polarity) noexcept;

// One bracket as drawn: its span, whether its modulator is on (off: dashed),
// and the tag naming it (e.g. "M1").
struct ModBracket {
    ModSpan span;
    bool on = true;
    std::string tag;
    friend bool operator==(const ModBracket&, const ModBracket&) = default;
};

// A MIDI learn tag (0052, 0059, 0060): drawn as an outline while the
// mapping follows the selected track (by slot), filled when pinned to one
// track.
enum class LearnMode : std::uint8_t { none, follows, pinned };
struct LearnTag {
    LearnMode mode = LearnMode::none;
    std::string text; // e.g. "CC 21", "K1"
};

} // namespace pun::ui
