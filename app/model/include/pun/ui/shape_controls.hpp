// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SHAPE's controls (issue #83; ADR 0025, 0026, 0029, 0033, 0034, 0037, 0042,
// 0046, 0047, 0049, 0050, 0051, 0055, 0057, 0111): the plain part, unit
// tested without a window. The app's ShapeControls (app/src/ui/Shape) draws
// them with the 0102 primitives under the waveform.
//
// - The controls: which sound the per-sound ones edit (A / B), TIME (SPEED,
//   BARS or S, its value and the three readouts), ROOT (- / + / Fine / SET
//   ROOT), direction (FWD / REV / P-P, struck "P-P NEEDS LOOP" without the
//   loop; on a SPEECH sound a FWD / REV toggle, issue #408), the loop (on,
//   X-Fade), the envelope (AMP | FILTER; A, D, S, R; FILTER adds VEL: issue
//   #152, ADR 0174; FM its own: issue #171), the tape (on, Length, Rewind,
//   RESTART / RESUME, tape left per note), the filter (type, Cutoff, Reso,
//   Env), a new A (REC A, KEEP A 1 / 2 / 4, LOAD A;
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
// - Panel knobs (issue #237, ADR 0275, 0277): the groups (PITCH, LOOP, ENV,
//   WARP, TAPE, FILTER, FM, A/B) and the waves as panels for the knobs;
//   issue #241 (ADR 0279): with their choices and ON squares.
//
// Message thread only.

#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

