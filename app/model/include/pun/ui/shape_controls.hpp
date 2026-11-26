#pragma once

// SHAPE's controls (issue #83; ADR 0025, 0026, 0029, 0033, 0034, 0037, 0042,
// 0046, 0047, 0049, 0050, 0051, 0055, 0057, 0111): the plain part, unit
// tested without a window. The app's ShapeControls (app/src/ui/Shape) draws
// them with the 0102 primitives under the waveform.
//
// - The controls: which sound the per-sound ones edit (A / B), TIME (SPEED,
//   BARS or S, its value and the three readouts), ROOT (- / + / Fine / SET
//   ROOT), direction (FWD / REV / P-P, struck "P-P NEEDS LOOP" without the
//   loop), the loop (on, X-Fade), the envelope (AMP | FILTER; A, D, S, R;
//   FILTER adds VEL: issue #152, ADR 0174; FM its own: issue #171), the tape
//   (on, Length, Rewind, RESTART / RESUME, tape left per note), the filter
//   (type, Cutoff, Reso, Env), a new A (REC A, KEEP A 1 / 2 / 4, LOAD A;
//   issue #102) and A/B (Balance, B offset, REC B, KEEP B 1 / 2 / 4,
//   LOAD INTO B; issue #98 replaced STOP INTO B).
// - shape_ctl_states(): what each control shows for a zone and the keys of
//   its sounds; set_shape_*(): the zone with one control changed (what the
//   app publishes through ViewModel::publish_zone). ROOT goes to the
//   engine's root by hand (ViewModel::nudge_root...), REC / KEEP into A or
//   B and LOAD A / LOAD INTO B to the take and the loader: the app does those.
// - layout_shape_controls(): sections flowing into rows of 44 px targets
//   (label line + 44 px); pages with a page button when the rows needed do
//   not fit (1280 with A/B: one row).
// - MIDI learn: every control is an app action ("shape_cutoff"); knobs and
//   the wave's handles are value actions (a CC sets them, every move).
//
// Message thread only.

#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

