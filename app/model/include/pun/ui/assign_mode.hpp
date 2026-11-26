#pragma once

// Assign mode (issue #125; ADR 0064, 0162): the plain part, unit tested
// without a window. The app's AssignOverlay (app/src/ui/AssignMode) draws it
// over the whole frame.
//
// - ASN on a modulator's tile (or its learned press) latches assign mode for
//   that modulator; ASN again, DONE or Esc ends it, and ASN of another
//   modulator switches to it. An empty slot doesn't latch, and emptying the
//   modulator ends it.
// - Every modulatable control on screen is outlined; a tap on one assigns it
//   at +25% with the type's default polarity (LFO and RANDOM BI, the rest
//   UNI); a press and vertical drag sets the depth live (1 px per 1%, up is
//   positive, -100..+100%, whole percent). A press on an assigned control
//   picks up its depth (and polarity); a drag to 0 removes the assignment.
// - Controls never change their own value while assign mode is on (the
//   overlay takes the pointer).
// - One-shot (issue #127): a long press on ASN (the press gesture's 500 ms)
//   latches assign mode for one gesture: it ends when the first press on a
//   target is released (assigned, changed, removed or only picked up), and
//   releasing ASN doesn't end it (one pointer can't hold ASN and tap). DONE,
//   ASN or Esc end it as before.
// - Hardware hold (issue #127): while a learned ASN pad is held, a turned
//   knob (a learned value action, or a free knob on the control touched
//   last) whose control maps to a target assigns the modulator there instead
//   of moving the control: depth = the depth it had (0 when new) + the
//   knob's movement since the hold began on it, as a share of its range
//   (127 steps = 100%), whole percent, -100..+100, 0 removes. Another knob
//   starts its own gesture. The pad's release ends assign mode when a knob
//   was turned or the pad was held for a long press; a short tap latches as
//   before. A pad pressed while its modulator is latched (not held) ends it.
//
// The mapping (mod_target_of): a control's value action (its learn name,
// ValueControl::knob_action) names the parameter it writes, and that
// parameter's ModAddress is the target:
//   SHAPE      shape_<ctl>          the selected track's sound: Cutoff, Reso,
//                                   F Env, Attack, Decay, Sustain, Release,
//                                   A/B balance, B offset (pinned, 0064);
//                                   the filter's Attack, Decay, Sustain,
//                                   Release and VEL (issue #152)
//   TRACK FX   trackfx_[tNN_]fxS_<key>  the one parameter the tile writes now
//                                   (track_fx_set_value), if the effect's spec
//                                   says it's continuous; Mix is param 8
//              trackfx_[tNN_]comp_* the track compressor; level, pan, send_a,
//                                   send_b the channel
//   MIDI FX    midifx_[tNN_]fxS_<key>   the one parameter the tile writes
//                                   (midi_fx_set_value), if continuous
//   MASTER     master_<ctl>         DELAY / REVERB parameters, the Return
//                                   faders, the master COMP and LIMIT
//                                   (Ceiling, Release), the master Level;
//                                   DELAY Time only in FREE. Not Lookahead,
//                                   the CUE or the click
//   MODULATORS mod_mNN_<ctl>, mod_mNN_step_vKK  the setting the knob writes
//                                   now (mod_ctl_setting), if the target
//                                   modulator's type says it's continuous
//                                   (LFO Rate only when FREE)
// The track is the action's pinned one (tNN_), else the selected track. A
// control whose write goes to more than one parameter (a synced rate), to a
// choice, or to nothing the engine can modulate has no target. Assigns are
// pinned (follow_selected false); a SEL assignment already on the target is
// found and edited as it is.
//
// Message thread only.

#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/ui/view_model.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pun::ui {

namespace assign {
inline constexpr float tap_depth = 0.25f;  // a tap on an unassigned control
inline constexpr int px_per_percent = 1;   // the vertical drag: 100 px per 100%
inline constexpr int slop = 4;             // px before a press becomes a drag
inline constexpr double hold_ms = 500.0;   // a pad held this long is a hold (PressGesture::long_press_ms)
} // namespace assign

// The parameter a control's value action writes, when a modulator can
// reach it now (see above); none otherwise.
[[nodiscard]] std::optional<engine::ModAddress> mod_target_of(const ViewModel& model, std::string_view action);
// A modulator can't target its own settings (0064; the bank refuses it).
[[nodiscard]] bool assign_excluded(const engine::ModAddress& target, std::size_t modulator) noexcept;
// mod_target_of, unless excluded for `modulator`.
[[nodiscard]] std::optional<engine::ModAddress> assign_target(const ViewModel& model, std::string_view action,
                                                              std::size_t modulator);