enum class ShapeCtl : std::uint8_t {
    sound,        // choice A / B: the sound TIME, ROOT and the loop edit
    // Issue #185 (ADR 0209): PLAY KEYS / SLICES, per sound (the one shown),
    // after Sound; hidden for an oscillator.
    play,
    time_mode,    // choice SPEED / BARS / S
    time_value,   // tile: the speed, the bars or the seconds
    // Issue #297 (ADR 0340, 0342): VARI, the track's live speed (the
    // engine's, not the zone's; the same for A and B). Shown for every kind
    // of sound: a sample (KEYS and SLICES), a keymap, an oscillator.
    vari,         // tile: x0.25..x4, "1.00X", x1 in the centre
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
    envelope,     // choice AMP / FILTER / FM / PITCH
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
    cutoff_mode,  // choice HZ / KEY (issue #440, ADR 0462): Cutoff in Hz, or semitones from the note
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
    // Issue #174 (ADR 0200): TEMPO FROM LOOP. A tap opens the tempo strip
    // ("2 BARS = 96.40 BPM", ÷2, ×2, SET, CANCEL); hidden for an oscillator.
    tempo,
    // Issue #182 (ADR 0208): SOUNDS..., after OSC A: the factory sounds picker.
    sounds,
    // Issue #185 (ADR 0209): SLICES' controls, only while the sound shown is
    // in SLICES, in the places of what SLICES doesn't use (the root is
    // ignored, the loop off): the TIME readouts' place holds the slice count
    // and TO CLIP (issue #455, ADR 0481: no UNDO of its own; the set's keys);
    // ROOT's MODE, SENS / PARTS / GRID (by MODE) and SLICE; the loop's CHOKE
    // and ONE-SHOT.
    // Issue #186: SLICE TO CLIP (its label line "Slices" over "TO CLIP") in
    // the count's place, 0217's display: the header has the count and keys.
    slice_to_clip,  // tap TO CLIP: a new clip replaying the slices
    slice_mode,     // choice TRANSIENTS / EQUAL / GRID (spans ROOT's - and +)
    slice_sens,     // tile SENS 0-100% (TRANSIENTS)
    slice_parts,    // choice 4 / 8 / 16 / 32 (EQUAL)
    slice_grid,     // choice 1/4 / 1/8 / 1/16 (GRID)
    slice_run,      // tap SLICE: detects and replaces the markers
    slice_choke,    // on square: a new slice cuts the one playing
    slice_one_shot, // on square: a slice plays to its end
    // Issue #189 (ADR 0209, 0216): KEEP PITCH, only while the sound shown is
    // a sample in BARS, in TEMPO's place (BARS fits the sound to the tempo,
    // so a tempo from the sound gives back the one it was set at). A tap
    // ("Pitch" over "KEEP"), lit while on: off is tape-style.
    keep_pitch,
    // Issue #191 (ADR 0209, 0218): WARP's edit view, for a sample in BARS with
    // KEEP PITCH. WARP (44 px, "Warp" over "EDIT", lit while on) is a section of
    // its own after the new A's, in the room left at the start of the tape's
    // row (1280's third row was 816 px of 878). On, its strip covers the rest
    // of that row: the markers' count, SENS, AUTO WARP and CLEAR (issue #455,
    // ADR 0481: no UNDO of its own; the set's keys).
    warp,
    warp_count, // display: "12 MARKERS" over "2 UNUSED"
    warp_sens,  // tile SENS 0-100% (AUTO WARP's; the view's)
    warp_auto,  // tap AUTO WARP: detects and replaces the markers
    warp_clear, // tap CLEAR: no markers
    // Issue #194 (ADR 0223): SAVE SOUND, after SOUNDS...: names the track's
    // sound and saves it as a .punk3sound ("Save" over "SOUND", 44 px).
    save_sound,
    // Issue #295 (ADR 0337, 0338): CHANNELS, a choice STEREO / L / R / MONO
    // of the sound the controls edit (its shape's), a section of its own
    // before WARP; shown only for a stereo sample (an oscillator, a keymap
    // and a mono sample have none).
    channels,
    // Issue #334 (ADR 0367, 0377): the pitch envelope of the track's sound
    // (A and B together), for every kind of sound. Issue #358 (ADR 0378): the
    // envelope switch's PITCH view, in Attack's and Decay's places.
    pitch_env,    // tile: PITCH -48..+48 semitones, whole; 0 reads OFF
    pitch_decay,  // tile: P.DECAY 1 ms..2 s, "100 MS", "1.20 S"
    // Issue #353 (ADR 0374): a SPEECH sound's. Issue #421 (ADR 0434): on
    // rows of their own (layout_shape_controls): the first SOUND, MODE,
    // WORDS, DIRECTION, RATE, BLEND, OCT, CENTS, VARI; the second in groups,
    // PITCH MOVEMENT (CORRECT, VIBRATO, VIB RATE, VIB DELAY, DRIFT, SCOOP),
    // VOICE COLOUR (EARLY, BRIGHT, BREATH) and ROBOT (CARRIER, BANDS, SHIFT).
    // The TEXT, VOICE and LANGUAGE are over the wave's place (speech_panel.hpp).
    speech_mode,    // choice TUNE / ROBOT / WORLD (issue #420)
    speech_carrier, // display: ROBOT's sound, "A", "B" or "SAW"
    speech_rate,    // tile: 80..450 words a minute
    speech_correct, // tile: TUNE, 0..1000 ms; 1000 reads OFF, at the bottom (issue #405)
    speech_bands,   // tile: ROBOT, 8..32
    speech_shift,   // tile: ROBOT, -12..+12 semitones
    speech_blend,   // tile: every MODE, 0-100% (issue #422)
    speech_words,   // choice SYLLABLES / PHRASE / PHRASE LOOP (issue #409)
    // Issue #413 (ADR 0433): TUNE's pitch movement, per sound.
    speech_vibrato,   // tile: 0-100 cents
    speech_vib_rate,  // tile: 3-8 Hz
    speech_vib_delay, // tile: 0-1000 ms
    speech_drift,     // tile: 0-20 cents
    speech_scoop,     // tile: 0-300 ms
    // Issue #417 (ADR 0433): VOICE COLOUR, per sound.
    speech_bright, // tile: 0-100 %
    speech_breath, // tile: 0-100 %
    speech_early,  // tile: 0-100 % (issue #416); "CLIPS ONLY" under its value
    // Issue #436 (ADR 0458): REMOVE B, the two-step delete with its word
    // (the app's DeleteButton), after OSC B; laid out and shown only while
    // the track has a B (ShapeSoundView::b). Confirmed: without_b.
    remove_b,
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
// Issue #174 (ADR 0200, 0202): tempo, TEMPO alone (46 px), after the play
// row: at 1920 it ends the first row (beside TIME, ROOT and the play row),
// at 1280 it starts the second, under TIME (878 px of 878).
// Issue #191: warp, WARP alone (44 px), before the tape: at 1280 it starts
// the third row (878 px of 878), at 1920 it follows the new A.
// Issue #295: channels, CHANNELS alone (64 px), before WARP: at 1280 it
// starts the third row (the tape's controls narrower: 878 px of 878), at
// 1920 it follows the new A (the second row 1318 px of 1420).
// Issue #421 (ADR 0434): SPEECH's rows, laid out only for a SPEECH sound (the
// sample's flow skips them): speech the first row's own controls (with
// SOUND, DIRECTION, OCT, CENTS and VARI from the sample's sections), then
// the second row's three groups.
enum class CtlSection : std::uint8_t {
    time, root, play, tempo, env, new_a, channels, warp, tape, filter, fm, ab,
    speech, speech_move, speech_colour, speech_robot,
    count
};
[[nodiscard]] constexpr bool is_speech_section(CtlSection s) noexcept
{
    return s == CtlSection::speech || s == CtlSection::speech_move || s == CtlSection::speech_colour ||
           s == CtlSection::speech_robot;
}

struct ShapeCtlSpec {
    ShapeCtl id = ShapeCtl::sound;
    CtlKind kind = CtlKind::tile;
    CtlSection section = CtlSection::time;
    int width = 72;          // px; every control is label_h + 44 tall
    std::string_view label;  // Title Case (0102)
    std::string_view name;   // MIDI learn's app action: "shape_" + this
};
[[nodiscard]] const ShapeCtlSpec& shape_ctl_spec(ShapeCtl ctl) noexcept;
// Issue #455 (set-wide UNDO, ADR 0477): the step a control's edit makes:
// its label, the learn name in capitals ("CUTOFF 02", "AMP ATTACK 02"; with
// the sound for a control that edits one: "CROSSFADE 02 A"), and its merge
// key (a knob's run, per track, sound and control; 0 for choices, ON
// squares and taps, which never merge).
[[nodiscard]] UndoTag shape_undo_tag(ShapeCtl ctl, std::size_t track, engine::SoundSlot target);
// A wave handle's, dragged or by a CC: "START 02 A", "ATTACK 02", keyed per
// track, sound and handle.
[[nodiscard]] UndoTag shape_handle_undo_tag(Handle handle, std::size_t track, engine::SoundSlot slot);
// The choices of a choice tile ("A", "B"; "SPEED", "BARS", "S"; ...).
[[nodiscard]] std::vector<std::string> shape_ctl_choices(ShapeCtl ctl);
// The range of a tile or slider. TIME's depends on the time mode.
[[nodiscard]] ValueSpec shape_ctl_value_spec(ShapeCtl ctl, engine::TimeMode mode = engine::TimeMode::speed);
// Issue #440 (ADR 0462): Cutoff's range in HZ (shape_ctl_value_spec's) or
// in KEY: -48..+48 semitones from the note, "+12 ST", 0 in the centre.
[[nodiscard]] ValueSpec shape_cutoff_value_spec(bool key);
// Issue #171: a tile's readout where format_value would not say it: FM
// RATIO "×3.5" ("×3.47" off a step; padded to one width), AMOUNT 0 "OFF".
// None for the others.
// Issue #292 (ADR 0335): TIME in BARS (`mode`), shape_bars_text's.
// Issue #334: PITCH "+24 ST" ("   OFF" at 0), P.DECAY "2.5 MS", " 80 MS",
// "100 MS", "1.20 S" (one width).
[[nodiscard]] std::optional<std::string> shape_ctl_value_text(ShapeCtl ctl, float value,
                                                              engine::TimeMode mode = engine::TimeMode::speed);
// Issue #292 (ADR 0335): BARS' stops, 1/16, 1/8, 1/4, 1/2 BAR, then 1, 2,
// 3 ... 64 BARS. The stop nearest `bars` (below 1 nearest on a log scale);
// `fine` (SHIFT) adds the halves above 1 (1.5, 2.5 ...), the same fractions
// below.
inline constexpr double shape_min_bars = 1.0 / 16.0;
inline constexpr double shape_max_bars = 64.0;
[[nodiscard]] double shape_bars_stop(double bars, bool fine) noexcept;
// "1/4 BAR", "1/2 BAR", "1 BAR", "2 BARS", "1.5 BARS"; off the stops a
// decimal ("3.75 BARS").
[[nodiscard]] std::string shape_bars_text(double bars);
// FM RATIO's step (0.5): a drag, a CC or a free knob lands on it; SHIFT
// (ShapeCtlContext::fine, a fine drag) sets it continuously.
inline constexpr double fm_ratio_step = 0.5;
// Issue #297: a VARI from a drag or a knob, clamped; x1 exactly within a
// hundredth of a cent or so (a reset through the curve: at x1 the engine
// plays bit for bit as without VARI). NaN: x1.
[[nodiscard]] float shape_vari(float value) noexcept;
// VARI from a learned CC or a panel knob (0-1). 7 bits have no middle step:
// both 63 and 64 are the centre, so a learned knob can reach x1.
[[nodiscard]] float shape_vari_of_cc(float normal) noexcept;
// TIME's label: "Speed", "Bars", "Seconds".
[[nodiscard]] std::string_view time_label(engine::TimeMode mode) noexcept;

// What the controls act in.
struct ShapeCtlContext {
    engine::SoundSlot target = engine::SoundSlot::a; // the sound TIME, ROOT and the loop edit
    double tempo_bpm = 120.0;                        // the song's, now: a duration in BARS is set at it
    std::uint32_t beats_per_bar = 4;
    bool fine = false;                               // SHIFT: BARS in halves; FM RATIO continuous
    float vari = 1.0f;                               // issue #297: the track's VARI, as set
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
    // Issue #185: SLICE's MODE, SENS, PARTS and GRID (the view's, not the
    // set's); a detection running. Issue #455 (ADR 0481): no UNDO of its own.
    engine::SliceSettings slice{};
    bool slice_busy = false;
    // Issue #189: the sound the controls edit is waiting for its stretched
    // copy (Engine::ShapeStatus::stretching; it plays tape-style meanwhile),
    // and how far the copy is, 0-1.
    bool stretching = false;
    double stretch_progress = 0.0;
    // Issue #191: the WARP view on (for the sound shown), AUTO WARP running,
    // AUTO WARP's SENS (0-1). Issue #455 (ADR 0481): no UNDO of their own.
    bool warp_edit = false;
    bool warp_busy = false;
    double warp_sens = 0.5;
    // Issue #353: the RATE being turned, published after a pause (0: the zone's).
    int speech_rate = 0;
};

// Issue #169: what the sound the controls edit is, for the layout: a
// sample (the sample's controls) or an oscillator (the wave, OCT, cents and
// FREE in their places), and which sound (OCT and cents are per sound).
struct ShapeSoundView {
    bool osc = false;
    engine::SoundSlot target = engine::SoundSlot::a;
    // Issue #185: a sample in SLICES (SLICES' controls in the places of the
    // root's, the loop's and the readouts), and SLICE's MODE (SENS, PARTS or
    // GRID in Fine's place).
    bool slices = false;
    engine::SliceMode slice_mode = engine::SliceMode::transients;
    // Issue #189: a sample in BARS (KEEP PITCH in TEMPO's place).
    bool bars = false;
    // Issue #191: warp applies (a sample in BARS with KEEP PITCH), and the
    // WARP view is on (its strip shown, covering the rest of its row).
    bool warp = false;
    bool warp_edit = false;
    // Issue #199 (ADR 0223, 0228): a KEYMAP (read-only until the keymap
    // editor, #201): what a zone has of its own (TIME, ROOT, the loop, PLAY /
    // SLICES, TEMPO, KEEP PITCH, WARP) is hidden; the envelopes, the filter,
    // FM, the direction, A/B and the tape stay.
    bool keymap = false;
    // Issue #295 (ADR 0337): a stereo sample (CHANNELS shown).
    bool stereo = false;
    // Issue #353: SPEECH (the oscillator wins over it, it wins over a keymap).
    bool speech = false;
    // Issue #436 (ADR 0458): the track has a B (REMOVE B laid out and shown).
    bool b = false;
    // Issue #447 (amends ADR 0466 items 7, 8): the Sound toggle is on B and
    // there is no B. `target` stays A (nothing of B's to edit) and the kind
    // flags are all off: the edited lane is B's empty one, its row B's,
    // SOURCE B's ghost.
    bool empty_b = false;
    friend bool operator==(const ShapeSoundView&, const ShapeSoundView&) = default;
};
// The view of `zone` with the controls on `target` (B only when it has one;
// on B without one, `empty_b`).
// Issue #191: `warp_edit`, the WARP view wanted (on only where warp applies).
[[nodiscard]] ShapeSoundView shape_sound_view(const engine::SamplerZone& zone, engine::SoundSlot target,
                                              engine::SliceMode slice_mode = engine::SliceMode::transients,
                                              bool warp_edit = false) noexcept;

// Issue #152: whether a control belongs to the envelope view `env` (the
// amp's A / D / S / R only in AMP; the filter's and VEL only in FILTER;
// every other control in both; issue #171: the FM envelope's and its VEL
// only in FM; issue #358: PITCH and P.DECAY only in PITCH). Issue #169: and to the sound's view (the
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
// Issue #353: the zone with `slot` a SPEECH sound in the default voice with
// no words yet: its sample, shape, loop and root cleared; the rest of the
// zone stays. A SPEECH sound stays as it is. Issue #418: its controls the
// default voice's kind's (speech_kind_controls).
[[nodiscard]] engine::SamplerZone with_speech(const engine::SamplerZone& zone, engine::SoundSlot slot);
// Issue #436 (ADR 0458): the zone without its B: B's own settings (its
// sample, source, S/E, loop, slices, oscillator, keymap, SPEECH and its
// controls) gone; the shared ones (envelopes, filter, FM, tape, A/B's
// balance and B offset) kept, so a new B starts from them.
[[nodiscard]] engine::SamplerZone without_b(const engine::SamplerZone& zone);

// Issue #418 (ADR 0433 decision 8): a SPEECH voice's kind, and the movement
// settings each kind starts with. CLASSIC as sing-lab's D (CORRECT 40 ms,
// VIBRATO 35 CT at 5.5 Hz from 250 ms, DRIFT 4 CT, SCOOP 50 ms; no EARLY,
// BRIGHT or BREATH); NEURAL the same, plus EARLY, BRIGHT and BREATH at 50 %.
// The kind controls: CORRECT, VIBRATO, VIB RATE, VIB DELAY, DRIFT, SCOOP,
// EARLY, BRIGHT, BREATH (not BLEND, BANDS, SHIFT, RATE, OCT, cents).
enum class SpeechVoiceKind : std::uint8_t { classic, neural };
// NEURAL: an id "neural/..."; any other (CLASSIC's, "classic", "") CLASSIC.
[[nodiscard]] SpeechVoiceKind speech_voice_kind(std::string_view voice) noexcept;
// `kind`'s movement settings; the other fields SpeechControls' own defaults.
[[nodiscard]] engine::SpeechControls speech_kind_controls(SpeechVoiceKind kind) noexcept;
// One of the kind controls.
[[nodiscard]] bool speech_kind_ctl(ShapeCtl ctl) noexcept;
// The voice changed from a `from` voice to a `to` one: each kind control the
// player hasn't touched, i.e. still at `from`'s setting, takes `to`'s. A
// touched one stays. The same kind: nothing changes.
void move_speech_kind(engine::SpeechControls& controls, SpeechVoiceKind from, SpeechVoiceKind to) noexcept;
// A SPEECH control's range, its default (a double-click's) a kind control's
// for `kind`; shape_ctl_value_spec's for the others.
[[nodiscard]] ValueSpec speech_ctl_value_spec(ShapeCtl ctl, SpeechVoiceKind kind);
// The sound singing for `slot`'s SPEECH in ROBOT: the track's other sound,
// "A" or "B"; "SAW" when that is empty or SPEECH too. "" for no SPEECH.
[[nodiscard]] std::string_view speech_carrier(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;
// The waves the picker offers, in its order, and their names.
inline constexpr std::array<engine::OscWave, 5> osc_waves{engine::OscWave::sine, engine::OscWave::triangle,
                                                          engine::OscWave::saw, engine::OscWave::square,
                                                          engine::OscWave::noise};
// "SINE", "TRI", "SAW", "SQR", "NOISE"; "" for none.
[[nodiscard]] std::string_view osc_wave_name(engine::OscWave wave) noexcept;
// Issue #295 (ADR 0337): CHANNELS' choices, in their order (a tap, or a
// press of its learned control, steps to the next): STEREO, L, R, MONO.
inline constexpr std::array<engine::SoundChannels, 4> sound_channel_choices{
    engine::SoundChannels::stereo, engine::SoundChannels::left, engine::SoundChannels::right,
    engine::SoundChannels::mono};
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
    // Issue #358 (ADR 0378): the envelope switch's small mark: a pitch
    // envelope is on while another view is open.
    bool mark = false;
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
// Issue #189: also KEEP PITCH (a tap in the app: the zone with it `on`).
[[nodiscard]] engine::SamplerZone set_shape_on(const engine::SamplerZone& zone, ShapeCtl ctl, bool on,
                                               const ShapeCtlContext& context);

// The three TIME readouts of a sound: "SPEED 1.500 X", "2.67 S  1.33 BARS",
// "PITCH +7.02 ST" (empty for a sound without a source).
// Issue #189 (ADR 0216): a stretched sound (BARS with KEEP PITCH,
// ShapeReadout::stretch) reads its length's ratio and its pitch kept:
// "STRETCH ×0.800", "2.67 S  1.33 BARS", "PITCH KEPT" ("WARP ×1.000" when
// warped, 0218). While its copy renders (`stretching`, `progress` 0-1) it
// plays tape-style: "STRETCHING… 42%", "STRETCH ×0.800", "TAPE UNTIL DONE".
[[nodiscard]] std::array<std::string, 3> time_readouts(const ShapeSound& sound, bool stretching = false,
                                                       double progress = 0.0);

// ---------------------------------------------------------------------------
// TEMPO FROM LOOP (issue #174, ADR 0200)

// The counts the guess picks from: 1 beat, 2 beats, then 1, 2, 4, 8, 16, 32
// and 64 bars, in the set's metre.
inline constexpr std::size_t tempo_count_n = 9;
// The beats of count `index` at `beats_per_bar` (0 counts as 4).
[[nodiscard]] std::uint32_t tempo_count_beats(std::size_t index, std::uint32_t beats_per_bar) noexcept;
// "1 BEAT", "2 BEATS", "1 BAR", "2 BARS" ... "64 BARS".
[[nodiscard]] std::string tempo_count_name(std::size_t index);
// The guess lands nearest 120 BPM within 70-180.
inline constexpr double tempo_guess_centre = 120.0;
inline constexpr double tempo_guess_low = 70.0;
inline constexpr double tempo_guess_high = 180.0;

// The region of `slot`'s sound, as heard: the loop markers with the loop on,
// else S..E; its source frames at the sound's speed (its time mode's), at
// the root key, in seconds. None for an oscillator, no sound or an empty
// region.
[[nodiscard]] std::optional<double> heard_region_seconds(const engine::SamplerZone& zone, engine::SoundSlot slot);
// The count whose tempo lands nearest 120 within 70-180; else the one
// nearest 120.
[[nodiscard]] std::size_t guess_tempo_count(double seconds, std::uint32_t beats_per_bar) noexcept;

struct TempoFromLoop {
    double seconds = 0.0;          // the region as heard
    std::uint32_t beats_per_bar = 4;
    std::size_t count = 0;         // into the counts
    bool loop = false;             // the region is the loop (else S..E)

    [[nodiscard]] std::uint32_t beats() const noexcept { return tempo_count_beats(count, beats_per_bar); }
    [[nodiscard]] double bpm() const noexcept;
    // Within the top bar's range (20-300, 0070): SET is greyed outside it.
    [[nodiscard]] bool settable() const noexcept;
    [[nodiscard]] bool can_halve() const noexcept { return count > 0; }
    [[nodiscard]] bool can_double() const noexcept { return count + 1 < tempo_count_n; }
    // ÷2 / ×2: the previous / next count (clamped at the ends).
    [[nodiscard]] TempoFromLoop halved() const noexcept;
    [[nodiscard]] TempoFromLoop doubled() const noexcept;
    // "2 BARS = 96.40 BPM".
    [[nodiscard]] std::string text() const;
    friend bool operator==(const TempoFromLoop&, const TempoFromLoop&) = default;
};
// The guess for `slot`'s sound in the metre `beats_per_bar`; none where
// heard_region_seconds has none (an oscillator: the tile is hidden).
[[nodiscard]] std::optional<TempoFromLoop> tempo_from_loop(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                                           std::uint32_t beats_per_bar);

// Tape left per sounding note (ADR 0025): the note's name and the share of
// the tape it has left (0-1), in the round's order. Issue #443: the layers
// of `sound` only, `tape` its tape (engine::tape_of).
struct TapeLeft {
    std::string note;
    float fraction = 0.0f;
    friend bool operator==(const TapeLeft&, const TapeLeft&) = default;
};
[[nodiscard]] std::vector<TapeLeft> tape_left(const std::vector<Playhead>& heads, const engine::TapeLength& tape,
                                              engine::SoundSlot sound = engine::SoundSlot::a);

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
inline constexpr int remove_b_w = 108;        // REMOVE B (issue #436): the bin and its word; armed, halves of 54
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

// Issue #421 (ADR 0434): SPEECH's groups, in their order on the panel knobs.
enum class SpeechHead : std::uint8_t { move, colour, robot, count };
inline constexpr std::size_t speech_head_count = static_cast<std::size_t>(SpeechHead::count);
// "PITCH\nMOVEMENT", "VOICE\nCOLOUR", "ROBOT".
[[nodiscard]] std::string_view speech_head_text(SpeechHead head) noexcept;
// The controls of a group, in their order.
[[nodiscard]] std::span<const ShapeCtl> speech_head_controls(SpeechHead head) noexcept;

// Issue #444 (ADR 0466): a place a control of another kind of sound has, or
// one with nothing for this sound: dashed, its label over it, why inside.
struct ShapeGhost {
    Rect rect;          // the whole cell, its label line included
    std::string label;  // "Loop"; empty: none
    std::string reason; // "NOT FOR SLICES", "NO B"; empty: none
    bool in_band = false; // issue #467: in a lane's band, `rect` is the 44 px key alone (no label line)
    friend bool operator==(const ShapeGhost&, const ShapeGhost&) = default;
};
// A note over free cells: dotted, dim, centred ("NO RECORDING: ...").
struct ShapeCaption {
    Rect rect;
    std::string text;
    friend bool operator==(const ShapeCaption&, const ShapeCaption&) = default;
};
// Where a zone shows: its frame and its legend ("SOURCE  ·  B  ·  SPEECH").
struct ShapeZoneFrame {
    Rect frame;
    std::string legend;
    friend bool operator==(const ShapeZoneFrame&, const ShapeZoneFrame&) = default;
};
// 1280 (ShapeMode::pages): what a page shows.
enum class ShapePage : std::uint8_t { ab, source, track };

struct ShapeControlsLayout {
    ShapeLayout shape; // the block's layout (lanes, strip, zones)
    std::array<Rect, shape_ctl_count> rects{}; // on this page; empty when not shown
    std::array<bool, shape_ctl_count> shown{};
    // Issue #467 (ADR 0491): the controls in a lane's band (lanes, lane):
    // their rects are the 44 px keys alone, no label line; KEEP, SPEECH, B
    // OFFSET and SOUND carry their caption inside (shape_band_caption).
    std::array<bool, shape_ctl_count> in_band{};
    int rows = 0;      // the zones' rows shown (3; a page of a short block fewer)
    int pages = 1;
    int page = 0;      // clamped
    // Pages: the page tiles (A·B, SOURCE, TRACK; three rows), or with fewer
    // rows a page the one button that steps through them.
    std::array<Rect, 3> page_tiles{};
    Rect page_button;
    std::vector<ShapePage> page_kinds; // each page's
    std::vector<int> page_parts;       // each page's part of its zone (its rows / zone_rows)
    std::vector<ShapeGhost> ghosts;
    std::vector<ShapeCaption> captions;
    std::array<ShapeZoneFrame, 2> zones{}; // SOURCE, TRACK (pages: the one shown first)
    // SOURCE's third row, columns 1-10: the tempo, WARP and SLICES strips
    // open here; `strip_free`: nothing else is there (its caption shows).
    Rect strip_row;
    bool strip_free = false;
    // SPEECH's VOICE and LANGUAGE (the speech panel's buttons; issue #456:
    // no UNDO of its own), and a keymap's EDIT KEYMAP and its readout;
    // empty when not shown.
    Rect speech_voice;
    Rect speech_language;
    Rect edit_keymap;
    Rect keymap_readout;
};
// The controls of the SHAPE block `area` (its whole rect: the layout is
// layout_shape's, so the controls sit in the lanes' bands and the zones),
// on `page` (pages only). `env` (issue #152) picks which envelope tiles are
// shown; the places are the same in every view. `sound` (issue #169) picks
// the edited sound's kind: each kind's SOURCE controls have their own cells,
// the cells of the others' are ghosts or captions; the sound rows, the
// direction, the tape and TRACK are in the same places for every kind
// (issue #444, ADR 0466).
[[nodiscard]] ShapeControlsLayout layout_shape_controls(const Rect& area, int page, EnvView env = EnvView::amp,
                                                        ShapeSoundView sound = {});
// Issue #467 (ADR 0491): a control's 44 px target: its rect under the label
// line, or the whole rect in a lane's band. Empty when not shown.
[[nodiscard]] Rect shape_ctl_key(const ShapeControlsLayout& layout, ShapeCtl ctl) noexcept;
// The caption a control carries inside its key in a lane's band: "KEEP"
// (1, 2, 4), "SPEECH" (OSC / SPEECH), "B OFFSET", "SOUND"; empty for REC,
// LOAD and REMOVE B (and every control outside the band).
[[nodiscard]] std::string_view shape_band_caption(ShapeCtl ctl) noexcept;

// Issue #174: the tempo strip, over TEMPO's row from TEMPO to the row's end
// (before the page button): its label line ("Tempo From Loop"), then the
// text and ÷2, ×2, SET, CANCEL (44 px). Empty when TEMPO isn't shown.
namespace tempo_strip {
inline constexpr int text_w = 220;
inline constexpr int halve_w = 52;
inline constexpr int double_w = 52;
inline constexpr int set_w = 64;
inline constexpr int cancel_w = 88;
} // namespace tempo_strip
struct TempoStripLayout {
    Rect strip;
    Rect text;
    Rect halve;
    Rect dbl;
    Rect set;
    Rect cancel;
    [[nodiscard]] bool empty() const noexcept { return strip.empty(); }
};
[[nodiscard]] TempoStripLayout layout_tempo_strip(const ShapeControlsLayout& layout, const Rect& area);
// Issue #353: what OSC A / OSC B offers, over the tile's row and within it:
// the label line ("New Sound A"), then OSC, SPEECH, CANCEL (44 px). Empty
// when the tile isn't shown.
namespace osc_strip {
inline constexpr int osc_w = 64;
inline constexpr int speech_w = 88;
inline constexpr int cancel_w = 80;
} // namespace osc_strip
struct OscStripLayout {
    Rect strip;
    Rect osc;
    Rect speech;
    Rect cancel;
    bool label = true; // its label line; issue #467: none in a lane's band (the strip is the 44 px row)
    [[nodiscard]] bool empty() const noexcept { return strip.empty(); }
};
[[nodiscard]] OscStripLayout layout_osc_strip(const ShapeControlsLayout& layout, const Rect& area, engine::SoundSlot slot);
[[nodiscard]] bool osc_strip_covers(const OscStripLayout& strip, const Rect& r) noexcept;
// True for a control the open strip covers (its rect overlaps the strip).
[[nodiscard]] bool tempo_strip_covers(const TempoStripLayout& strip, const Rect& r) noexcept;

// ---------------------------------------------------------------------------
// Panel knobs (issue #237, ADR 0275, 0276): SHAPE's groups

// A group: the sections SHAPE shows as one cluster. PITCH is TIME and ROOT
// (Sound, Play, Time, Speed / Bars / Seconds, Vari and Fine; an oscillator's
// Wave, Oct, Vari and Cents; a keymap's Sound and Vari; SLICES' Slice Mode and Sens / Parts / Grid in ROOT's
// places), LOOP the play row (Direction, Loop, X-Fade; an oscillator's
// FREE; SLICES' CHOKE, ONE-SHOT), ENV the envelope switch (AMP / FILTER /
// FM / PITCH) and the envelope it shows (A, D, S, R; FILTER and FM add VEL;
// issue #358: PITCH first has Pitch and P.Decay, then the switch), WARP
// its strip's Sens, TAPE (Tape, Length, Rewind, Mode), FILTER (its type,
// Cutoff, Reso, Env), FM (Ratio, Fine, Amount, Feedback), A/B (Balance,
// B Offset). TEMPO and the new A have only buttons (no group). Issue #295:
// CHANNELS joins LOOP (how the sound plays), after X-Fade.
// Issue #421 (ADR 0434): a SPEECH sound's rows as their own groups: SPEECH
// (the first row: Sound, Mode, Words, Direction, Rate, Blend, Oct, Cents,
// Vari), PITCH MOVEMENT, VOICE COLOUR and ROBOT; its PITCH and LOOP have
// nothing left.
enum class ShapeGroup : std::uint8_t {
    pitch, loop, env, warp, tape, filter, fm, ab,
    speech, speech_move, speech_colour, speech_robot,
    count
};
inline constexpr std::size_t shape_group_count = static_cast<std::size_t>(ShapeGroup::count);
[[nodiscard]] std::optional<ShapeGroup> shape_section_group(CtlSection section) noexcept;
// A control's group in the view `sound`: its section's, except on a SPEECH
// sound, where Sound, Direction, Oct, Cents and Vari are SPEECH's.
[[nodiscard]] std::optional<ShapeGroup> shape_ctl_group(ShapeCtl ctl, ShapeSoundView sound) noexcept;
// The panel's id: "shape_pitch", "shape_loop", "shape_env", "shape_warp",
// "shape_tape", "shape_filter", "shape_fm", "shape_ab"; "shape_speech",
// "shape_speech_move", "shape_speech_colour", "shape_speech_robot".
[[nodiscard]] std::string_view shape_group_id(ShapeGroup group) noexcept;
// Issue #241 (ADR 0279): a control's kind on the panel knobs: a tile or a
// slider continuous, a choice a choice of its options, an ON square a
// switch; none for a button (a tap: it acts, or opens a strip or picker)
// or a display.
[[nodiscard]] std::optional<KnobControlKind> shape_knob_kind(ShapeCtl ctl);
// The group's controls for the knobs (tiles, sliders, choices and ON
// squares; issue #241) in the view `env` / `sound`, in reading order (their
// sections' order, then their places left to right); the same on every page.
// Issue #358 (ADR 0378): in the PITCH view Pitch is K1 and P.Decay K2, so
// the envelope switch comes after them (K1 in the other views).
[[nodiscard]] std::vector<ShapeCtl> shape_group_controls(ShapeGroup group, EnvView env, ShapeSoundView sound);
// SHAPE's groups as panels (following the selected track), each group with
// controls for the knobs in the view: its controls' actions and kinds; while
// shown, an area per row the group has controls on (`visible`: on this
// page, not covered by the tempo or WARP strip): the union of those
// controls' rects (labels and gaps included, choices and taps too), 3 px
// out in the gaps; each control's rect (its K tag in the label row; empty
// while it isn't visible). In `layout`'s coordinates.
[[nodiscard]] std::vector<KnobPanel> shape_knob_panels(const ShapeControlsLayout& layout,
                                                       const std::array<bool, shape_ctl_count>& visible, EnvView env,
                                                       ShapeSoundView sound);
inline constexpr int shape_panel_pad = 3;
// A wave as a panel ("shape_wave_a", "shape_wave_b"): its handles' value
// actions, S and E, then the loop's L (start, end) while the loop is on;
// none for a sound that isn't shapeable (an oscillator, a keymap, no source).
[[nodiscard]] std::string shape_wave_panel_id(engine::SoundSlot slot);
[[nodiscard]] std::vector<std::string> shape_wave_knob_controls(const ShapeSound& sound, engine::SoundSlot slot);

// ---------------------------------------------------------------------------
// MIDI learn (0104, 0107: app actions in the mapping; issue #83 adds value
// actions for the knobs and the wave's handles)

inline constexpr std::string_view shape_page_action = "shape_page";
// Issue #97: the wave's zoom and scroll, value actions on the sound the
// controls edit (Sound A / B): 0 the whole sound .. 1 the closest; the
// scroll from the start to the end.
inline constexpr std::string_view shape_zoom_action = "shape_zoom";
inline constexpr std::string_view shape_scroll_action = "shape_scroll";
// Issue #174: the tempo strip's SET, a press ("shape_tempo" is TEMPO's).
// With the strip open it sets the strip's tempo; closed, the guess's.
inline constexpr std::string_view shape_tempo_set_action = "shape_tempo_set";

// Issue #353: SPEECH into A or B at once, a press (OSC A's and OSC B's own
// learned presses, shape_osc_into_a and _b, still make an oscillator at once).
inline constexpr std::string_view shape_speech_into_a_action = "shape_speech_into_a";
inline constexpr std::string_view shape_speech_into_b_action = "shape_speech_into_b";
// The SPEECH panel's, presses: the next voice, the list of languages.
// (Issue #456: its UNDO, shape_speech_undo, is gone: the set's UNDO puts the
// sound before SPEECH back; a mapping that names it no longer resolves.)
inline constexpr std::string_view shape_speech_voice_action = "shape_speech_voice";
inline constexpr std::string_view shape_speech_language_action = "shape_speech_language";

// "shape_cutoff", "shape_time_mode"...
[[nodiscard]] std::string shape_action_name(ShapeCtl ctl);
// A wave handle: "shape_a_start", "shape_b_loop_end". The envelope's
// handles are the A, D and R knobs' of the view ("shape_attack"...; FILTER:
// "shape_filter_attack"..., issue #152). The pitch envelope's one handle is
// P.DECAY's ("shape_pitch_decay"; issue #358), as D, which also carries S,
// is Decay's.
[[nodiscard]] std::string shape_handle_action_name(Handle handle, engine::SoundSlot slot,
                                                   EnvView env = EnvView::amp);

struct ShapeAction {
    std::optional<ShapeCtl> ctl;
    Handle handle = Handle::none;     // with slot: a wave handle (S, E, L)
    engine::SoundSlot slot = engine::SoundSlot::a;
    bool page = false;                // the page button
    enum class View : std::uint8_t { none, zoom, scroll };
    View view = View::none;           // issue #97: the wave's zoom or scroll
    bool tempo_set = false;           // issue #174: the tempo strip's SET
    enum class Speech : std::uint8_t { none, into, voice, language };
    Speech speech = Speech::none;     // issue #353 (into: with slot)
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