enum class ShapeCtl : std::uint8_t {
    sound,        // choice A / B: the sound TIME, ROOT and the loop edit
    time_mode,    // choice SPEED / BARS / S
    time_value,   // tile: the speed, the bars or the seconds
    time_readout, // display: speed, duration (S and BARS), pitch change
    root_down,    // tap -
    root_up,      // tap +
    root_fine,    // tile: the sound's cents above the root
    set_root,     // tap: SET ROOT (armed: waits for the next played key)
    direction,    // choice FWD / REV / P-P
    loop_on,      // on square
    crossfade,    // tile: X-Fade
    // Issue #152 (ADR 0174): AMP | FILTER, which envelope the display and
    // the A / D / S / R tiles edit (a view's state, not the zone's).
    envelope,     // choice AMP / FILTER
    attack,       // the amp's (AMP view)
    decay,
    sustain,
    release,
    // The filter's (FILTER view), in the amp tiles' places; VEL after them,
    // its place kept empty in the AMP view.
    filter_attack,
    filter_decay,
    filter_sustain,
    filter_release,
    filter_vel,   // tile: VEL 0-100%
    tape_on,      // on square
    tape_length,  // slider
    tape_rewind,  // tile
    tape_mode,    // choice RESTART / RESUME
    tape_left,    // display: tape left per sounding note
    filter_type,  // choice OFF / LP / HP / BP
    cutoff,
    reso,
    filter_env,
    // Issue #102 (ADR 0127): a new sound A, as B's below: REC, KEEP 1 / 2 /
    // 4, LOAD A (80 px). The rest of the zone stays.
    rec_into_a,
    keep_into_a_1,
    keep_into_a_2,
    keep_into_a_4,
    load_into_a,
    balance,      // slider: A/B
    b_offset,     // tile: semitones
    rec_into_b,   // tap: REC into B (issue #98: a tap starts, a tap stops and keeps)
    keep_into_b_1, // tap: KEEP 1 BAR into B (arms; armed: keeps now)
    keep_into_b_2,
    keep_into_b_4,
    load_into_b,  // tap
    // Issue #169 (ADR 0191): oscillator sounds. OSC A beside LOAD A, OSC B
    // beside LOAD B: the sound becomes an oscillator (SINE, OCT 0, 0 cents).
    osc_into_a,
    osc_into_b,
    // For an oscillator, in the places of the sample's controls (the layout
    // doesn't jump): the wave in TIME's mode, OCT in its value, the readout
    // in its readouts, the cents in ROOT's Fine, FREE in the loop's square.
    // OCT and cents per sound (their learn names and modulation targets
    // name the sound: shape_a_oct, shape_b_cents); the wave and FREE edit
    // the sound the controls edit.
    osc_wave,     // choice SINE / TRI / SAW / SQR / NOISE
    a_oct,        // tile: -3..+3
    b_oct,
    osc_readout,  // display: the wave, C3's pitch, the shift
    a_cents,      // tile: -100..+100
    b_cents,
    osc_free,     // on square: the phase runs on between notes
    // Issue #171 (ADR 0192): FM. The FM envelope's tiles (FM view) in the
    // amp tiles' places, its VEL in the filter VEL's; the FM row (RATIO,
    // FINE, AMOUNT, FEEDBACK) a section of its own, beside the filter's.
    fm_attack,
    fm_decay,
    fm_sustain,
    fm_release,
    fm_vel,       // tile: VEL 0-100%
    fm_ratio,     // tile: 0.5..16, steps of 0.5 (SHIFT: continuous), "×3.5"
    fm_fine,      // tile: -50..+50 cents
    fm_amount,    // tile: the index 0..10, "2.0"; 0 reads OFF
    fm_feedback,  // tile: 0-100%
    count
};
inline constexpr std::size_t shape_ctl_count = static_cast<std::size_t>(ShapeCtl::count);

enum class CtlKind : std::uint8_t { choice, tile, slider, on, tap, display };
// new_a (issue #102): REC A, KEEP A, LOAD A, after the envelope: the rows
// flow in this order, so it keeps 1280 at four rows (two pages of two).
// Issue #171: fm after the filter. 1280 keeps two pages of two rows: TIME,
// ROOT and the play row in the first (their tiles narrower), the envelope
// and the new A in the second, the tape and the filter in the third, FM and
// A/B in the fourth (878 px of 878).
enum class CtlSection : std::uint8_t { time, root, play, env, new_a, tape, filter, fm, ab, count };

struct ShapeCtlSpec {
    ShapeCtl id = ShapeCtl::sound;
    CtlKind kind = CtlKind::tile;
    CtlSection section = CtlSection::time;
    int width = 72;          // px; every control is label_h + 44 tall
    std::string_view label;  // Title Case (0102)
    std::string_view name;   // MIDI learn's app action: "shape_" + this
};
[[nodiscard]] const ShapeCtlSpec& shape_ctl_spec(ShapeCtl ctl) noexcept;
// The choices of a choice tile ("A", "B"; "SPEED", "BARS", "S"; ...).
[[nodiscard]] std::vector<std::string> shape_ctl_choices(ShapeCtl ctl);
// The range of a tile or slider. TIME's depends on the time mode.
[[nodiscard]] ValueSpec shape_ctl_value_spec(ShapeCtl ctl, engine::TimeMode mode = engine::TimeMode::speed);
// Issue #171: a tile's readout where format_value would not say it: FM
// RATIO "×3.5" ("×3.47" off a step; padded to one width), AMOUNT 0 "OFF".
// None for the others.
[[nodiscard]] std::optional<std::string> shape_ctl_value_text(ShapeCtl ctl, float value);
// FM RATIO's step (0.5): a drag, a CC or a free knob lands on it; SHIFT
// (ShapeCtlContext::fine, a fine drag) sets it continuously.
inline constexpr double fm_ratio_step = 0.5;
// TIME's label: "Speed", "Bars", "Seconds".
[[nodiscard]] std::string_view time_label(engine::TimeMode mode) noexcept;