// The modulator's assignment on `target`: the pinned one, else a SEL one in
// a per-track domain when `target` is on the selected track.
[[nodiscard]] std::optional<engine::ModAssignment> find_assignment(const ViewModel& model, std::size_t modulator,
                                                                   const engine::ModAddress& target);
// "ASSIGN M03 LFO \xc2\xb7 TAP A CONTROL \xc2\xb7 DRAG FOR DEPTH"; one-shot
// "ASSIGN M03 LFO ONCE \xc2\xb7 ..."; while a pad is held "ASSIGN M03 LFO \xc2\xb7
// TURN A KNOB FOR DEPTH".
[[nodiscard]] std::string assign_banner_text(std::size_t modulator, engine::ModType type, bool one_shot = false,
                                             bool holding = false);

enum class AssignResult : std::uint8_t {
    none,     // nothing written (a tap on an assigned control: picked up)
    assigned, // a new assignment
    changed,  // its depth
    removed,  // dragged to 0
    full,     // 256 assignments: refused
    refused,  // the engine refused (not modulatable, the queue)
};

class AssignMode {
public:
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] std::size_t modulator() const noexcept { return modulator_; }

    // ASN of `modulator`: latches assign mode for it, ends it when it is
    // the one assigning, switches to it otherwise. An empty slot doesn't
    // latch (returns false and changes nothing).
    bool latch(const ViewModel& model, std::size_t modulator);
    // A long press on ASN (issue #127): one-shot assign mode for `modulator`
    // (switching to it, or making a latched one one-shot). False for an
    // empty slot.
    bool latch_one_shot(const ViewModel& model, std::size_t modulator);
    [[nodiscard]] bool one_shot() const noexcept { return active_ && one_shot_; }
    // DONE, Esc, MIDI learn starting.
    void end() noexcept;

    // A learned ASN pad (issue #127). Down: holds assign mode for
    // `modulator` (latching or switching), or ends it when that modulator is
    // latched and not held (returns false then). Up: the hold ends; assign
    // mode ends too when a knob was turned or the pad was held hold_ms
    // (returns true then). Another modulator's release is ignored.
    bool pad_down(const ViewModel& model, std::size_t modulator, double now_ms);
    bool pad_up(std::size_t modulator, double now_ms);
    [[nodiscard]] bool holding() const noexcept { return active_ && holding_; }
    // While holding: knob `knob` (any name, one per physical knob) turned by
    // `delta` (its 0..1 range; 1/127 a step) on the control mapping to
    // `target` (assign_target). The first turn of a knob (or a new target)
    // picks the target up; the depth follows the sum of its turns.
    AssignResult turn(ViewModel& model, std::string_view knob, const engine::ModAddress& target, float delta);
    [[nodiscard]] bool turned() const noexcept { return turned_; }
    // Every frame: ends when the modulator was emptied.
    void validate(const ViewModel& model) noexcept;

    // A press on a target: picks up its depth when assigned. False when not
    // active or the target is excluded.
    bool press(const ViewModel& model, const engine::ModAddress& target);
    // While pressed: `dy` px from the press (down positive). Within the slop
    // nothing happens; past it the depth follows (and is written) live.
    AssignResult drag(ViewModel& model, int dy);
    // The release: a tap (no drag) assigns an unassigned target at +25%.
    AssignResult release(ViewModel& model);
    void cancel() noexcept; // the press forgotten (the mode ended under it)

    [[nodiscard]] bool pressing() const noexcept { return down_; }
    [[nodiscard]] bool dragging() const noexcept { return down_ && dragged_; }
    [[nodiscard]] const engine::ModAddress& pressed() const noexcept { return target_; }
    // The depth the gesture holds now (0: none).
    [[nodiscard]] float gesture_depth() const noexcept { return depth_; }

private:
    AssignResult write(ViewModel& model, float depth);
    AssignResult set_percent(ViewModel& model, float percent); // live: clamped, whole percent, written
    void start(std::size_t modulator) noexcept;                // active for it, nothing pressed or held

    bool active_ = false;
    bool one_shot_ = false;
    bool holding_ = false;
    bool turned_ = false;
    double pad_ms_ = 0.0;
    std::string knob_;               // the knob turning now (holding)
    engine::ModAddress turn_target_{}; // where it lands (as asked; target_ may be a SEL one's)
    float turn_sum_ = 0.0f;          // its turns since it picked the target up
    std::size_t modulator_ = 0;
    bool down_ = false;
    bool dragged_ = false;
    engine::ModAddress target_{};
    bool exists_ = false;          // the assignment is in the bank now
    bool follow_selected_ = false; // the found one's (SEL kept)
    engine::ModPolarity polarity_ = engine::ModPolarity::bi;
    float start_depth_ = 0.0f;
    float depth_ = 0.0f;
};

} // namespace pun::ui