// What the controls act in.
struct ShapeCtlContext {
    engine::SoundSlot target = engine::SoundSlot::a; // the sound TIME, ROOT and the loop edit
    double tempo_bpm = 120.0;                        // the song's, now: a duration in BARS is set at it
    std::uint32_t beats_per_bar = 4;
    bool fine = false;                               // SHIFT: BARS in halves; FM RATIO continuous
    // Issue #98: the track's takes, for REC / KEEP into A and B. A REC take
    // running (into either sound: both REC tiles stop it), the sound it goes
    // into and its seconds; the KEEP armed (its bars, 0: none) and the sound
    // its last press was for; which KEEP lengths fit the 30 s at the tempo.
    bool recording = false;
    engine::SoundSlot rec_into = engine::SoundSlot::b;
    double rec_seconds = 0.0;
    std::uint32_t keep_armed_bars = 0;
    engine::SoundSlot keep_into = engine::SoundSlot::b;
    std::array<bool, 3> keep_fits{true, true, true};
    // Issue #152: the envelope view the switch shows.
    EnvView env = EnvView::amp;
};

// Issue #169: what the sound the controls edit is, for the layout: a
// sample (the sample's controls) or an oscillator (the wave, OCT, cents and
// FREE in their places), and which sound (OCT and cents are per sound).
struct ShapeSoundView {
    bool osc = false;
    engine::SoundSlot target = engine::SoundSlot::a;
    friend bool operator==(const ShapeSoundView&, const ShapeSoundView&) = default;
};
// The view of `zone` with the controls on `target` (B only when it has one).
[[nodiscard]] ShapeSoundView shape_sound_view(const engine::SamplerZone& zone, engine::SoundSlot target) noexcept;

// Issue #152: whether a control belongs to the envelope view `env` (the
// amp's A / D / S / R only in AMP; the filter's and VEL only in FILTER;
// every other control in both; issue #171: the FM envelope's and its VEL
// only in FM). Issue #169: and to the sound's view (the
// sample's TIME, ROOT, loop and X-Fade only for a sample; the wave, OCT,
// cents and FREE only for an oscillator, OCT and cents of its own sound).
[[nodiscard]] bool shape_ctl_in_view(ShapeCtl ctl, EnvView env, ShapeSoundView sound = {}) noexcept;
// The amp tile a filter or FM tile takes the place of (filter_attack:
// attack; fm_vel: filter_vel),
// the sample control an oscillator's takes the place of (a_oct:
// time_value); none for the others.
[[nodiscard]] std::optional<ShapeCtl> shape_ctl_place_of(ShapeCtl ctl) noexcept;

// Issue #169 (ADR 0191): the zone with `slot` an oscillator (SINE, OCT 0,
// 0 cents, phase 0): its sample, shape, loop and root cleared; the rest of
// the zone stays. A sound already an oscillator stays as it is.
[[nodiscard]] engine::SamplerZone with_osc(const engine::SamplerZone& zone, engine::SoundSlot slot);
// The waves the picker offers, in its order, and their names.
inline constexpr std::array<engine::OscWave, 5> osc_waves{engine::OscWave::sine, engine::OscWave::triangle,
                                                          engine::OscWave::saw, engine::OscWave::square,
                                                          engine::OscWave::noise};
// "SINE", "TRI", "SAW", "SQR", "NOISE"; "" for none.
[[nodiscard]] std::string_view osc_wave_name(engine::OscWave wave) noexcept;
// The picker's index of a wave (0 for none).
[[nodiscard]] int osc_wave_index(engine::OscWave wave) noexcept;
// The oscillator readout's lines: "SAW  PHASE 0" (or "FREE"), "C3 = 523.25 HZ",
// "SHIFT +12.00 ST"; empty for a sample.
[[nodiscard]] std::array<std::string, 3> osc_readouts(const engine::OscSettings& osc);

// What one control shows.
struct ShapeCtlState {
    float value = 0.0f;   // tiles and sliders
    int index = 0;        // choices
    bool on = false;      // on squares
    bool active = false;  // a tap button selected (SET ROOT armed)
    bool dim = false;     // 40%: its section is off (tape, filter)
    std::string reason;   // unavailable (dotted, crossed out): "NO SOURCE", "NO B", "GIVEN"
    std::string struck;   // crossed out but tappable: "P-P NEEDS LOOP"
    std::string text;     // a tap button's word; a display's lines ('\n')
    friend bool operator==(const ShapeCtlState&, const ShapeCtlState&) = default;
};
using ShapeCtlStates = std::array<ShapeCtlState, shape_ctl_count>;

using ShapeKeys = std::array<ViewModel::ShapeKey, 2>;

// Everything the controls show for `zone` (the selected track's), the keys
// of its sounds, the context and the selected track's playheads (tape left).
[[nodiscard]] ShapeCtlStates shape_ctl_states(const engine::SamplerZone& zone, const ShapeKeys& keys,
                                              const ShapeCtlContext& context, const std::vector<Playhead>& heads = {});

// The zone with a tile / slider set to `value` (in its ValueSpec's units).
// TIME: BARS round to whole bars (SHIFT: halves) and take the song's tempo;
// A, D, R and Rewind at their minimum are 0. Controls that are not knobs,
// and ROOT's Fine (the engine's), leave the zone as it is.
[[nodiscard]] engine::SamplerZone set_shape_value(const engine::SamplerZone& zone, ShapeCtl ctl, float value,
                                                  const ShapeCtlContext& context);
// The zone with a choice set. TIME's mode keeps the sound as it is: the new
// mode's value is the current duration or speed (BARS at the song's tempo),
// so only the way it is set changes (and with it the snap, 0111).
[[nodiscard]] engine::SamplerZone set_shape_choice(const engine::SamplerZone& zone, ShapeCtl ctl, int index,
                                                   const ShapeCtlContext& context);
// The zone with an on square set. The loop, turned on for the first time,
// goes on the last bar of S..E (engine::default_loop on the sound's snap);
// turned on again it keeps its points.
[[nodiscard]] engine::SamplerZone set_shape_on(const engine::SamplerZone& zone, ShapeCtl ctl, bool on,
                                               const ShapeCtlContext& context);

// The three TIME readouts of a sound: "SPEED 1.500 X", "2.67 S  1.33 BARS",
// "PITCH +7.02 ST" (empty for a sound without a source).
[[nodiscard]] std::array<std::string, 3> time_readouts(const ShapeSound& sound);

// Tape left per sounding note (ADR 0025): the note's name and the share of
// the tape it has left (0-1), in the round's order.
struct TapeLeft {
    std::string note;
    float fraction = 0.0f;
    friend bool operator==(const TapeLeft&, const TapeLeft&) = default;
};
[[nodiscard]] std::vector<TapeLeft> tape_left(const std::vector<Playhead>& heads, const engine::TapeLength& tape);

// SHAPE's header root, of the sound the controls edit: "ROOT A3 +06 CT
// (DETECTED)" from the engine's key; a sound without a source (the engine's
// own test tone) shows the zone's root, "ROOT A3 +00 CT (GIVEN)". With B,
// prefixed "A " or "B ". Empty with no sound. An oscillator (issue #169)
// has no root: "OSC SAW  OCT +1  -05 CT".
[[nodiscard]] std::string shape_root_text(const engine::SamplerZone& zone, const ShapeKeys& keys,
                                          engine::SoundSlot sound);

// ---------------------------------------------------------------------------
// Layout

namespace shape_ctl {
inline constexpr int label_h = 18;            // the label line (0102)
inline constexpr int row_h = label_h + 44;    // a row of 44 px targets
inline constexpr int row_gap = 6;
inline constexpr int top = 4;                 // above the first row
inline constexpr int item_gap = 6;
inline constexpr int section_gap = 18;
inline constexpr int page_w = 56;             // the page button
} // namespace shape_ctl

// The height of `rows` rows of controls.
[[nodiscard]] constexpr int shape_controls_height(int rows) noexcept
{
    return rows <= 0 ? 0 : shape_ctl::top + rows * shape_ctl::row_h + (rows - 1) * shape_ctl::row_gap;
}
// The rows every section needs at `width`, on one page.
[[nodiscard]] int shape_control_rows(int width) noexcept;

struct ShapeControlsLayout {
    std::array<Rect, shape_ctl_count> rects{}; // on this page; empty when not shown
    std::array<bool, shape_ctl_count> shown{};
    int rows = 0;      // rows shown
    int pages = 1;
    int page = 0;      // clamped
    Rect page_button;  // empty with one page
};
// The controls in `area` (ShapeLayout::controls), on `page`. `env` (issue
// #152) picks which envelope tiles are shown; the places are the same in
// both views, so the switch never moves another control.
// Issue #169: `sound` picks the sample's or the oscillator's controls, in
// the same places.
[[nodiscard]] ShapeControlsLayout layout_shape_controls(const Rect& area, int page, EnvView env = EnvView::amp,
                                                        ShapeSoundView sound = {});

// ---------------------------------------------------------------------------
// MIDI learn (0104, 0107: app actions in the mapping; issue #83 adds value
// actions for the knobs and the wave's handles)

inline constexpr std::string_view shape_page_action = "shape_page";
// Issue #97: the wave's zoom and scroll, value actions on the sound the
// controls edit (Sound A / B): 0 the whole sound .. 1 the closest; the
// scroll from the start to the end.
inline constexpr std::string_view shape_zoom_action = "shape_zoom";
inline constexpr std::string_view shape_scroll_action = "shape_scroll";

// "shape_cutoff", "shape_time_mode"...
[[nodiscard]] std::string shape_action_name(ShapeCtl ctl);
// A wave handle: "shape_a_start", "shape_b_loop_end". The envelope's
// handles are the A, D and R knobs' of the view ("shape_attack"...; FILTER:
// "shape_filter_attack"..., issue #152).
[[nodiscard]] std::string shape_handle_action_name(Handle handle, engine::SoundSlot slot,
                                                   EnvView env = EnvView::amp);

struct ShapeAction {
    std::optional<ShapeCtl> ctl;
    Handle handle = Handle::none;     // with slot: a wave handle (S, E, L)
    engine::SoundSlot slot = engine::SoundSlot::a;
    bool page = false;                // the page button
    enum class View : std::uint8_t { none, zoom, scroll };
    View view = View::none;           // issue #97: the wave's zoom or scroll
    friend bool operator==(const ShapeAction&, const ShapeAction&) = default;
};
[[nodiscard]] std::optional<ShapeAction> parse_shape_action(std::string_view name);
// True for a knob or a wave handle: learned as a value action (a CC sets
// it, every move); the rest are presses.
[[nodiscard]] bool is_shape_value_action(std::string_view name);

// A wave handle set from a value action (0-1 across the whole sound),
// free (ADR 0126).
[[nodiscard]] engine::SamplerZone set_shape_handle(const engine::SamplerZone& zone, Handle handle,
                                                   engine::SoundSlot slot, float normal);
// Issue #131: where a wave handle (S, E, L) is, 0-1 across the whole sound
// (set_shape_handle's inverse); none without that sound or for another handle.
[[nodiscard]] std::optional<float> shape_handle_normal(const engine::SamplerZone& zone, Handle handle,
                                                       engine::SoundSlot slot);

} // namespace pun::ui
