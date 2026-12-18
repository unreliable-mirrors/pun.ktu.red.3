// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/shape_controls.hpp>

#include <pun/engine/loop.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/ui/import_sound.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/warp_edit.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <tuple>

namespace pun::ui {

namespace {

using engine::SoundSlot;

constexpr std::array<ShapeCtlSpec, shape_ctl_count> specs{{
    // Issue #185 (ADR 0209): PLAY (52 px) after Sound. Its 58 px (with the
    // gap) come from Sound (48 -> 44), Time (72 -> 64), its value (80 -> 68),
    // Fine (64 -> 58), SET ROOT (96 -> 80), Loop (48 -> 44) and X-Fade
    // (72 -> 64), so 1280's first row stays 878 px of 878 and 1280 keeps two
    // pages.
    // Issue #297 (ADR 0342): VARI (54 px) after the time's value. Its 60 px
    // (with the gap) come from Time (64 -> 54), its value (68 -> 62), the
    // readouts (154 -> 134), Fine (58 -> 54), SET ROOT (80 -> 70) and X-Fade
    // (64 -> 54): 1280's first row stays 878 px of 878.
    {ShapeCtl::sound, CtlKind::choice, CtlSection::time, 44, "Sound", "sound"},
    {ShapeCtl::play, CtlKind::choice, CtlSection::time, 52, "Play", "play"},
    {ShapeCtl::time_mode, CtlKind::choice, CtlSection::time, 54, "Time", "time_mode"},
    {ShapeCtl::time_value, CtlKind::tile, CtlSection::time, 62, "Speed", "time"},
    {ShapeCtl::vari, CtlKind::tile, CtlSection::time, 54, "Vari", "vari"},
    {ShapeCtl::time_readout, CtlKind::display, CtlSection::time, 134, "", "time_readout"},
    {ShapeCtl::root_down, CtlKind::tap, CtlSection::root, 44, "Root", "root_down"},
    {ShapeCtl::root_up, CtlKind::tap, CtlSection::root, 44, "", "root_up"},
    {ShapeCtl::root_fine, CtlKind::tile, CtlSection::root, 54, "Fine", "root_fine"},
    {ShapeCtl::set_root, CtlKind::tap, CtlSection::root, 70, "", "set_root"},
    {ShapeCtl::direction, CtlKind::choice, CtlSection::play, 72, "Direction", "direction"},
    {ShapeCtl::loop_on, CtlKind::on, CtlSection::play, 44, "Loop", "loop"},
    {ShapeCtl::crossfade, CtlKind::tile, CtlSection::play, 54, "X-Fade", "crossfade"},
    // Issue #194: the envelope 72 -> 66, A, D, R 60 -> 56, S 64 -> 58, VEL
    // 56 -> 52 (with REC A, LOAD A, OSC A and SOUNDS below: SAVE SOUND's 50 px).
    {ShapeCtl::envelope, CtlKind::choice, CtlSection::env, 66, "Envelope", "envelope"},
    {ShapeCtl::attack, CtlKind::tile, CtlSection::env, 56, "Attack", "attack"},
    {ShapeCtl::decay, CtlKind::tile, CtlSection::env, 56, "Decay", "decay"},
    {ShapeCtl::sustain, CtlKind::tile, CtlSection::env, 58, "Sustain", "sustain"},
    {ShapeCtl::release, CtlKind::tile, CtlSection::env, 56, "Release", "release"},
    // Issue #152: in the places of the four above (their widths).
    {ShapeCtl::filter_attack, CtlKind::tile, CtlSection::env, 56, "Attack", "filter_attack"},
    {ShapeCtl::filter_decay, CtlKind::tile, CtlSection::env, 56, "Decay", "filter_decay"},
    {ShapeCtl::filter_sustain, CtlKind::tile, CtlSection::env, 58, "Sustain", "filter_sustain"},
    {ShapeCtl::filter_release, CtlKind::tile, CtlSection::env, 56, "Release", "filter_release"},
    {ShapeCtl::filter_vel, CtlKind::tile, CtlSection::env, 52, "Vel", "filter_vel"},
    // Issue #295: CHANNELS' 82 px (with its section gap) come from the tape's
    // Length (140 -> 116), Rewind (72 -> 64), Mode (96 -> 80) and Tape Left
    // (120 -> 86), so 1280's third row stays 878 px of 878.
    {ShapeCtl::tape_on, CtlKind::on, CtlSection::tape, 48, "Tape", "tape"},
    {ShapeCtl::tape_length, CtlKind::slider, CtlSection::tape, 116, "Length", "tape_length"},
    {ShapeCtl::tape_rewind, CtlKind::tile, CtlSection::tape, 56, "Rewind", "tape_rewind"},
    {ShapeCtl::tape_mode, CtlKind::choice, CtlSection::tape, 74, "Mode", "tape_mode"},
    {ShapeCtl::tape_left, CtlKind::display, CtlSection::tape, 80, "Tape Left", "tape_left"},
    // Issue #440 (ADR 0462): the HZ / KEY switch before Cutoff (the player's call), "Mode", 44 px
    // (square). Its 50 px (with the gap) come from Filter (64 -> 54),
    // Cutoff (80 -> 74), Reso (64 -> 54), Env (72 -> 68) and the tape's Rewind
    // (64 -> 56), Mode (80 -> 74) and Tape Left (86 -> 80), so 1280's third row
    // stays 878 px of 878.
    {ShapeCtl::filter_type, CtlKind::choice, CtlSection::filter, 54, "Filter", "filter"},
    {ShapeCtl::cutoff_mode, CtlKind::choice, CtlSection::filter, 44, "Mode", "cutoff_mode"},
    {ShapeCtl::cutoff, CtlKind::tile, CtlSection::filter, 74, "Cutoff", "cutoff"},
    {ShapeCtl::reso, CtlKind::tile, CtlSection::filter, 54, "Reso", "reso"},
    {ShapeCtl::filter_env, CtlKind::tile, CtlSection::filter, 68, "Env", "filter_env"},
    {ShapeCtl::rec_into_a, CtlKind::tap, CtlSection::new_a, 52, "Rec A", "rec_into_a"}, // issue #182: 80 -> 58; #194: 52
    {ShapeCtl::keep_into_a_1, CtlKind::tap, CtlSection::new_a, 44, "Keep A", "keep_into_a_1"},
    {ShapeCtl::keep_into_a_2, CtlKind::tap, CtlSection::new_a, 44, "", "keep_into_a_2"},
    {ShapeCtl::keep_into_a_4, CtlKind::tap, CtlSection::new_a, 44, "", "keep_into_a_4"},
    // Issue #169: LOAD A 80 -> 58 and LOAD INTO B (116) -> LOAD B (58), so
    // OSC A and OSC B fit and 1280 keeps its two pages (A/B's row: 878 px
    // of 878, as before).
    {ShapeCtl::load_into_a, CtlKind::tap, CtlSection::new_a, 52, "", "load_into_a"}, // issue #194: 58 -> 52
    {ShapeCtl::balance, CtlKind::slider, CtlSection::ab, 126, "A/B", "balance"}, // issue #152: 140 -> 126, 1280 keeps two pages
    {ShapeCtl::b_offset, CtlKind::tile, CtlSection::ab, 72, "B Offset", "b_offset"},
    {ShapeCtl::rec_into_b, CtlKind::tap, CtlSection::ab, 80, "Rec B", "rec_into_b"},
    {ShapeCtl::keep_into_b_1, CtlKind::tap, CtlSection::ab, 44, "Keep B", "keep_into_b_1"},
    {ShapeCtl::keep_into_b_2, CtlKind::tap, CtlSection::ab, 44, "", "keep_into_b_2"},
    {ShapeCtl::keep_into_b_4, CtlKind::tap, CtlSection::ab, 44, "", "keep_into_b_4"},
    {ShapeCtl::load_into_b, CtlKind::tap, CtlSection::ab, 58, "", "load_into_b"},
    // Issue #169 (ADR 0191): the oscillators.
    {ShapeCtl::osc_into_a, CtlKind::tap, CtlSection::new_a, 48, "Speech", "osc_into_a"}, // issue #194: 52 -> 48; #353: OSC or SPEECH
    {ShapeCtl::osc_into_b, CtlKind::tap, CtlSection::ab, 52, "Speech", "osc_into_b"},
    // In the places of time_mode, time_value (x2), time_readout, root_fine
    // (x2) and loop_on (their widths).
    {ShapeCtl::osc_wave, CtlKind::choice, CtlSection::time, 54, "Wave", "osc_wave"},
    {ShapeCtl::a_oct, CtlKind::tile, CtlSection::time, 62, "Oct", "a_oct"},
    {ShapeCtl::b_oct, CtlKind::tile, CtlSection::time, 62, "Oct", "b_oct"},
    {ShapeCtl::osc_readout, CtlKind::display, CtlSection::time, 134, "", "osc_readout"},
    {ShapeCtl::a_cents, CtlKind::tile, CtlSection::root, 54, "Cents", "a_cents"},
    {ShapeCtl::b_cents, CtlKind::tile, CtlSection::root, 54, "Cents", "b_cents"},
    {ShapeCtl::osc_free, CtlKind::on, CtlSection::play, 44, "Free", "osc_free"},
    // Issue #171 (ADR 0192): the FM envelope in the amp's places (VEL in the
    // filter VEL's); the FM row, 298 px, beside A/B at 1280.
    {ShapeCtl::fm_attack, CtlKind::tile, CtlSection::env, 56, "Attack", "fm_attack"},
    {ShapeCtl::fm_decay, CtlKind::tile, CtlSection::env, 56, "Decay", "fm_decay"},
    {ShapeCtl::fm_sustain, CtlKind::tile, CtlSection::env, 58, "Sustain", "fm_sustain"},
    {ShapeCtl::fm_release, CtlKind::tile, CtlSection::env, 56, "Release", "fm_release"},
    {ShapeCtl::fm_vel, CtlKind::tile, CtlSection::env, 52, "Vel", "fm_vel"},
    {ShapeCtl::fm_ratio, CtlKind::tile, CtlSection::fm, 72, "FM Ratio", "fm_ratio"},
    {ShapeCtl::fm_fine, CtlKind::tile, CtlSection::fm, 64, "Fine", "fm_fine"},
    {ShapeCtl::fm_amount, CtlKind::tile, CtlSection::fm, 72, "Amount", "fm_amount"},
    {ShapeCtl::fm_feedback, CtlKind::tile, CtlSection::fm, 72, "Feedback", "fm_feedback"},
    // Issue #174 (ADR 0200, 0202): 46 px, so 1280's second row is 878 of 878.
    {ShapeCtl::tempo, CtlKind::tap, CtlSection::tempo, 46, "Tempo", "tempo"},
    // Issue #182 (ADR 0208): SOUNDS..., after OSC A. Its 64 px come from REC A
    // (80 -> 58), the envelope's A, D and R (72 -> 60) and the envelope
    // choice (78 -> 72), so 1280's second row stays 878 px of 878.
    // Issue #194: 58 -> 52, its label "Load" (beside SAVE SOUND's "Save":
    // "Factory" no longer fits, and the picker gets your own sounds, #195).
    {ShapeCtl::sounds, CtlKind::tap, CtlSection::new_a, 52, "Load", "sounds"},
    // Issue #185 (ADR 0209): SLICES' controls in the places SLICES frees
    // (their widths those places'): the readouts' (TO CLIP, 76, and UNDO,
    // 52), ROOT's (MODE over - and +, SENS / PARTS / GRID in Fine's, SLICE
    // in SET ROOT's) and the loop's (CHOKE in its square's, ONE-SHOT in
    // X-Fade's).
    // Issue #186: SLICE TO CLIP in the count's place.
    {ShapeCtl::slice_to_clip, CtlKind::tap, CtlSection::time, 76, "Slices", "slice_to_clip"},
    {ShapeCtl::slice_undo, CtlKind::tap, CtlSection::time, 52, "", "slice_undo"},
    {ShapeCtl::slice_mode, CtlKind::choice, CtlSection::root, 94, "Slice Mode", "slice_mode"},
    {ShapeCtl::slice_sens, CtlKind::tile, CtlSection::root, 54, "Sens", "slice_sens"},
    {ShapeCtl::slice_parts, CtlKind::choice, CtlSection::root, 54, "Parts", "slice_parts"},
    {ShapeCtl::slice_grid, CtlKind::choice, CtlSection::root, 54, "Grid", "slice_grid"},
    {ShapeCtl::slice_run, CtlKind::tap, CtlSection::root, 70, "", "slice"},
    {ShapeCtl::slice_choke, CtlKind::on, CtlSection::play, 44, "Choke", "choke"},
    {ShapeCtl::slice_one_shot, CtlKind::on, CtlSection::play, 54, "1-Shot", "one_shot"},
    // Issue #189 (ADR 0209): KEEP PITCH in TEMPO's place (46 px), in BARS:
    // "Pitch" over "KEEP", so 1280 keeps its two pages.
    {ShapeCtl::keep_pitch, CtlKind::tap, CtlSection::tempo, 46, "Pitch", "keep_pitch"},
    // Issue #191 (ADR 0209, 0218): WARP, 44 px, a section of its own before
    // the tape (1280's third row: 878 px of 878); its strip's controls in
    // WARP's place (the layout lays them out to its right).
    {ShapeCtl::warp, CtlKind::tap, CtlSection::warp, 44, "Warp", "warp"},
    {ShapeCtl::warp_count, CtlKind::display, CtlSection::warp, 150, "Markers", "warp_count"},
    {ShapeCtl::warp_sens, CtlKind::tile, CtlSection::warp, 58, "Sens", "warp_sens"},
    {ShapeCtl::warp_auto, CtlKind::tap, CtlSection::warp, 104, "", "auto_warp"},
    {ShapeCtl::warp_clear, CtlKind::tap, CtlSection::warp, 64, "", "warp_clear"},
    {ShapeCtl::warp_undo, CtlKind::tap, CtlSection::warp, 64, "", "warp_undo"},
    // Issue #194 (ADR 0223): SAVE SOUND ("Save" over "SOUND"), 44 px, after
    // SOUNDS... (it ends the new A's row; 1280's second row stays 878 of 878).
    {ShapeCtl::save_sound, CtlKind::tap, CtlSection::new_a, 44, "Save", "save_sound"},
    // Issue #295 (ADR 0337): CHANNELS, 64 px ("STEREO" as TIME's "SPEED").
    {ShapeCtl::channels, CtlKind::choice, CtlSection::channels, 64, "Channels", "channels"},
    // Issue #334 (ADR 0367, 0377): the pitch envelope, 56 px each; issue #358
    // (ADR 0378): in Attack's and Decay's places.
    {ShapeCtl::pitch_env, CtlKind::tile, CtlSection::env, 56, "Pitch", "pitch_env"},
    {ShapeCtl::pitch_decay, CtlKind::tile, CtlSection::env, 56, "P.Decay", "pitch_decay"},
    // Issue #353: SPEECH's. Issue #421 (ADR 0434): on SPEECH's own rows
    // (speech_row_one, speech_head_controls). The second row is 870 px with
    // its heads, so it stays one row at 1280 beside the page button (878).
    // VIB RATE and VIB DELAY are wider so their labels aren't cut.
    {ShapeCtl::speech_mode, CtlKind::choice, CtlSection::speech, 64, "Mode", "speech_mode"},
    {ShapeCtl::speech_carrier, CtlKind::display, CtlSection::speech_robot, 54, "Carrier", "speech_carrier"},
    {ShapeCtl::speech_rate, CtlKind::tile, CtlSection::speech, 64, "Rate", "speech_rate"},
    {ShapeCtl::speech_correct, CtlKind::tile, CtlSection::speech_move, 56, "Correct", "speech_correct"},
    {ShapeCtl::speech_bands, CtlKind::tile, CtlSection::speech_robot, 46, "Bands", "speech_bands"},
    {ShapeCtl::speech_shift, CtlKind::tile, CtlSection::speech_robot, 46, "Shift", "speech_shift"},
    {ShapeCtl::speech_blend, CtlKind::tile, CtlSection::speech, 64, "Blend", "speech_blend"},
    {ShapeCtl::speech_words, CtlKind::choice, CtlSection::speech, 112, "Words", "speech_words"},
    // Issue #413: TUNE's pitch movement.
    {ShapeCtl::speech_vibrato, CtlKind::tile, CtlSection::speech_move, 56, "Vibrato", "speech_vibrato"},
    {ShapeCtl::speech_vib_rate, CtlKind::tile, CtlSection::speech_move, 64, "Vib Rate", "speech_vib_rate"},
    {ShapeCtl::speech_vib_delay, CtlKind::tile, CtlSection::speech_move, 72, "Vib Delay", "speech_vib_delay"},
    {ShapeCtl::speech_drift, CtlKind::tile, CtlSection::speech_move, 48, "Drift", "speech_drift"},
    {ShapeCtl::speech_scoop, CtlKind::tile, CtlSection::speech_move, 52, "Scoop", "speech_scoop"},
    // Issue #417: VOICE COLOUR's BRIGHT and BREATH; #416: EARLY first.
    {ShapeCtl::speech_bright, CtlKind::tile, CtlSection::speech_colour, 52, "Bright", "speech_bright"},
    {ShapeCtl::speech_breath, CtlKind::tile, CtlSection::speech_colour, 52, "Breath", "speech_breath"},
    {ShapeCtl::speech_early, CtlKind::tile, CtlSection::speech_colour, 52, "Early", "speech_early"},
    // Issue #436 (ADR 0458): REMOVE B, after OSC B, only with a B: the bin
    // and its word framed whole, wide (armed, cancel and confirm each wider
    // than tall).
    {ShapeCtl::remove_b, CtlKind::tap, CtlSection::ab, shape_ctl::remove_b_w, "", "remove_b"},
}};

// Issue #421 (ADR 0434): SPEECH's first row, left to right, with each
// control's width there (OCT and cents: A's and B's in one place, the one
// edited shown).
struct SpeechPlace {
    ShapeCtl ctl;
    int width;
};
constexpr std::array<SpeechPlace, 11> speech_row_one{{{ShapeCtl::sound, 44},
                                                      {ShapeCtl::speech_mode, 64},
                                                      {ShapeCtl::speech_words, 112},
                                                      {ShapeCtl::direction, 72},
                                                      {ShapeCtl::speech_rate, 64},
                                                      {ShapeCtl::speech_blend, 64},
                                                      {ShapeCtl::a_oct, 56},
                                                      {ShapeCtl::b_oct, 56},
                                                      {ShapeCtl::a_cents, 56},
                                                      {ShapeCtl::b_cents, 56},
                                                      {ShapeCtl::vari, 56}}};
// The second row's groups, each control in its order.
constexpr std::array<ShapeCtl, 6> speech_move_ctls{ShapeCtl::speech_correct,   ShapeCtl::speech_vibrato,
                                                   ShapeCtl::speech_vib_rate,  ShapeCtl::speech_vib_delay,
                                                   ShapeCtl::speech_drift,     ShapeCtl::speech_scoop};
constexpr std::array<ShapeCtl, 3> speech_colour_ctls{ShapeCtl::speech_early, ShapeCtl::speech_bright,
                                                     ShapeCtl::speech_breath};
constexpr std::array<ShapeCtl, 3> speech_robot_ctls{ShapeCtl::speech_carrier, ShapeCtl::speech_bands,
                                                    ShapeCtl::speech_shift};

// A's control and B's in one place: the second shares the first's.
bool speech_twin(ShapeCtl c) noexcept
{
    return c == ShapeCtl::b_oct || c == ShapeCtl::b_cents;
}

// Issue #413: TUNE's pitch movement.
constexpr ShapeCtl speech_movement_ctls[] = {ShapeCtl::speech_vibrato, ShapeCtl::speech_vib_rate,
                                             ShapeCtl::speech_vib_delay, ShapeCtl::speech_drift,
                                             ShapeCtl::speech_scoop, ShapeCtl::speech_bright, // issue #417
                                             ShapeCtl::speech_breath, ShapeCtl::speech_early}; // issue #416

constexpr std::size_t idx(ShapeCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

std::size_t slot_index(SoundSlot s) noexcept
{
    return s == SoundSlot::b ? 1 : 0;
}

// A sound is there: a sample (or its source), or an oscillator (issue #169).
bool has_b(const engine::SamplerZone& zone) noexcept
{
    return zone.b.sample != nullptr || zone.b.source != nullptr || zone.b.osc.on() || zone.b.keymap != nullptr ||
           zone.b.speech != nullptr;
}

bool has_a(const engine::SamplerZone& zone) noexcept
{
    return zone.sample != nullptr || zone.source != nullptr || zone.osc.on() || zone.keymap != nullptr ||
           zone.speech != nullptr;
}

const engine::OscSettings& osc_of(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.b.osc : zone.osc;
}

engine::OscSettings& osc_of(engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.b.osc : zone.osc;
}

// OCT and cents apply: an oscillator's and SPEECH's (issue #353).
bool has_oct(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return (slot == SoundSlot::b ? zone.b.osc : zone.osc).on() || engine::speech_of(zone, slot) != nullptr;
}

engine::SpeechControls& speech_controls_of(engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.b.speech_controls : zone.speech_controls;
}

// The zone with `slot`'s SPEECH settings changed by `change` (its renders
// stay while the voice, the language and the rate do).
template <class Change>
void change_speech(engine::SamplerZone& zone, SoundSlot slot, Change change)
{
    auto& speech = slot == SoundSlot::b ? zone.b.speech : zone.speech;
    if (engine::speech_of(zone, slot) == nullptr) {
        return;
    }
    engine::SpeechSettings s = speech->settings();
    change(s);
    if (!(s == speech->settings())) {
        speech = engine::SpeechSound::with_settings(speech, std::move(s));
    }
}

// Issue #295: the sound's sample (its source, else the playable sample) is
// stereo: CHANNELS chooses what its voices read.
bool stereo_sample(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    const auto& source = slot == SoundSlot::b ? zone.b.source : zone.source;
    const auto& sample = slot == SoundSlot::b ? zone.b.sample : zone.sample;
    const engine::Sample* s = source != nullptr ? source.get() : sample.get();
    return s != nullptr && s->channel_count() == 2;
}

// The filter envelope's tiles, in the amp's places (issue #152).
std::optional<ShapeCtl> filter_twin(ShapeCtl ctl) noexcept
{
    switch (ctl) {
    case ShapeCtl::filter_attack: return ShapeCtl::attack;
    case ShapeCtl::filter_decay: return ShapeCtl::decay;
    case ShapeCtl::filter_sustain: return ShapeCtl::sustain;
    case ShapeCtl::filter_release: return ShapeCtl::release;
    // Issue #171: the FM envelope's too.
    case ShapeCtl::fm_attack: return ShapeCtl::attack;
    case ShapeCtl::fm_decay: return ShapeCtl::decay;
    case ShapeCtl::fm_sustain: return ShapeCtl::sustain;
    case ShapeCtl::fm_release: return ShapeCtl::release;
    default: return std::nullopt;
    }
}

bool is_fm_env(ShapeCtl c) noexcept
{
    return c == ShapeCtl::fm_attack || c == ShapeCtl::fm_decay || c == ShapeCtl::fm_sustain ||
           c == ShapeCtl::fm_release || c == ShapeCtl::fm_vel;
}

std::string pad_left(std::string s, std::size_t width)
{
    // UTF-8: count code points, not bytes (the x sign is two).
    std::size_t n = 0;
    for (const char ch : s) {
        n += (static_cast<unsigned char>(ch) & 0xc0u) != 0x80u ? 1 : 0;
    }
    if (n < width) {
        s.insert(0, width - n, ' ');
    }
    return s;
}

// The sound the per-sound controls edit: B only when there is one.
SoundSlot target_of(const engine::SamplerZone& zone, const ShapeCtlContext& c) noexcept
{
    return c.target == SoundSlot::b && has_b(zone) ? SoundSlot::b : SoundSlot::a;
}

std::string fmt(const char* format, double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

float time_value_of(const engine::SoundShape& shape) noexcept
{
    switch (shape.mode) {
    case engine::TimeMode::speed: return static_cast<float>(shape.speed);
    case engine::TimeMode::bars: return static_cast<float>(shape.bars);
    case engine::TimeMode::seconds: return static_cast<float>(shape.seconds);
    }
    return 1.0f;
}

// A knob at its minimum means 0 for these (no attack, an instant rewind):
// their exponential range cannot reach 0 itself.
bool zero_at_min(ShapeCtl c) noexcept
{
    return c == ShapeCtl::attack || c == ShapeCtl::decay || c == ShapeCtl::release || c == ShapeCtl::tape_rewind ||
           c == ShapeCtl::filter_attack || c == ShapeCtl::filter_decay || c == ShapeCtl::filter_release ||
           c == ShapeCtl::fm_attack || c == ShapeCtl::fm_decay || c == ShapeCtl::fm_release;
}

// A filter tile's amp twin (the same range and curve, 0174).
ShapeCtl amp_twin(ShapeCtl c) noexcept
{
    return filter_twin(c).value_or(c);
}

double knob_seconds(ShapeCtl c, float value)
{
    const auto spec = shape_ctl_value_spec(c);
    if (zero_at_min(c) && value <= spec.min * 1.0001f) {
        return 0.0;
    }
    return static_cast<double>(std::clamp(value, spec.min, spec.max));
}

} // namespace

const ShapeCtlSpec& shape_ctl_spec(ShapeCtl ctl) noexcept
{
    return specs[std::min(idx(ctl), shape_ctl_count - 1)];
}

std::optional<ShapeCtl> shape_ctl_place_of(ShapeCtl ctl) noexcept
{
    if (const auto f = filter_twin(ctl)) {
        return f;
    }
    switch (ctl) {
    // Issue #169: an oscillator's controls in the sample's places.
    case ShapeCtl::osc_wave: return ShapeCtl::time_mode;
    case ShapeCtl::a_oct:
    case ShapeCtl::b_oct: return ShapeCtl::time_value;
    case ShapeCtl::osc_readout: return ShapeCtl::time_readout;
    case ShapeCtl::a_cents:
    case ShapeCtl::b_cents: return ShapeCtl::root_fine;
    case ShapeCtl::osc_free: return ShapeCtl::loop_on;
    case ShapeCtl::fm_vel: return ShapeCtl::filter_vel; // issue #171
    // Issue #358: the PITCH view's two, in the first two.
    case ShapeCtl::pitch_env: return ShapeCtl::attack;
    case ShapeCtl::pitch_decay: return ShapeCtl::decay;
    // Issue #185: SLICES' controls (the layout splits and joins the places
    // of the readouts and of ROOT's - and +).
    case ShapeCtl::slice_to_clip:
    case ShapeCtl::slice_undo: return ShapeCtl::time_readout;
    case ShapeCtl::slice_mode: return ShapeCtl::root_down;
    case ShapeCtl::slice_sens:
    case ShapeCtl::slice_parts:
    case ShapeCtl::slice_grid: return ShapeCtl::root_fine;
    case ShapeCtl::slice_run: return ShapeCtl::set_root;
    case ShapeCtl::slice_choke: return ShapeCtl::loop_on;
    case ShapeCtl::slice_one_shot: return ShapeCtl::crossfade;
    case ShapeCtl::keep_pitch: return ShapeCtl::tempo; // issue #189
    // Issue #191: the WARP strip's controls (laid out to WARP's right).
    case ShapeCtl::warp_count:
    case ShapeCtl::warp_sens:
    case ShapeCtl::warp_auto:
    case ShapeCtl::warp_clear:
    case ShapeCtl::warp_undo: return ShapeCtl::warp;
    default: return std::nullopt;
    }
}

ShapeSoundView shape_sound_view(const engine::SamplerZone& zone, SoundSlot target, engine::SliceMode slice_mode,
                                bool warp_edit) noexcept
{
    const SoundSlot t = target == SoundSlot::b && has_b(zone) ? SoundSlot::b : SoundSlot::a;
    const bool osc = osc_of(zone, t).on();
    const auto& slices = t == SoundSlot::b ? zone.b.slices : zone.slices;
    const auto& shape = t == SoundSlot::b ? zone.b.shape : zone.shape;
    // Issue #199: a keymap (the oscillator wins over one) has no shape,
    // slices or warp of its own.
    const bool keymap = !osc && engine::keymap_of(zone, t) != nullptr;
    const bool speech = !osc && engine::speech_of(zone, t) != nullptr; // issue #353
    const bool sample = !osc && !keymap && !speech;
    const bool warp = sample && sound_warpable(zone, t); // issue #191
    return {osc,  t,    sample && slices.slicing(), slice_mode, sample && shape.mode == engine::TimeMode::bars,
            warp, warp && warp_edit, keymap, sample && stereo_sample(zone, t), speech, has_b(zone)};
}

bool shape_ctl_in_view(ShapeCtl ctl, EnvView env, ShapeSoundView sound) noexcept
{
    // Issue #353: SPEECH has its own controls, the oscillator's OCT and cents,
    // and none of the sample's.
    switch (ctl) {
    case ShapeCtl::speech_mode:
    case ShapeCtl::speech_carrier:
    case ShapeCtl::speech_rate:
    case ShapeCtl::speech_correct:
    case ShapeCtl::speech_bands:
    case ShapeCtl::speech_shift:
    case ShapeCtl::speech_blend:
    case ShapeCtl::speech_words:
    // Issue #413, #416, #417: placed by issue #421.
    case ShapeCtl::speech_vibrato:
    case ShapeCtl::speech_vib_rate:
    case ShapeCtl::speech_vib_delay:
    case ShapeCtl::speech_drift:
    case ShapeCtl::speech_scoop:
    case ShapeCtl::speech_bright:
    case ShapeCtl::speech_breath:
    case ShapeCtl::speech_early: return sound.speech;
    case ShapeCtl::remove_b: return sound.b; // issue #436: only with a B
    case ShapeCtl::a_oct:
    case ShapeCtl::a_cents:
        if (sound.speech) {
            return sound.target == SoundSlot::a;
        }
        break;
    case ShapeCtl::b_oct:
    case ShapeCtl::b_cents:
        if (sound.speech) {
            return sound.target == SoundSlot::b;
        }
        break;
    default: break;
    }
    // Issue #199 (ADR 0223): a keymap's zones each have their own S / E,
    // loop and root: TIME, ROOT, the loop, PLAY, TEMPO, KEEP PITCH and WARP
    // are hidden (with SLICES' and the oscillator's), read-only until the
    // keymap editor; the envelopes, filter, FM, direction and A/B stay.
    if (sound.keymap || sound.speech) {
        switch (ctl) {
        case ShapeCtl::play:
        case ShapeCtl::time_mode:
        case ShapeCtl::time_value:
        case ShapeCtl::time_readout:
        case ShapeCtl::root_down:
        case ShapeCtl::root_up:
        case ShapeCtl::root_fine:
        case ShapeCtl::set_root:
        case ShapeCtl::loop_on:
        case ShapeCtl::crossfade:
        case ShapeCtl::tempo:
        case ShapeCtl::keep_pitch:
        case ShapeCtl::warp:
        case ShapeCtl::warp_count:
        case ShapeCtl::warp_sens:
        case ShapeCtl::warp_auto:
        case ShapeCtl::warp_clear:
        case ShapeCtl::warp_undo:
        case ShapeCtl::slice_to_clip:
        case ShapeCtl::slice_undo:
        case ShapeCtl::slice_mode:
        case ShapeCtl::slice_sens:
        case ShapeCtl::slice_parts:
        case ShapeCtl::slice_grid:
        case ShapeCtl::slice_run:
        case ShapeCtl::slice_choke:
        case ShapeCtl::slice_one_shot:
        case ShapeCtl::osc_wave:
        case ShapeCtl::a_oct:
        case ShapeCtl::b_oct:
        case ShapeCtl::osc_readout:
        case ShapeCtl::a_cents:
        case ShapeCtl::b_cents:
        case ShapeCtl::osc_free: return false;
        default: break;
        }
    }
    // Issue #185: SLICES' controls, and the sample's they take the places of.
    const bool slices = sound.slices && !sound.osc;
    switch (ctl) {
    case ShapeCtl::play: return !sound.osc;
    case ShapeCtl::time_readout:
    case ShapeCtl::root_down:
    case ShapeCtl::root_up:
    case ShapeCtl::root_fine:
    case ShapeCtl::set_root:
    case ShapeCtl::loop_on:
    case ShapeCtl::crossfade: return !sound.osc && !slices;
    case ShapeCtl::slice_to_clip:
    case ShapeCtl::slice_undo:
    case ShapeCtl::slice_mode:
    case ShapeCtl::slice_run:
    case ShapeCtl::slice_choke:
    case ShapeCtl::slice_one_shot: return slices;
    case ShapeCtl::slice_sens: return slices && sound.slice_mode == engine::SliceMode::transients;
    case ShapeCtl::slice_parts: return slices && sound.slice_mode == engine::SliceMode::equal;
    case ShapeCtl::slice_grid: return slices && sound.slice_mode == engine::SliceMode::grid;
    // Issue #189: KEEP PITCH in BARS, TEMPO in the other modes (KEYS and
    // SLICES alike).
    case ShapeCtl::keep_pitch: return !sound.osc && sound.bars;
    case ShapeCtl::tempo: return !sound.osc && !sound.bars;
    // Issue #191: WARP for a sample (unavailable outside BARS with KEEP
    // PITCH); its strip while the view is on.
    case ShapeCtl::warp: return !sound.osc;
    case ShapeCtl::warp_count:
    case ShapeCtl::warp_sens:
    case ShapeCtl::warp_auto:
    case ShapeCtl::warp_clear:
    case ShapeCtl::warp_undo: return !sound.osc && sound.warp_edit;
    // Issue #295 (ADR 0337, 0338): only for a stereo sample; a keymap's
    // zones have none.
    case ShapeCtl::channels: return !sound.osc && !sound.keymap && sound.stereo;
    default: break;
    }
    switch (ctl) {
    case ShapeCtl::attack:
    case ShapeCtl::decay:
    case ShapeCtl::sustain:
    case ShapeCtl::release: return env == EnvView::amp;
    case ShapeCtl::filter_attack:
    case ShapeCtl::filter_decay:
    case ShapeCtl::filter_sustain:
    case ShapeCtl::filter_release:
    case ShapeCtl::filter_vel: return env == EnvView::filter;
    case ShapeCtl::fm_attack:
    case ShapeCtl::fm_decay:
    case ShapeCtl::fm_sustain:
    case ShapeCtl::fm_release:
    case ShapeCtl::fm_vel: return env == EnvView::fm; // issue #171
    case ShapeCtl::pitch_env:
    case ShapeCtl::pitch_decay: return env == EnvView::pitch; // issue #358
    // Issue #169: a sample's TIME, ROOT, loop and X-Fade; an oscillator's
    // wave, OCT, cents and FREE (OCT and cents of the sound shown).
    case ShapeCtl::time_mode:
    case ShapeCtl::time_value:
    case ShapeCtl::time_readout:
    case ShapeCtl::root_down:
    case ShapeCtl::root_up:
    case ShapeCtl::root_fine:
    case ShapeCtl::set_root:
    case ShapeCtl::loop_on:
    case ShapeCtl::crossfade:
    case ShapeCtl::tempo: return !sound.osc; // issue #174: no region for an oscillator
    case ShapeCtl::osc_wave:
    case ShapeCtl::osc_readout:
    case ShapeCtl::osc_free: return sound.osc;
    case ShapeCtl::a_oct:
    case ShapeCtl::a_cents: return sound.osc && sound.target == SoundSlot::a;
    case ShapeCtl::b_oct:
    case ShapeCtl::b_cents: return sound.osc && sound.target == SoundSlot::b;
    default: return true;
    }
}

engine::SamplerZone with_osc(const engine::SamplerZone& zone, SoundSlot slot)
{
    engine::SamplerZone z = zone;
    if (osc_of(z, slot).on()) {
        return z;
    }
    engine::SamplerSound s; // no sample, shape, loop; root 60
    s.osc.wave = engine::OscWave::sine;
    engine::set_sound(z, slot, s);
    if (slot == SoundSlot::a) {
        z.shape_readout = engine::ShapeReadout{};
    } else {
        z.b.shape_readout = engine::ShapeReadout{};
    }
    return z;
}

engine::SamplerZone with_speech(const engine::SamplerZone& zone, SoundSlot slot)
{
    engine::SamplerZone z = zone;
    if (engine::speech_of(z, slot) != nullptr) {
        return z;
    }
    engine::SamplerSound s; // no sample, shape, loop; root 60
    engine::SpeechSettings settings;
    settings.on = true;
    s.speech_controls = speech_kind_controls(speech_voice_kind(settings.voice)); // issue #418
    s.speech = engine::SpeechSound::make(std::move(settings));
    engine::set_sound(z, slot, s);
    (slot == SoundSlot::a ? z.shape_readout : z.b.shape_readout) = engine::ShapeReadout{};
    return z;
}

engine::SamplerZone without_b(const engine::SamplerZone& zone)
{
    engine::SamplerZone z = zone;
    z.b = engine::SamplerSound{}; // every field B has of its own; the zone's stay
    return z;
}

SpeechVoiceKind speech_voice_kind(std::string_view voice) noexcept
{
    return voice.starts_with("neural/") ? SpeechVoiceKind::neural : SpeechVoiceKind::classic;
}

engine::SpeechControls speech_kind_controls(SpeechVoiceKind kind) noexcept
{
    // Issue #418: sing-lab's D for CLASSIC; between E and F for NEURAL.
    engine::SpeechControls c;
    c.correct_ms = engine::SpeechControls::default_correct_ms; // 40 ms
    c.vibrato = 35.0;
    c.vib_rate = engine::SpeechControls::default_vib_rate;         // 5.5 Hz
    c.vib_delay_ms = engine::SpeechControls::default_vib_delay_ms; // 250 ms
    c.drift = 4.0;
    c.scoop_ms = 50.0;
    const double colour = kind == SpeechVoiceKind::neural ? 0.5 : 0.0;
    c.early = colour;
    c.bright = colour;
    c.breath = colour;
    return c;
}

namespace {

// A kind control's field, in SpeechControls' units.
double* kind_field(engine::SpeechControls& c, ShapeCtl ctl) noexcept
{
    switch (ctl) {
    case ShapeCtl::speech_correct: return &c.correct_ms;
    case ShapeCtl::speech_vibrato: return &c.vibrato;
    case ShapeCtl::speech_vib_rate: return &c.vib_rate;
    case ShapeCtl::speech_vib_delay: return &c.vib_delay_ms;
    case ShapeCtl::speech_drift: return &c.drift;
    case ShapeCtl::speech_scoop: return &c.scoop_ms;
    case ShapeCtl::speech_early: return &c.early;
    case ShapeCtl::speech_bright: return &c.bright;
    case ShapeCtl::speech_breath: return &c.breath;
    default: return nullptr;
    }
}

constexpr std::array<ShapeCtl, 9> speech_kind_ctls{
    ShapeCtl::speech_correct, ShapeCtl::speech_vibrato, ShapeCtl::speech_vib_rate,
    ShapeCtl::speech_vib_delay, ShapeCtl::speech_drift, ShapeCtl::speech_scoop,
    ShapeCtl::speech_early, ShapeCtl::speech_bright, ShapeCtl::speech_breath};

} // namespace

bool speech_kind_ctl(ShapeCtl ctl) noexcept
{
    return std::ranges::find(speech_kind_ctls, ctl) != speech_kind_ctls.end();
}

void move_speech_kind(engine::SpeechControls& controls, SpeechVoiceKind from, SpeechVoiceKind to) noexcept
{
    if (from == to) {
        return;
    }
    auto old_defaults = speech_kind_controls(from);
    auto new_defaults = speech_kind_controls(to);
    for (const auto ctl : speech_kind_ctls) {
        double& value = *kind_field(controls, ctl);
        const double was = *kind_field(old_defaults, ctl);
        // Untouched: still at the old kind's setting (a knob's float round
        // trip within a hair of it).
        if (std::abs(value - was) <= 1e-4 * std::max(1.0, std::abs(was))) {
            value = *kind_field(new_defaults, ctl);
        }
    }
}

ValueSpec speech_ctl_value_spec(ShapeCtl ctl, SpeechVoiceKind kind)
{
    auto spec = shape_ctl_value_spec(ctl);
    if (speech_kind_ctl(ctl)) {
        auto defaults = speech_kind_controls(kind);
        const double v = *kind_field(defaults, ctl);
        const bool percent =
            ctl == ShapeCtl::speech_early || ctl == ShapeCtl::speech_bright || ctl == ShapeCtl::speech_breath;
        spec.def = static_cast<float>(percent ? v * 100.0 : v);
    }
    return spec;
}

std::string_view speech_carrier(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    if (engine::speech_of(zone, slot) == nullptr) {
        return "";
    }
    const SoundSlot other = slot == SoundSlot::b ? SoundSlot::a : SoundSlot::b;
    const bool there = other == SoundSlot::b ? has_b(zone) : has_a(zone);
    if (!there || engine::speech_of(zone, other) != nullptr) {
        return "SAW";
    }
    return other == SoundSlot::b ? "B" : "A";
}

std::string_view osc_wave_name(engine::OscWave wave) noexcept
{
    switch (wave) {
    case engine::OscWave::sine: return "SINE";
    case engine::OscWave::triangle: return "TRI";
    case engine::OscWave::saw: return "SAW";
    case engine::OscWave::square: return "SQR";
    case engine::OscWave::noise: return "NOISE";
    case engine::OscWave::none: break;
    }
    return "";
}

int osc_wave_index(engine::OscWave wave) noexcept
{
    for (std::size_t i = 0; i < osc_waves.size(); ++i) {
        if (osc_waves[i] == wave) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

std::array<std::string, 3> osc_readouts(const engine::OscSettings& osc)
{
    if (!osc.on()) {
        return {};
    }
    const double semis = engine::osc_semitones(osc);
    const double hz = engine::osc_reference_hz * std::pow(2.0, (60.0 + semis - engine::osc_reference_note) / 12.0);
    std::string first(osc_wave_name(osc.wave));
    first += osc.free ? "  FREE" : "  PHASE 0";
    if (osc.wave == engine::OscWave::noise) {
        return {first, "NO PITCH", fmt("SHIFT %+.2f ST", semis)};
    }
    return {first, fmt("C3 = %.2f HZ", hz), fmt("SHIFT %+.2f ST", semis)};
}

std::vector<std::string> shape_ctl_choices(ShapeCtl ctl)
{
    switch (ctl) {
    case ShapeCtl::sound: return {"A", "B"};
    case ShapeCtl::time_mode: return {"SPEED", "BARS", "S"};
    case ShapeCtl::direction: return {"FWD", "REV", "P-P"};
    case ShapeCtl::tape_mode: return {"RESTART", "RESUME"};
    case ShapeCtl::filter_type: return {"OFF", "LP", "HP", "BP"};
    case ShapeCtl::cutoff_mode: return {"HZ", "KEY"}; // issue #440
    case ShapeCtl::envelope: return {"AMP", "FILTER", "FM", "PITCH"}; // issue #171: FM; issue #358: PITCH
    // Issue #185 (ADR 0209, 0212).
    case ShapeCtl::play: return {"KEYS", "SLICES"};
    // Issue #295 (ADR 0337): in SoundChannels' order.
    case ShapeCtl::channels: {
        std::vector<std::string> out;
        for (const auto c : sound_channel_choices) {
            out.emplace_back(engine::sound_channels_name(c));
        }
        return out;
    }
    case ShapeCtl::slice_mode: return {"TRANSIENTS", "EQUAL", "GRID"};
    case ShapeCtl::slice_parts: {
        std::vector<std::string> out;
        for (const auto n : slice_parts_choices) {
            out.push_back(std::to_string(n));
        }
        return out;
    }
    case ShapeCtl::slice_grid: {
        std::vector<std::string> out;
        for (const auto g : slice_grid_choices) {
            out.emplace_back(engine::slice_grid_name(g));
        }
        return out;
    }
    case ShapeCtl::speech_mode: return {"TUNE", "ROBOT", "WORLD"}; // issues #353, #420: a tap cycles
    case ShapeCtl::speech_words: return {"SYLLABLES", "PHRASE", "PHRASE LOOP"}; // issue #409: a tap cycles
    case ShapeCtl::osc_wave: {
        std::vector<std::string> out;
        for (const auto w : osc_waves) {
            out.emplace_back(osc_wave_name(w));
        }
        return out;
    }
    default: return {};
    }
}

std::string_view time_label(engine::TimeMode mode) noexcept
{
    switch (mode) {
    case engine::TimeMode::speed: return "Speed";
    case engine::TimeMode::bars: return "Bars";
    case engine::TimeMode::seconds: return "Seconds";
    }
    return "Speed";
}

ValueSpec shape_cutoff_value_spec(bool key)
{
    if (!key) {
        return shape_ctl_value_spec(ShapeCtl::cutoff);
    }
    const auto m = static_cast<float>(engine::FilterSettings::max_key_offset);
    return {-m, m, 0.0f, 0, Curve::linear, " ST", true};
}

ValueSpec shape_ctl_value_spec(ShapeCtl ctl, engine::TimeMode mode)
{
    using engine::AmpEnvelopeSettings;
    using engine::FilterSettings;
    using engine::TapeLength;
    // Issue #152: the filter's A, D and R have the amp's ranges and curves
    // (0174); its Sustain starts at 0 (its default) on a double-click.
    // Issue #171: the FM envelope's likewise, with 0192's defaults (1 ms,
    // 800 ms, 0.3, 300 ms).
    using engine::FmSettings;
    if (ctl == ShapeCtl::filter_sustain || ctl == ShapeCtl::fm_sustain) {
        const float def = ctl == ShapeCtl::fm_sustain ? FmSettings::default_envelope.sustain_level
                                                      : FilterSettings::default_envelope.sustain_level;
        return {0.0f, 1.0f, def, 2, Curve::linear, ""};
    }
    if (filter_twin(ctl)) {
        auto spec = shape_ctl_value_spec(amp_twin(ctl), mode);
        const auto& d = is_fm_env(ctl) ? FmSettings::default_envelope : FilterSettings::default_envelope;
        const auto twin = amp_twin(ctl);
        spec.def = static_cast<float>(twin == ShapeCtl::attack  ? d.attack_seconds
                                      : twin == ShapeCtl::decay ? d.decay_seconds
                                                                : d.release_seconds);
        return spec;
    }
    // Issue #353: CORRECT from 1 ms, where it reads 0 (at once), to 1000,
    // where it reads OFF; the short times have most of the travel. Issue
    // #405: the control runs from OFF at the bottom to 0 at the top.
    using engine::SpeechControls;
    using engine::SpeechSettings;
    switch (ctl) {
    case ShapeCtl::speech_rate:
        return {static_cast<float>(SpeechSettings::min_words_per_minute),
                static_cast<float>(SpeechSettings::max_words_per_minute),
                static_cast<float>(SpeechSettings::default_words_per_minute), 0, Curve::linear, ""};
    case ShapeCtl::speech_correct:
        // Issue #405 (ADR 0433): turned round, OFF at the bottom and 0 ms at
        // the top (up: more correction); 40 ms by default.
        return {1.0f, static_cast<float>(SpeechControls::max_correct_ms),
                static_cast<float>(SpeechControls::default_correct_ms), 0, Curve::exponential, "MS", false, true};
    case ShapeCtl::speech_bands:
        return {static_cast<float>(SpeechControls::min_bands), static_cast<float>(SpeechControls::max_bands),
                static_cast<float>(SpeechControls{}.bands), 0, Curve::linear, ""};
    case ShapeCtl::speech_shift:
        return {-static_cast<float>(SpeechControls::max_shift), static_cast<float>(SpeechControls::max_shift), 0.0f, 0,
                Curve::linear, "", true};
    case ShapeCtl::speech_blend: return {0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"};
    // Issue #413: TUNE's pitch movement; the defaults a new sound's.
    case ShapeCtl::speech_vibrato:
        return {0.0f, static_cast<float>(SpeechControls::max_vibrato), static_cast<float>(SpeechControls{}.vibrato), 0,
                Curve::linear, " CT"};
    case ShapeCtl::speech_vib_rate:
        return {static_cast<float>(SpeechControls::min_vib_rate), static_cast<float>(SpeechControls::max_vib_rate),
                static_cast<float>(SpeechControls::default_vib_rate), 1, Curve::linear, "HZ"};
    case ShapeCtl::speech_vib_delay:
        return {0.0f, static_cast<float>(SpeechControls::max_vib_delay_ms),
                static_cast<float>(SpeechControls::default_vib_delay_ms), 0, Curve::linear, "MS"};
    case ShapeCtl::speech_drift:
        return {0.0f, static_cast<float>(SpeechControls::max_drift), static_cast<float>(SpeechControls{}.drift), 0,
                Curve::linear, " CT"};
    case ShapeCtl::speech_scoop:
        return {0.0f, static_cast<float>(SpeechControls::max_scoop_ms), static_cast<float>(SpeechControls{}.scoop_ms), 0,
                Curve::linear, "MS"};
    case ShapeCtl::speech_bright: // issue #417: 0-100 %
    case ShapeCtl::speech_breath:
    case ShapeCtl::speech_early: return {0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"}; // issue #416
    case ShapeCtl::filter_vel:
    case ShapeCtl::fm_vel: return {0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"};
    // Issue #171 (ADR 0192): the FM row. RATIO's readout is
    // shape_ctl_value_text's ("×3.5").
    case ShapeCtl::fm_ratio:
        return {static_cast<float>(FmSettings::min_ratio), static_cast<float>(FmSettings::max_ratio), 1.0f, 1,
                Curve::exponential, ""};
    case ShapeCtl::fm_fine:
        return {-static_cast<float>(FmSettings::max_fine_cents), static_cast<float>(FmSettings::max_fine_cents), 0.0f,
                0, Curve::linear, " CT", true};
    case ShapeCtl::fm_amount:
        return {0.0f, static_cast<float>(FmSettings::max_amount), 0.0f, 1, Curve::linear, ""};
    case ShapeCtl::fm_feedback: return {0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"};
    // Issue #185: SENS 0-100% (50% the default, 0212).
    case ShapeCtl::slice_sens:
    case ShapeCtl::warp_sens: // issue #191: AUTO WARP's, the same range
        return {0.0f, 100.0f, static_cast<float>(engine::default_slice_sensitivity * 100.0), 0, Curve::linear, "%"};
    // Issue #169: an oscillator's OCT and fine tune (ADR 0191).
    case ShapeCtl::a_oct:
    case ShapeCtl::b_oct:
        return {static_cast<float>(engine::OscSettings::min_oct), static_cast<float>(engine::OscSettings::max_oct),
                0.0f, 0, Curve::linear, "", true};
    case ShapeCtl::a_cents:
    case ShapeCtl::b_cents:
        return {-static_cast<float>(engine::OscSettings::max_cents), static_cast<float>(engine::OscSettings::max_cents),
                0.0f, 0, Curve::linear, " CT", true};
    case ShapeCtl::time_value:
        switch (mode) {
        case engine::TimeMode::speed:
            return {static_cast<float>(engine::SoundShape::min_speed), static_cast<float>(engine::SoundShape::max_speed),
                    1.0f, 3, Curve::exponential, "X"};
        case engine::TimeMode::bars: // issue #292: from 1/16 of a bar
            return {static_cast<float>(shape_min_bars), static_cast<float>(shape_max_bars), 1.0f, 2, Curve::exponential, ""};
        case engine::TimeMode::seconds: return {0.05f, 120.0f, 1.0f, 2, Curve::exponential, "S"};
        }
        break;
    // Issue #297 (ADR 0340): the x as SPEED writes it, from the middle.
    case ShapeCtl::vari:
        return {engine::sound_vari_spec.min, engine::sound_vari_spec.max, 1.0f, 2, Curve::exponential, "X", true};
    case ShapeCtl::root_fine: return {-50.0f, 50.0f, 0.0f, 0, Curve::linear, " CT", true};
    case ShapeCtl::crossfade:
        return {1.0f, static_cast<float>(engine::ZoneLoop::max_crossfade_ms),
                static_cast<float>(engine::ZoneLoop::default_crossfade_ms), 0, Curve::exponential, "MS"};
    case ShapeCtl::attack:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds), 0.002f, 3, Curve::exponential, "S"};
    case ShapeCtl::decay:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds), 0.001f, 3, Curve::exponential, "S"};
    case ShapeCtl::release:
        return {0.001f, static_cast<float>(AmpEnvelopeSettings::max_seconds),
                static_cast<float>(AmpEnvelopeSettings{}.release_seconds), 3, Curve::exponential, "S"}; // ADR 0195
    case ShapeCtl::sustain: return {0.0f, 1.0f, 1.0f, 2, Curve::linear, ""};
    case ShapeCtl::tape_length:
        return {0.1f, static_cast<float>(TapeLength::max_length_seconds),
                static_cast<float>(TapeLength::default_length_seconds), 1, Curve::exponential, "S"};
    case ShapeCtl::tape_rewind:
        return {0.01f, static_cast<float>(TapeLength::max_rewind_seconds), 0.01f, 2, Curve::exponential, "S"};
    case ShapeCtl::cutoff:
        return {static_cast<float>(FilterSettings::min_cutoff_hz), static_cast<float>(FilterSettings::max_cutoff_hz),
                static_cast<float>(FilterSettings::max_cutoff_hz), 0, Curve::exponential, "HZ"};
    case ShapeCtl::reso: return {0.0f, 1.0f, 0.0f, 2, Curve::linear, ""};
    case ShapeCtl::filter_env:
        return {-static_cast<float>(FilterSettings::max_env_octaves), static_cast<float>(FilterSettings::max_env_octaves),
                0.0f, 1, Curve::linear, " OCT", true};
    case ShapeCtl::balance: return {0.0f, 1.0f, 0.5f, 2, Curve::linear, ""};
    case ShapeCtl::b_offset:
        return {-static_cast<float>(engine::SamplerZone::max_b_offset),
                static_cast<float>(engine::SamplerZone::max_b_offset), 0.0f, 0, Curve::linear, "ST", true};
    // Issue #334 (ADR 0367): AMOUNT from the middle (0 off), DECAY as the
    // envelopes' times (exponential); their readouts are shape_ctl_value_text's.
    case ShapeCtl::pitch_env:
        return {-static_cast<float>(engine::PitchEnvSettings::max_semitones),
                static_cast<float>(engine::PitchEnvSettings::max_semitones), 0.0f, 0, Curve::linear, " ST", true};
    case ShapeCtl::pitch_decay:
        return {static_cast<float>(engine::PitchEnvSettings::min_decay_seconds),
                static_cast<float>(engine::PitchEnvSettings::max_decay_seconds),
                static_cast<float>(engine::PitchEnvSettings::default_decay_seconds), 3, Curve::exponential, "S"};
    default: break;
    }
    return {};
}

float shape_vari(float value) noexcept
{
    if (!(value == value) || std::abs(value - 1.0f) < 1e-5f) {
        return 1.0f;
    }
    return std::clamp(value, engine::sound_vari_spec.min, engine::sound_vari_spec.max);
}

float shape_vari_of_cc(float normal) noexcept
{
    const float steps = normal * 127.0f;
    if (std::abs(steps - 63.0f) < 1e-3f || std::abs(steps - 64.0f) < 1e-3f) {
        return 1.0f;
    }
    return shape_vari(from_normal(shape_ctl_value_spec(ShapeCtl::vari), normal));
}

double shape_bars_stop(double bars, bool fine) noexcept
{
    const double v = std::clamp(bars, shape_min_bars, shape_max_bars);
    if (v < std::sqrt(0.5)) {
        // 1/16, 1/8, 1/4, 1/2: the nearest power of two (SHIFT too).
        return std::exp2(std::clamp(std::round(std::log2(v)), -4.0, -1.0));
    }
    const double step = fine ? 0.5 : 1.0;
    return std::clamp(std::round(v / step) * step, 1.0, shape_max_bars);
}

std::string shape_bars_text(double bars)
{
    const auto is = [bars](double x) { return std::abs(bars - x) < 1e-6; };
    for (const int d : {16, 8, 4, 2}) {
        if (is(1.0 / d)) {
            return "1/" + std::to_string(d) + " BAR";
        }
    }
    if (is(1.0)) {
        return "1 BAR";
    }
    if (is(std::round(bars))) {
        return fmt("%.0f BARS", std::round(bars));
    }
    if (is(std::round(bars * 2.0) / 2.0)) {
        return fmt("%.1f BARS", bars);
    }
    return fmt("%.2f BARS", bars);
}

std::optional<std::string> shape_ctl_value_text(ShapeCtl ctl, float value, engine::TimeMode mode)
{
    switch (ctl) {
    case ShapeCtl::time_value:
        if (mode == engine::TimeMode::bars) {
            return shape_bars_text(static_cast<double>(value));
        }
        return std::nullopt;
    case ShapeCtl::speech_correct: // issue #353
        if (value >= static_cast<float>(engine::SpeechControls::max_correct_ms) * 0.9995f) {
            return std::string("OFF");
        }
        return fmt("%.0f MS", value <= 1.0001f ? 0.0 : static_cast<double>(value));
    case ShapeCtl::fm_ratio: {
        // On a step one decimal, off one (SHIFT) two; one width either way.
        const auto spec = shape_ctl_value_spec(ctl);
        const double v = std::clamp(static_cast<double>(value), static_cast<double>(spec.min),
                                    static_cast<double>(spec.max));
        const double steps = v / fm_ratio_step;
        const bool on_step = std::abs(steps - std::round(steps)) < 1e-3;
        return pad_left("\xc3\x97" + fmt(on_step ? "%.1f" : "%.2f", v), 6);
    }
    case ShapeCtl::fm_amount:
        if (!(value > 0.0f)) {
            return std::string(" OFF");
        }
        return std::nullopt;
    // Issue #334: PITCH in whole semitones, "+24 ST", 0 "OFF"; P.DECAY in
    // ms below a second (" 80 MS", "2.5 MS" under 10), else "1.20 S". Six
    // characters either way.
    case ShapeCtl::pitch_env: {
        const auto spec = shape_ctl_value_spec(ctl);
        const float v = std::isfinite(value) ? std::clamp(value, spec.min, spec.max) : 0.0f;
        const long st = std::lround(v);
        if (st == 0) {
            return pad_left("OFF", 6);
        }
        return pad_left(fmt("%+.0f ST", static_cast<double>(st)), 6);
    }
    case ShapeCtl::pitch_decay: {
        const auto spec = shape_ctl_value_spec(ctl);
        const double s = static_cast<double>(std::isfinite(value) ? std::clamp(value, spec.min, spec.max) : spec.def);
        const double ms = s * 1000.0;
        if (ms < 9.95) {
            return pad_left(fmt("%.1f MS", ms), 6);
        }
        if (ms < 999.5) {
            return pad_left(fmt("%.0f MS", ms), 6);
        }
        return pad_left(fmt("%.2f S", s), 6);
    }
    default: return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// Text

std::array<std::string, 3> time_readouts(const ShapeSound& sound, bool stretching, double progress)
{
    if (!sound.present || !sound.shapeable) {
        return {};
    }
    const auto& r = sound.readout;
    std::string length = fmt("%.2f S  ", r.seconds) + fmt("%.2f BARS", r.bars);
    if (!r.stretch) {
        return {fmt("SPEED %.3f X", r.speed), std::move(length), fmt("PITCH %+.2f ST", r.semitones)};
    }
    // Issue #189 (ADR 0216): stretched, its pitch kept; the ratio is its
    // length's (a speed of 1.25 is x0.800 as long). The x sign is UTF-8.
    const double ratio = r.speed > 0.0 ? 1.0 / r.speed : 1.0;
    std::string stretch = (r.warped() ? "WARP \xc3\x97" : "STRETCH \xc3\x97") + fmt("%.3f", ratio);
    if (stretching) {
        // Whole percents (the text changes, and repaints, once a percent).
        const double pct = std::floor(std::clamp(progress, 0.0, 1.0) * 100.0);
        return {"STRETCHING\xe2\x80\xa6 " + fmt("%.0f%%", pct), std::move(stretch), "TAPE UNTIL DONE"};
    }
    return {std::move(stretch), std::move(length), "PITCH KEPT"};
}

// ---------------------------------------------------------------------------
// TEMPO FROM LOOP (issue #174, ADR 0200)

std::uint32_t tempo_count_beats(std::size_t index, std::uint32_t beats_per_bar) noexcept
{
    const std::uint32_t bar = beats_per_bar == 0 ? 4u : beats_per_bar;
    index = std::min(index, tempo_count_n - 1);
    if (index < 2) {
        return static_cast<std::uint32_t>(index + 1); // 1 beat, 2 beats
    }
    return bar << (index - 2); // 1, 2, 4 ... 64 bars
}

std::string tempo_count_name(std::size_t index)
{
    index = std::min(index, tempo_count_n - 1);
    if (index < 2) {
        return index == 0 ? "1 BEAT" : "2 BEATS";
    }
    const unsigned bars = 1u << (index - 2);
    return std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
}

std::optional<double> heard_region_seconds(const engine::SamplerZone& zone, SoundSlot slot)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present || s.is_osc() || !s.has_wave()) {
        return std::nullopt;
    }
    const std::int64_t from = s.loop_on ? s.loop_start : s.start;
    const std::int64_t to = s.loop_on ? s.loop_end : s.end;
    // The sound's speed: its time mode's (SPEED, BARS at the shape's tempo,
    // SECONDS), as the TIME readouts say; 1 for a sample without a source.
    const double speed = s.shapeable ? s.readout.speed : 1.0;
    if (to <= from || !(s.rate > 0.0) || !(speed > 0.0)) {
        return std::nullopt;
    }
    return static_cast<double>(to - from) / (s.rate * speed);
}

std::size_t guess_tempo_count(double seconds, std::uint32_t beats_per_bar) noexcept
{
    std::optional<std::size_t> in_range;
    std::size_t nearest = 0;
    double in_d = 0.0;
    double near_d = 0.0;
    for (std::size_t i = 0; i < tempo_count_n; ++i) {
        const double bpm = static_cast<double>(tempo_count_beats(i, beats_per_bar)) * 60.0 / seconds;
        const double d = std::abs(bpm - tempo_guess_centre);
        if (bpm >= tempo_guess_low && bpm <= tempo_guess_high && (!in_range || d < in_d)) {
            in_range = i;
            in_d = d;
        }
        if (i == 0 || d < near_d) {
            nearest = i;
            near_d = d;
        }
    }
    return in_range.value_or(nearest);
}

double TempoFromLoop::bpm() const noexcept
{
    return seconds > 0.0 ? static_cast<double>(beats()) * 60.0 / seconds : 0.0;
}

bool TempoFromLoop::settable() const noexcept
{
    const double t = bpm();
    return std::isfinite(t) && t >= tempo_min && t <= tempo_max;
}

TempoFromLoop TempoFromLoop::halved() const noexcept
{
    TempoFromLoop t = *this;
    t.count = can_halve() ? count - 1 : count;
    return t;
}

TempoFromLoop TempoFromLoop::doubled() const noexcept
{
    TempoFromLoop t = *this;
    t.count = can_double() ? count + 1 : count;
    return t;
}

std::string TempoFromLoop::text() const
{
    return tempo_count_name(count) + fmt(" = %.2f BPM", bpm());
}

std::optional<TempoFromLoop> tempo_from_loop(const engine::SamplerZone& zone, SoundSlot slot,
                                             std::uint32_t beats_per_bar)
{
    const auto seconds = heard_region_seconds(zone, slot);
    if (!seconds) {
        return std::nullopt;
    }
    TempoFromLoop t;
    t.seconds = *seconds;
    t.beats_per_bar = beats_per_bar == 0 ? 4u : beats_per_bar;
    t.count = guess_tempo_count(*seconds, t.beats_per_bar);
    t.loop = engine::sound_of(zone, slot).loop.on && !sound_slicing(zone, slot); // issue #185: off in SLICES
    return t;
}

std::vector<TapeLeft> tape_left(const std::vector<Playhead>& heads, const engine::TapeLength& tape, SoundSlot sound)
{
    std::vector<TapeLeft> out;
    if (!tape.on || tape.length_seconds <= 0.0) {
        return out;
    }
    for (const auto& h : heads) {
        if (h.tape_left_ms == engine::VoicePositionEvent::no_tape || h.b != (sound == SoundSlot::b)) {
            continue;
        }
        const double f = static_cast<double>(h.tape_left_ms) / (tape.length_seconds * 1000.0);
        out.push_back({note_name(h.note), static_cast<float>(std::clamp(f, 0.0, 1.0))});
    }
    return out;
}

std::string shape_root_text(const engine::SamplerZone& zone, const ShapeKeys& keys, SoundSlot sound)
{
    const bool b = has_b(zone);
    if (sound == SoundSlot::b && !b) {
        sound = SoundSlot::a;
    }
    const engine::SamplerSound s = engine::sound_of(zone, sound);
    std::string out = b ? (sound == SoundSlot::b ? "B " : "A ") : "";
    if (s.osc.on()) {
        // Issue #169: an oscillator has no root; its wave and shift.
        char c[16];
        std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(s.osc.cents)));
        return out + "OSC " + std::string(osc_wave_name(s.osc.wave)) + "  OCT " + (s.osc.oct >= 0 ? "+" : "") +
               std::to_string(s.osc.oct) + "  " + c + " CT";
    }
    if (const auto* speech = engine::speech_of(zone, sound)) {
        // Issue #353: in ROBOT what sings it, in plain words; else the shift.
        if (speech->settings().mode == engine::SpeechMode::robot) {
            return out + "SPEECH  CARRIER: " + std::string(speech_carrier(zone, sound));
        }
        char c[16];
        std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(s.osc.cents)));
        return out + "SPEECH  OCT " + (s.osc.oct >= 0 ? "+" : "") + std::to_string(s.osc.oct) + "  " + c + " CT";
    }
    if (s.keymap != nullptr) {
        return out + keymap_text(*s.keymap); // issue #199: a root per zone
    }
    if (s.sample == nullptr && s.source == nullptr) {
        return {};
    }
    if (s.slices.slicing()) {
        // Issue #185 (ADR 0209): slices play at the sound's own pitch, the
        // root ignored: where they are.
        const std::size_t n = s.slices.count;
        return out + "SLICES  " + std::to_string(n) + (n == 1 ? " SLICE  " : " SLICES  ") + slice_range_text(n);
    }
    const auto& k = keys[slot_index(sound)];
    if (k.keyed && k.origin == engine::RootOrigin::unknown) {
        return out + "ROOT UNKNOWN: C3 = ORIGINAL PITCH"; // ADR 0150
    }
    // Keyed: the engine's root in effect; else (no source: the engine's own
    // test tone) the zone's, as given. The cents are the sound's pitch above
    // the root: minus the fine tune.
    const int note = k.keyed ? k.note : s.root_key;
    const double cents = k.keyed ? k.cents : -s.fine_tune_cents;
    char c[16];
    std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(cents)));
    out += "ROOT " + note_name(note) + " " + c + " CT";
    switch (k.keyed ? k.origin : engine::RootOrigin::given) {
    case engine::RootOrigin::detected: out += " (DETECTED)"; break;
    case engine::RootOrigin::by_hand: out += " (BY HAND)"; break;
    case engine::RootOrigin::given: out += " (GIVEN)"; break;
    case engine::RootOrigin::unknown: break;
    }
    return out;
}

// ---------------------------------------------------------------------------
// States

ShapeCtlStates shape_ctl_states(const engine::SamplerZone& zone, const ShapeKeys& keys, const ShapeCtlContext& context,
                                const std::vector<Playhead>& heads)
{
    ShapeCtlStates st{};
    const bool b = has_b(zone);
    const SoundSlot target = target_of(zone, context);
    const engine::SamplerSound snd = engine::sound_of(zone, target);
    const ShapeSound sound = shape_sound(zone, target);
    const auto& key = keys[slot_index(target)];
    const auto set = [&](ShapeCtl c) -> ShapeCtlState& { return st[idx(c)]; };

    set(ShapeCtl::sound).index = static_cast<int>(slot_index(target));
    if (!b) {
        set(ShapeCtl::sound).reason = "NO B";
    }

    // TIME (0025, 0026).
    const char* no_source = !has_a(zone) ? "NO SOUND" : (sound.shapeable ? "" : "NO SOURCE");
    set(ShapeCtl::time_mode).index = static_cast<int>(snd.shape.mode);
    set(ShapeCtl::time_mode).reason = no_source;
    set(ShapeCtl::time_value).value = time_value_of(snd.shape);
    set(ShapeCtl::time_value).reason = no_source;
    set(ShapeCtl::vari).value = context.vari; // issue #297: the track's, whatever its sound
    {
        const auto lines = time_readouts(sound, context.stretching, context.stretch_progress);
        auto& t = set(ShapeCtl::time_readout).text;
        t = sound.shapeable ? lines[0] + "\n" + lines[1] + "\n" + lines[2] : std::string(no_source);
    }
    // KEEP PITCH (issue #189, ADR 0209, 0216): lit while on; only BARS reads it.
    {
        auto& k = set(ShapeCtl::keep_pitch);
        k.text = "KEEP";
        k.on = snd.shape.keep_pitch;
        k.active = snd.shape.keep_pitch;
        if (snd.osc.on()) {
            k.reason = "OSC";
        } else if (*no_source != '\0') {
            k.reason = no_source;
        } else if (snd.shape.mode != engine::TimeMode::bars) {
            k.reason = "NOT BARS";
        }
    }

    // ROOT (0025, 0034, 0037): the engine's root by hand; a sound without
    // a source (given) has none to set.
    const char* given = key.keyed ? "" : "GIVEN";
    set(ShapeCtl::root_down).text = "-";
    set(ShapeCtl::root_up).text = "+";
    set(ShapeCtl::root_down).reason = given;
    set(ShapeCtl::root_up).reason = given;
    set(ShapeCtl::root_fine).value = static_cast<float>(key.keyed ? key.cents : -snd.fine_tune_cents);
    set(ShapeCtl::root_fine).reason = given;
    set(ShapeCtl::set_root).active = key.armed;
    set(ShapeCtl::set_root).text = key.armed ? "PLAY A KEY" : "SET ROOT";
    set(ShapeCtl::set_root).reason = given;

    // Direction and the loop (0042, 0046): P-P without the loop is struck.
    set(ShapeCtl::direction).index = static_cast<int>(engine::direction_of(zone, target)); // issue #442: its own
    if (const char* refusal = engine::direction_refusal(zone, target)) {
        set(ShapeCtl::direction).struck = refusal;
    }
    set(ShapeCtl::loop_on).on = snd.loop.on;
    set(ShapeCtl::crossfade).value = static_cast<float>(snd.loop.crossfade_ms);
    set(ShapeCtl::crossfade).dim = !snd.loop.on;

    // TEMPO FROM LOOP (issue #174, ADR 0200): needs a region to measure.
    set(ShapeCtl::tempo).text = "BPM";
    if (!has_a(zone)) {
        set(ShapeCtl::tempo).reason = "NO SOUND";
    } else if (!heard_region_seconds(zone, target)) {
        set(ShapeCtl::tempo).reason = snd.osc.on() ? "OSC" : "NO REGION";
    } else if (snd.shape.mode == engine::TimeMode::bars) {
        // Issue #189: KEEP PITCH in its place; a tempo from a sound fitted
        // to the tempo is the tempo it was fitted at.
        set(ShapeCtl::tempo).reason = "BARS";
    }

    // The amp envelope (0055).
    set(ShapeCtl::attack).value = static_cast<float>(zone.amp.attack_seconds);
    set(ShapeCtl::decay).value = static_cast<float>(zone.amp.decay_seconds);
    set(ShapeCtl::sustain).value = zone.amp.sustain_level;
    set(ShapeCtl::release).value = static_cast<float>(zone.amp.release_seconds);
    // Issue #152 (ADR 0174): the switch, the filter's ADSR and VEL; those dim
    // with the filter off, as its other controls.
    set(ShapeCtl::envelope).index = static_cast<int>(context.env); // AMP, FILTER, FM (issue #171), PITCH
    // Issue #358 (ADR 0378): marked while a pitch envelope is on out of view.
    set(ShapeCtl::envelope).mark = zone.pitch_env.on() && context.env != EnvView::pitch;
    {
        const auto& fe = zone.filter.envelope;
        set(ShapeCtl::filter_attack).value = static_cast<float>(fe.attack_seconds);
        set(ShapeCtl::filter_decay).value = static_cast<float>(fe.decay_seconds);
        set(ShapeCtl::filter_sustain).value = fe.sustain_level;
        set(ShapeCtl::filter_release).value = static_cast<float>(fe.release_seconds);
        set(ShapeCtl::filter_vel).value = zone.filter.env_velocity * 100.0f;
    }

    // The tape (0047, 0050, 0051): the edited sound's (issue #443).
    const engine::TapeLength& sound_tape = engine::tape_of(zone, target);
    const bool tape = sound_tape.on;
    set(ShapeCtl::tape_on).on = tape;
    set(ShapeCtl::tape_length).value = static_cast<float>(sound_tape.length_seconds);
    set(ShapeCtl::tape_rewind).value = static_cast<float>(sound_tape.rewind_seconds);
    set(ShapeCtl::tape_mode).index = static_cast<int>(sound_tape.mode);
    for (const auto c : {ShapeCtl::tape_length, ShapeCtl::tape_rewind, ShapeCtl::tape_mode, ShapeCtl::tape_left}) {
        set(c).dim = !tape;
    }
    {
        auto& t = set(ShapeCtl::tape_left).text;
        if (!tape) {
            t = "TAPE OFF";
        } else {
            for (const auto& left : tape_left(heads, sound_tape, target)) {
                t += left.note + fmt(" %.0f", static_cast<double>(left.fraction) * 100.0) + "\n";
            }
            if (t.empty()) {
                t = "NO NOTE";
            }
        }
    }

    // The filter (0057).
    const bool filter = zone.filter.type != engine::FilterType::off;
    set(ShapeCtl::filter_type).index = static_cast<int>(zone.filter.type);
    set(ShapeCtl::cutoff).value = static_cast<float>(zone.filter.key ? zone.filter.key_offset : zone.filter.cutoff_hz);
    set(ShapeCtl::cutoff_mode).index = zone.filter.key ? 1 : 0; // issue #440
    set(ShapeCtl::reso).value = zone.filter.resonance;
    set(ShapeCtl::filter_env).value = static_cast<float>(zone.filter.env_octaves);
    for (const auto c : {ShapeCtl::cutoff, ShapeCtl::cutoff_mode, ShapeCtl::reso, ShapeCtl::filter_env, ShapeCtl::filter_attack,
                         ShapeCtl::filter_decay, ShapeCtl::filter_sustain, ShapeCtl::filter_release,
                         ShapeCtl::filter_vel}) {
        set(c).dim = !filter;
    }

    // FM (issue #171, ADR 0192): the row and the FM envelope; AMOUNT 0 is FM
    // off (its tile reads OFF), and the rest dims as the filter's does.
    {
        const auto& fm = zone.fm;
        set(ShapeCtl::fm_ratio).value = static_cast<float>(fm.ratio);
        set(ShapeCtl::fm_fine).value = static_cast<float>(fm.fine_cents);
        set(ShapeCtl::fm_amount).value = static_cast<float>(fm.amount);
        set(ShapeCtl::fm_feedback).value = static_cast<float>(fm.feedback * 100.0);
        set(ShapeCtl::fm_attack).value = static_cast<float>(fm.envelope.attack_seconds);
        set(ShapeCtl::fm_decay).value = static_cast<float>(fm.envelope.decay_seconds);
        set(ShapeCtl::fm_sustain).value = fm.envelope.sustain_level;
        set(ShapeCtl::fm_release).value = static_cast<float>(fm.envelope.release_seconds);
        set(ShapeCtl::fm_vel).value = fm.env_velocity * 100.0f;
        for (const auto c : {ShapeCtl::fm_ratio, ShapeCtl::fm_fine, ShapeCtl::fm_feedback, ShapeCtl::fm_attack,
                             ShapeCtl::fm_decay, ShapeCtl::fm_sustain, ShapeCtl::fm_release, ShapeCtl::fm_vel}) {
            set(c).dim = !fm.on();
        }
    }

    // The pitch envelope (issue #334, ADR 0367): the zone's, A and B
    // together; P.DECAY dims while PITCH is OFF, as FM's row with AMOUNT 0.
    set(ShapeCtl::pitch_env).value = static_cast<float>(zone.pitch_env.semitones);
    set(ShapeCtl::pitch_decay).value = static_cast<float>(zone.pitch_env.decay_seconds);
    set(ShapeCtl::pitch_decay).dim = !zone.pitch_env.on();

    // A/B (0028, 0029, 0049).
    set(ShapeCtl::balance).value = zone.balance;
    set(ShapeCtl::b_offset).value = static_cast<float>(zone.b_offset_semitones);
    if (!b) {
        set(ShapeCtl::balance).reason = "NO B";
        set(ShapeCtl::b_offset).reason = "NO B";
    }
    // REC / KEEP into A (issue #102, ADR 0127) and B (issue #98, ADR 0121),
    // as SOUND IN's: REC starts and stops (a take running into the other
    // sound stops too: that tile reads STOP, the take's own is lit with its
    // seconds); a KEEP arms, armed it keeps now (the sound of its last press
    // lit); a length that doesn't fit the 30 s is crossed out.
    struct Takes {
        SoundSlot slot;
        ShapeCtl rec;
        std::array<ShapeCtl, 3> keep;
        ShapeCtl load;
        const char* load_text;
    };
    const std::array<Takes, 2> takes{{
        {SoundSlot::a, ShapeCtl::rec_into_a,
         {ShapeCtl::keep_into_a_1, ShapeCtl::keep_into_a_2, ShapeCtl::keep_into_a_4}, ShapeCtl::load_into_a,
         "LOAD A"},
        {SoundSlot::b, ShapeCtl::rec_into_b,
         {ShapeCtl::keep_into_b_1, ShapeCtl::keep_into_b_2, ShapeCtl::keep_into_b_4}, ShapeCtl::load_into_b,
         "LOAD B"}, // issue #169: was LOAD INTO B (116 px)
    }};
    constexpr std::array<std::uint32_t, 3> keep_bars{1, 2, 4};
    for (const auto& tk : takes) {
        const bool own = context.rec_into == tk.slot;
        set(tk.rec).active = context.recording && own;
        set(tk.rec).text = !context.recording ? "REC"
                           : own ? "STOP " + fmt("%.1f", std::floor(context.rec_seconds * 10.0 + 1e-6) / 10.0)
                                 : "STOP";
        for (std::size_t i = 0; i < keep_bars.size(); ++i) {
            auto& k = set(tk.keep[i]);
            k.text = std::to_string(keep_bars[i]);
            k.active = context.keep_armed_bars == keep_bars[i] && context.keep_into == tk.slot;
            if (!context.keep_fits[i]) {
                k.reason = "TOO LONG";
            }
        }
        set(tk.load).text = tk.load_text;
        if (!has_a(zone)) {
            set(tk.rec).reason = "NO SOUND";
            for (const auto c : tk.keep) {
                set(c).reason = "NO SOUND";
            }
            set(tk.load).reason = "NO SOUND";
        }
    }

    // Oscillators (issue #169, ADR 0191). OSC A / OSC B lit while the sound
    // is one (a tap on a lit one changes nothing); B needs an A, as its REC.
    set(ShapeCtl::osc_into_a).text = engine::speech_of(zone, SoundSlot::a) != nullptr ? "SPEECH" : "OSC A";
    set(ShapeCtl::osc_into_a).active = zone.osc.on() || engine::speech_of(zone, SoundSlot::a) != nullptr;
    set(ShapeCtl::osc_into_b).text = engine::speech_of(zone, SoundSlot::b) != nullptr ? "SPEECH" : "OSC B";
    set(ShapeCtl::osc_into_b).active = zone.b.osc.on() || engine::speech_of(zone, SoundSlot::b) != nullptr;
    set(ShapeCtl::sounds).text = "SOUNDS"; // issue #182: the factory sounds picker
    set(ShapeCtl::save_sound).text = "SOUND"; // issue #194: "Save" over "SOUND"
    if (!has_a(zone)) {
        set(ShapeCtl::save_sound).reason = "NO SOUND";
    }
    if (!has_a(zone)) {
        set(ShapeCtl::osc_into_b).reason = "NO SOUND";
    }
    // Issue #436 (ADR 0458): REMOVE B, the bin's word; shown only with a B.
    set(ShapeCtl::remove_b).text = "REMOVE B";
    if (!b) {
        set(ShapeCtl::remove_b).reason = "NO B";
    }
    const auto& osc = osc_of(zone, target);
    set(ShapeCtl::osc_wave).index = osc_wave_index(osc.wave);
    set(ShapeCtl::osc_free).on = osc.free;
    if (!osc.on()) {
        set(ShapeCtl::osc_wave).reason = "NOT OSC";
        set(ShapeCtl::osc_free).reason = "NOT OSC";
    }
    {
        const auto lines = osc_readouts(osc);
        set(ShapeCtl::osc_readout).text = lines[0] + "\n" + lines[1] + "\n" + lines[2];
    }
    for (const auto& [slot, oct, cents] : {std::tuple{SoundSlot::a, ShapeCtl::a_oct, ShapeCtl::a_cents},
                                          std::tuple{SoundSlot::b, ShapeCtl::b_oct, ShapeCtl::b_cents}}) {
        const auto& o = osc_of(zone, slot);
        set(oct).value = static_cast<float>(o.oct);
        set(cents).value = static_cast<float>(o.cents);
        const char* why = has_oct(zone, slot) ? "" : (slot == SoundSlot::b && !b ? "NO B" : "NOT OSC");
        set(oct).reason = why;
        set(cents).reason = why;
    }
    // The direction does nothing on an oscillator (each sound has its own, issue #442).
    if (snd.osc.on()) {
        set(ShapeCtl::direction).reason = "OSC";
        set(ShapeCtl::direction).struck.clear();
    }

    // SPEECH (issue #353, ADR 0374, 0384, 0388, 0391): its controls, and what
    // does nothing dimmed: CORRECT in ROBOT; BANDS and SHIFT in TUNE and WORLD (issue #420);
    // in ROBOT with the other sound as the carrier the speech's own OCT and
    // cents and the A/B balance; the direction and the tape when no sound
    // there is uses them.
    for (const SoundSlot slot : {SoundSlot::a, SoundSlot::b}) {
        const engine::SpeechSound* speech = engine::speech_of(zone, slot);
        const bool robot = speech != nullptr && speech->settings().mode == engine::SpeechMode::robot;
        const bool carried = robot && speech_carrier(zone, slot) != "SAW";
        if (carried) {
            set(slot == SoundSlot::b ? ShapeCtl::b_oct : ShapeCtl::a_oct).dim = true;
            set(slot == SoundSlot::b ? ShapeCtl::b_cents : ShapeCtl::a_cents).dim = true;
            set(ShapeCtl::balance).dim = true;
        }
        if (slot != target) {
            continue;
        }
        const auto& sc = snd.speech_controls;
        set(ShapeCtl::speech_carrier).text = std::string(speech_carrier(zone, slot));
        set(ShapeCtl::speech_carrier).dim = !robot;
        set(ShapeCtl::speech_correct).value = std::max(1.0f, static_cast<float>(sc.correct_ms));
        set(ShapeCtl::speech_correct).dim = robot;
        set(ShapeCtl::speech_bands).value = static_cast<float>(sc.bands);
        set(ShapeCtl::speech_shift).value = static_cast<float>(sc.shift);
        set(ShapeCtl::speech_blend).value = static_cast<float>(sc.blend * 100.0);
        for (const auto c : {ShapeCtl::speech_bands, ShapeCtl::speech_shift}) {
            set(c).dim = !robot;
        }
        // Issue #422 (ADR 0434): BLEND in every MODE.
        set(ShapeCtl::speech_blend).dim = speech == nullptr;
        // Issue #413: TUNE's pitch movement, WORLD's too (dimmed in ROBOT, which doesn't use it).
        set(ShapeCtl::speech_vibrato).value = static_cast<float>(sc.vibrato);
        set(ShapeCtl::speech_vib_rate).value = static_cast<float>(sc.vib_rate);
        set(ShapeCtl::speech_vib_delay).value = static_cast<float>(sc.vib_delay_ms);
        set(ShapeCtl::speech_drift).value = static_cast<float>(sc.drift);
        set(ShapeCtl::speech_scoop).value = static_cast<float>(sc.scoop_ms);
        set(ShapeCtl::speech_bright).value = static_cast<float>(sc.bright * 100.0); // issue #417
        set(ShapeCtl::speech_breath).value = static_cast<float>(sc.breath * 100.0);
        set(ShapeCtl::speech_early).value = static_cast<float>(sc.early * 100.0); // issue #416
        // Issue #421 (ADR 0434): under its value; it moves a clip's notes only,
        // and isn't dimmed for want of a clip (ROBOT dims it, as the group).
        set(ShapeCtl::speech_early).text = "CLIPS ONLY";
        for (const auto c : speech_movement_ctls) {
            set(c).dim = robot;
        }
        if (speech != nullptr) {
            const auto& s = speech->settings();
            set(ShapeCtl::speech_mode).index = static_cast<int>(s.mode);
            set(ShapeCtl::speech_words).index = static_cast<int>(s.words);
            set(ShapeCtl::speech_rate).value =
                static_cast<float>(context.speech_rate > 0 ? context.speech_rate : s.words_per_minute);
        } else {
            for (const auto c : speech_movement_ctls) {
                set(c).reason = "NOT SPEECH";
            }
            for (const auto c : {ShapeCtl::speech_mode, ShapeCtl::speech_rate, ShapeCtl::speech_correct,
                                 ShapeCtl::speech_bands, ShapeCtl::speech_shift, ShapeCtl::speech_blend,
                                 ShapeCtl::speech_words}) {
                set(c).reason = "NOT SPEECH";
            }
        }
    }
    {
        // SPEECH plays without a tape (the tape is per sound, issue #443: the
        // edited one's dims). Its DIRECTION (issue #408, ADR 0433, 0434) is
        // FWD / REV, lit: on a SPEECH sound a tap toggles the two
        // (set_shape_choice); P-P, set for a sample, plays it forward.
        const bool speech = engine::speech_of(zone, target) != nullptr;
        if (speech && engine::direction_of(zone, target) == engine::PlayDirection::ping_pong) {
            set(ShapeCtl::direction).struck = "FWD IN SPEECH";
        }
        if (speech) {
            for (const auto c : {ShapeCtl::tape_on, ShapeCtl::tape_length, ShapeCtl::tape_rewind, ShapeCtl::tape_mode,
                                 ShapeCtl::tape_left}) {
                set(c).dim = true;
            }
        }
    }

    // SLICES (issue #185, ADR 0209, 0212, 0214): PLAY, the count, UNDO, the
    // detection's MODE and its setting, SLICE, CHOKE and ONE-SHOT.
    {
        const auto& sl = target == SoundSlot::b ? zone.b.slices : zone.slices;
        const bool slicing = sl.slicing() && !snd.osc.on() && snd.speech == nullptr;
        set(ShapeCtl::play).index = slicing ? 1 : 0;
        if (!sound.has_wave()) {
            set(ShapeCtl::play).reason = "NO SOUND";
        }
        // In SLICES P-P plays forward (no loop): not struck there.
        if (slicing && engine::direction_of(zone, target) == engine::PlayDirection::ping_pong) {
            set(ShapeCtl::direction).struck = "FWD IN SLICES";
        }
        const std::size_t n = slicing ? sl.count : 0;
        // Issue #186: SLICE TO CLIP, once there are slices (not while SLICE
        // runs: the markers are about to change).
        set(ShapeCtl::slice_to_clip).text = "TO CLIP";
        if (n == 0 || !sound.has_wave() || sound.end <= sound.start) {
            set(ShapeCtl::slice_to_clip).reason = "NO SLICES";
        } else if (context.slice_busy) {
            set(ShapeCtl::slice_to_clip).reason = "SLICING";
        }
        set(ShapeCtl::slice_undo).text = "UNDO";
        if (!context.slice_undo) {
            set(ShapeCtl::slice_undo).reason = "NO EDIT";
        }
        const auto& ss = context.slice;
        set(ShapeCtl::slice_mode).index = static_cast<int>(ss.mode);
        set(ShapeCtl::slice_sens).value = static_cast<float>(std::clamp(ss.sensitivity, 0.0, 1.0) * 100.0);
        set(ShapeCtl::slice_parts).index = slice_parts_index(ss.equal_parts);
        set(ShapeCtl::slice_grid).index = slice_grid_index(ss.grid);
        set(ShapeCtl::slice_run).text = context.slice_busy ? "SLICING" : "SLICE";
        set(ShapeCtl::slice_run).active = context.slice_busy;
        if (!sound.has_wave() || sound.end <= sound.start) {
            set(ShapeCtl::slice_run).reason = "NO SOUND";
        }
        set(ShapeCtl::slice_choke).on = sl.choke;
        set(ShapeCtl::slice_one_shot).on = sl.one_shot;
    }

    // WARP (issue #191, ADR 0209, 0218): the view, lit while on; only in
    // BARS with KEEP PITCH. Its strip: the count, SENS, AUTO WARP, CLEAR, UNDO.
    {
        const std::string why = has_a(zone) ? warp_unavailable(zone, target) : std::string("NO SOUND");
        auto& w = set(ShapeCtl::warp);
        w.text = "EDIT";
        w.active = context.warp_edit && why.empty();
        w.reason = why;
        set(ShapeCtl::warp_count).text = warp_count_text(sound, context.warp_busy);
        set(ShapeCtl::warp_sens).value = static_cast<float>(std::clamp(context.warp_sens, 0.0, 1.0) * 100.0);
        set(ShapeCtl::warp_sens).reason = why;
        auto& a = set(ShapeCtl::warp_auto);
        a.text = context.warp_busy ? "WARPING" : "AUTO WARP";
        a.active = context.warp_busy;
        a.reason = why;
        if (why.empty() && sound.end <= sound.start) {
            a.reason = "NO SOUND";
        }
        set(ShapeCtl::warp_clear).text = "CLEAR";
        set(ShapeCtl::warp_clear).reason = !why.empty() ? why : sound.warp.empty() ? "NO MARKERS" : "";
        set(ShapeCtl::warp_undo).text = "UNDO";
        if (!context.warp_undo) {
            set(ShapeCtl::warp_undo).reason = "NO EDIT";
        }
    }

    // CHANNELS (issue #295, ADR 0337, 0338): the shape's, of the sound the
    // controls edit. Shown only for a stereo sample; elsewhere unavailable
    // too, so a learned control does nothing there.
    {
        auto& ch = set(ShapeCtl::channels);
        ch.index = static_cast<int>(snd.shape.channels);
        if (!has_a(zone)) {
            ch.reason = "NO SOUND";
        } else if (snd.osc.on()) {
            ch.reason = "OSC";
        } else if (snd.speech != nullptr) {
            ch.reason = "SPEECH";
        } else if (snd.keymap != nullptr) {
            ch.reason = "KEYMAP";
        } else if (!sound.has_wave()) {
            ch.reason = "NO SOUND";
        } else if (!stereo_sample(zone, target)) {
            ch.reason = "MONO SAMPLE";
        }
    }
    return st;
}

// ---------------------------------------------------------------------------
// Edits

engine::SamplerZone set_shape_value(const engine::SamplerZone& zone, ShapeCtl ctl, float value,
                                    const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    const SoundSlot target = target_of(zone, context);
    engine::SamplerSound snd = engine::sound_of(z, target);
    switch (ctl) {
    case ShapeCtl::time_value: {
        if (snd.source == nullptr) {
            return z;
        }
        auto& shape = snd.shape;
        const auto spec = shape_ctl_value_spec(ctl, shape.mode);
        const double v = std::clamp(static_cast<double>(value), static_cast<double>(spec.min),
                                    static_cast<double>(spec.max));
        switch (shape.mode) {
        case engine::TimeMode::speed: shape.speed = v; break;
        case engine::TimeMode::bars: {
            // The stops (issue #292, ADR 0335: 1/16 to 1/2, then whole bars;
            // SHIFT: halves above 1, 0026), at the song's tempo now.
            shape.bars = shape_bars_stop(v, context.fine);
            shape.tempo_bpm = context.tempo_bpm;
            shape.beats_per_bar = context.beats_per_bar;
            break;
        }
        case engine::TimeMode::seconds: shape.seconds = v; break;
        }
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::crossfade:
        snd.loop.crossfade_ms = std::clamp(static_cast<double>(value), 0.0, engine::ZoneLoop::max_crossfade_ms);
        engine::set_sound(z, target, snd);
        return z;
    case ShapeCtl::attack: z.amp.attack_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::decay: z.amp.decay_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::release: z.amp.release_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::sustain: z.amp.sustain_level = std::clamp(value, 0.0f, 1.0f); return z;
    // Issue #152: the filter's envelope and VEL (0-100% -> 0-1).
    case ShapeCtl::filter_attack: z.filter.envelope.attack_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_decay: z.filter.envelope.decay_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_release: z.filter.envelope.release_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::filter_sustain: z.filter.envelope.sustain_level = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::filter_vel: z.filter.env_velocity = std::clamp(value / 100.0f, 0.0f, 1.0f); return z;
    // Issue #171: FM. RATIO in steps of 0.5, continuous with SHIFT (a fine
    // drag); FEEDBACK and VEL 0-100% -> 0-1.
    case ShapeCtl::fm_attack: z.fm.envelope.attack_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::fm_decay: z.fm.envelope.decay_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::fm_release: z.fm.envelope.release_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::fm_sustain: z.fm.envelope.sustain_level = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::fm_vel: z.fm.env_velocity = std::clamp(value / 100.0f, 0.0f, 1.0f); return z;
    case ShapeCtl::fm_ratio: {
        if (!std::isfinite(value)) {
            return z;
        }
        double r = std::clamp(static_cast<double>(value), engine::FmSettings::min_ratio,
                              engine::FmSettings::max_ratio);
        if (!context.fine) {
            r = std::clamp(std::round(r / fm_ratio_step) * fm_ratio_step, engine::FmSettings::min_ratio,
                           engine::FmSettings::max_ratio);
        }
        z.fm.ratio = r;
        return z;
    }
    case ShapeCtl::fm_fine:
        if (std::isfinite(value)) {
            z.fm.fine_cents = std::clamp(static_cast<double>(value), -engine::FmSettings::max_fine_cents,
                                         engine::FmSettings::max_fine_cents);
        }
        return z;
    case ShapeCtl::fm_amount:
        if (std::isfinite(value)) {
            z.fm.amount = std::clamp(static_cast<double>(value), 0.0, engine::FmSettings::max_amount);
        }
        return z;
    case ShapeCtl::fm_feedback:
        if (std::isfinite(value)) {
            z.fm.feedback = std::clamp(static_cast<double>(value) / 100.0, 0.0, 1.0);
        }
        return z;
    case ShapeCtl::tape_length: engine::tape_of(z, target).length_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::tape_rewind: engine::tape_of(z, target).rewind_seconds = knob_seconds(ctl, value); return z;
    case ShapeCtl::cutoff:
        if (z.filter.key) { // issue #440: KEY's offset, in semitones
            if (std::isfinite(value)) {
                z.filter.key_offset = std::clamp(static_cast<double>(value), -engine::FilterSettings::max_key_offset,
                                                 engine::FilterSettings::max_key_offset);
            }
            return z;
        }
        z.filter.cutoff_hz = std::clamp(static_cast<double>(value), engine::FilterSettings::min_cutoff_hz,
                                        engine::FilterSettings::max_cutoff_hz);
        return z;
    case ShapeCtl::reso: z.filter.resonance = std::clamp(value, 0.0f, 1.0f); return z;
    case ShapeCtl::filter_env:
        z.filter.env_octaves = std::clamp(static_cast<double>(value), -engine::FilterSettings::max_env_octaves,
                                          engine::FilterSettings::max_env_octaves);
        return z;
    case ShapeCtl::balance: z.balance = std::clamp(value, 0.0f, 1.0f); return z;
    // Issue #334: PITCH in whole semitones (as B Offset), DECAY continuous.
    case ShapeCtl::pitch_env:
        if (std::isfinite(value)) {
            z.pitch_env.semitones = std::clamp(static_cast<double>(std::lround(value)),
                                               -engine::PitchEnvSettings::max_semitones,
                                               engine::PitchEnvSettings::max_semitones);
        }
        return z;
    case ShapeCtl::pitch_decay:
        if (std::isfinite(value)) {
            z.pitch_env.decay_seconds = std::clamp(static_cast<double>(value),
                                                   engine::PitchEnvSettings::min_decay_seconds,
                                                   engine::PitchEnvSettings::max_decay_seconds);
        }
        return z;
    case ShapeCtl::b_offset:
        z.b_offset_semitones = std::clamp(static_cast<int>(std::lround(value)), -engine::SamplerZone::max_b_offset,
                                          engine::SamplerZone::max_b_offset);
        return z;
    // Issue #169: OCT in whole octaves, the cents; each of its own sound,
    // only while that sound is an oscillator or SPEECH (issue #353).
    case ShapeCtl::a_oct:
    case ShapeCtl::b_oct: {
        const SoundSlot slot = ctl == ShapeCtl::b_oct ? SoundSlot::b : SoundSlot::a;
        auto& o = osc_of(z, slot);
        if (has_oct(z, slot) && std::isfinite(value)) {
            o.oct = std::clamp(static_cast<int>(std::lround(value)), engine::OscSettings::min_oct,
                               engine::OscSettings::max_oct);
        }
        return z;
    }
    case ShapeCtl::a_cents:
    case ShapeCtl::b_cents: {
        const SoundSlot slot = ctl == ShapeCtl::b_cents ? SoundSlot::b : SoundSlot::a;
        auto& o = osc_of(z, slot);
        if (has_oct(z, slot) && std::isfinite(value)) {
            o.cents = std::clamp(static_cast<double>(value), -engine::OscSettings::max_cents,
                                 engine::OscSettings::max_cents);
        }
        return z;
    }
    // Issue #353: SPEECH, the sound the controls edit. A new RATE needs new
    // renders.
    case ShapeCtl::speech_rate:
        if (std::isfinite(value)) {
            change_speech(z, target, [&](engine::SpeechSettings& s) {
                s.words_per_minute = static_cast<int>(std::lround(value));
            });
        }
        return z;
    case ShapeCtl::speech_correct:
    case ShapeCtl::speech_bands:
    case ShapeCtl::speech_shift:
    case ShapeCtl::speech_blend:
    case ShapeCtl::speech_vibrato: // issue #413
    case ShapeCtl::speech_vib_rate:
    case ShapeCtl::speech_vib_delay:
    case ShapeCtl::speech_drift:
    case ShapeCtl::speech_scoop:
    case ShapeCtl::speech_bright: // issue #417
    case ShapeCtl::speech_breath:
    case ShapeCtl::speech_early: { // issue #416
        if (engine::speech_of(z, target) == nullptr || !std::isfinite(value)) {
            return z;
        }
        auto& c = speech_controls_of(z, target);
        const auto v = static_cast<double>(value);
        switch (ctl) {
        case ShapeCtl::speech_correct:
            c.correct_ms = v <= 1.0001 ? 0.0 : v >= engine::SpeechControls::max_correct_ms * 0.9995
                                                   ? engine::SpeechControls::max_correct_ms
                                                   : v;
            break;
        case ShapeCtl::speech_bands: c.bands = static_cast<int>(std::lround(std::clamp(v, 0.0, 1000.0))); break;
        case ShapeCtl::speech_shift: c.shift = std::round(v); break;
        case ShapeCtl::speech_vibrato: c.vibrato = v; break;
        case ShapeCtl::speech_vib_rate: c.vib_rate = v; break;
        case ShapeCtl::speech_vib_delay: c.vib_delay_ms = v; break;
        case ShapeCtl::speech_drift: c.drift = v; break;
        case ShapeCtl::speech_scoop: c.scoop_ms = v; break;
        case ShapeCtl::speech_bright: c.bright = v / 100.0; break; // issue #417
        case ShapeCtl::speech_breath: c.breath = v / 100.0; break;
        case ShapeCtl::speech_early: c.early = v / 100.0; break; // issue #416
        default: c.blend = v / 100.0; break;
        }
        engine::clamp_speech_controls(c);
        return z;
    }
    default: return z;
    }
}

engine::SamplerZone set_shape_choice(const engine::SamplerZone& zone, ShapeCtl ctl, int index,
                                     const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    const auto count = static_cast<int>(shape_ctl_choices(ctl).size());
    if (count == 0) {
        return z;
    }
    index = std::clamp(index, 0, count - 1);
    switch (ctl) {
    case ShapeCtl::time_mode: {
        const SoundSlot target = target_of(zone, context);
        engine::SamplerSound snd = engine::sound_of(z, target);
        if (snd.source == nullptr) {
            return z;
        }
        // The sound stays as it is: the new mode's value is what it plays now.
        const auto r = engine::read_shape(*snd.source, snd.shape);
        auto& shape = snd.shape;
        shape.mode = static_cast<engine::TimeMode>(index);
        switch (shape.mode) {
        case engine::TimeMode::speed: shape.speed = r.speed; break;
        case engine::TimeMode::bars:
            shape.tempo_bpm = context.tempo_bpm;
            shape.beats_per_bar = std::max<std::uint32_t>(1, context.beats_per_bar);
            shape.bars = r.seconds * shape.tempo_bpm / 60.0 / static_cast<double>(shape.beats_per_bar);
            break;
        case engine::TimeMode::seconds: shape.seconds = r.seconds; break;
        }
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::direction: {
        // Issue #442 (ADR 0466): the edited sound's own.
        const SoundSlot target = target_of(zone, context);
        engine::PlayDirection& d = engine::direction_of(z, target);
        d = static_cast<engine::PlayDirection>(index);
        // Issue #408 (ADR 0434): on a SPEECH sound FWD / REV only, so that a
        // tap toggles them: P-P (the tap after REV) is FWD.
        if (d == engine::PlayDirection::ping_pong && engine::speech_of(zone, target) != nullptr) {
            d = engine::PlayDirection::forward;
        }
        return z;
    }
    case ShapeCtl::tape_mode: // issue #443: the edited sound's
        engine::tape_of(z, target_of(zone, context)).mode = static_cast<engine::TapeMode>(index);
        return z;
    case ShapeCtl::filter_type: z.filter.type = static_cast<engine::FilterType>(index); return z;
    case ShapeCtl::cutoff_mode: z.filter.key = index == 1; return z; // issue #440: each mode keeps its value
    case ShapeCtl::osc_wave: { // issue #169: the sound the controls edit
        auto& o = osc_of(z, target_of(zone, context));
        if (o.on()) {
            o.wave = osc_waves[static_cast<std::size_t>(index)];
        }
        return z;
    }
    // Issue #353: SPEECH's MODE and WORDS.
    case ShapeCtl::speech_mode:
        change_speech(z, target_of(zone, context),
                      [&](engine::SpeechSettings& s) { s.mode = static_cast<engine::SpeechMode>(index); });
        return z;
    case ShapeCtl::speech_words:
        change_speech(z, target_of(zone, context),
                      [&](engine::SpeechSettings& s) { s.words = static_cast<engine::SpeechWords>(index); });
        return z;
    // Issue #185: PLAY, the sound the controls edit (into SLICES with no
    // markers: one slice, S..E). MODE, PARTS and GRID are the view's.
    case ShapeCtl::play:
        return with_play(zone, target_of(zone, context), index == 1 ? engine::PlayMode::slices : engine::PlayMode::keys);
    // Issue #295 (ADR 0337, 0338): CHANNELS of the sound the controls edit,
    // a stereo sample's only (a note takes it at its note on).
    case ShapeCtl::channels: {
        const SoundSlot t = target_of(zone, context);
        if (osc_of(z, t).on() || engine::keymap_of(z, t) != nullptr || !stereo_sample(z, t)) {
            return z;
        }
        auto& shape = t == SoundSlot::b ? z.b.shape : z.shape;
        shape.channels = sound_channel_choices[static_cast<std::size_t>(index)];
        return z;
    }
    default: return z;
    }
}

engine::SamplerZone set_shape_on(const engine::SamplerZone& zone, ShapeCtl ctl, bool on, const ShapeCtlContext& context)
{
    engine::SamplerZone z = zone;
    switch (ctl) {
    case ShapeCtl::loop_on: {
        const SoundSlot target = target_of(zone, context);
        engine::SamplerSound snd = engine::sound_of(z, target);
        const ShapeSound s = shape_sound(zone, target);
        if (!s.present) {
            return z;
        }
        const bool never_set = snd.loop.start == 0 && snd.loop.end < 0;
        if (on && never_set) {
            const double xfade = snd.loop.crossfade_ms;
            snd.loop = engine::default_loop(*s.wave, s.readout, s.snap, s.tempo_bpm, s.beats_per_bar);
            snd.loop.crossfade_ms = xfade;
        }
        snd.loop.on = on;
        engine::set_sound(z, target, snd);
        return z;
    }
    case ShapeCtl::tape_on: engine::tape_of(z, target_of(zone, context)).on = on; return z; // issue #443
    case ShapeCtl::osc_free: { // issue #169
        auto& o = osc_of(z, target_of(zone, context));
        if (o.on()) {
            o.free = on;
        }
        return z;
    }
    // Issue #185: CHOKE and ONE-SHOT of the sound the controls edit.
    case ShapeCtl::slice_choke:
    case ShapeCtl::slice_one_shot: {
        const SoundSlot t = target_of(zone, context);
        if (osc_of(z, t).on()) {
            return z;
        }
        auto& sl = slices_of(z, t);
        (ctl == ShapeCtl::slice_choke ? sl.choke : sl.one_shot) = on;
        return z;
    }
    // Issue #189: KEEP PITCH of the sound the controls edit (a sample with a
    // source; only BARS reads it). The engine stretches it, or plays it
    // tape-style again.
    case ShapeCtl::keep_pitch: {
        const SoundSlot t = target_of(zone, context);
        engine::SamplerSound snd = engine::sound_of(z, t);
        if (snd.source == nullptr || snd.osc.on()) {
            return z;
        }
        snd.shape.keep_pitch = on;
        engine::set_sound(z, t, snd);
        return z;
    }
    default: return z;
    }
}

// ---------------------------------------------------------------------------
// Layout

namespace {

struct Section {
    CtlSection id;
    int width = 0;
};

// `b`: the track has a B, so REMOVE B has its place in A/B (issue #436).
std::array<Section, static_cast<std::size_t>(CtlSection::count)> sections(bool b) noexcept
{
    std::array<Section, static_cast<std::size_t>(CtlSection::count)> out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i].id = static_cast<CtlSection>(i);
    }
    for (const auto& s : specs) {
        if (shape_ctl_place_of(s.id)) {
            continue; // a filter tile: in its amp twin's place (issue #152)
        }
        if (s.id == ShapeCtl::remove_b && !b) {
            continue;
        }
        auto& sec = out[static_cast<std::size_t>(s.section)];
        sec.width += (sec.width > 0 ? shape_ctl::item_gap : 0) + s.width;
    }
    return out;
}

// Sections into rows of `width`: the row of each section. SPEECH's own
// rows aren't in it (layout_speech below).
std::array<int, static_cast<std::size_t>(CtlSection::count)> flow(int width, int& rows, bool b) noexcept
{
    std::array<int, static_cast<std::size_t>(CtlSection::count)> row_of{};
    int x = 0;
    int row = 0;
    for (const auto& s : sections(b)) {
        if (is_speech_section(s.id)) {
            continue;
        }
        const int need = (x > 0 ? shape_ctl::section_gap : 0) + s.width;
        if (x > 0 && x + need > width) {
            ++row;
            x = 0;
        }
        x += (x > 0 ? shape_ctl::section_gap : 0) + s.width;
        row_of[static_cast<std::size_t>(s.id)] = row;
    }
    rows = row + 1;
    return row_of;
}

// ---------------------------------------------------------------------------
// Issue #421 (ADR 0434): a SPEECH sound's layout.

int speech_head_width(SpeechHead h) noexcept
{
    switch (h) {
    case SpeechHead::move: return speech_head::move_w;
    case SpeechHead::colour: return speech_head::colour_w;
    case SpeechHead::robot: return speech_head::robot_w;
    case SpeechHead::count: break;
    }
    return 0;
}

std::span<const ShapeCtl> speech_group_ctls(SpeechHead h) noexcept
{
    switch (h) {
    case SpeechHead::move: return speech_move_ctls;
    case SpeechHead::colour: return speech_colour_ctls;
    case SpeechHead::robot: return speech_robot_ctls;
    case SpeechHead::count: break;
    }
    return {};
}

// A block of the SPEECH layout: the first row (no head), a group (its
// head), or one of SHAPE's other sections.
struct SpeechBlock {
    CtlSection section = CtlSection::speech;
    std::optional<SpeechHead> head;
    int width = 0;
    int row = 0;
    int x = 0;
};

std::vector<SpeechBlock> speech_blocks(bool has_b_sound)
{
    using namespace shape_ctl;
    std::vector<SpeechBlock> out;
    SpeechBlock one;
    for (const auto& p : speech_row_one) {
        if (!speech_twin(p.ctl)) {
            one.width += (one.width > 0 ? item_gap : 0) + p.width;
        }
    }
    out.push_back(one);
    constexpr std::array<std::pair<SpeechHead, CtlSection>, 3> groups{{{SpeechHead::move, CtlSection::speech_move},
                                                                        {SpeechHead::colour, CtlSection::speech_colour},
                                                                        {SpeechHead::robot, CtlSection::speech_robot}}};
    for (const auto& [head, section] : groups) {
        SpeechBlock g;
        g.section = section;
        g.head = head;
        g.width = speech_head_width(head);
        for (const auto c : speech_group_ctls(head)) {
            g.width += item_gap + shape_ctl_spec(c).width;
        }
        out.push_back(g);
    }
    // The rest of SHAPE that SPEECH has (TIME, ROOT, the loop, TEMPO,
    // CHANNELS and WARP have nothing for it).
    const auto all = sections(has_b_sound);
    for (const auto s : {CtlSection::env, CtlSection::new_a, CtlSection::tape, CtlSection::filter, CtlSection::fm,
                         CtlSection::ab}) {
        SpeechBlock b;
        b.section = s;
        b.width = all[static_cast<std::size_t>(s)].width;
        out.push_back(b);
    }
    return out;
}

// The blocks into rows of `width`: the first row alone; the groups from the
// second on (a group without room in its row starts the next); then each of
// the rest in the first row with room for it, else a new row. The rows.
int flow_speech(std::vector<SpeechBlock>& blocks, int width)
{
    using namespace shape_ctl;
    std::vector<int> ends{blocks.front().width, 0};
    for (auto& b : blocks) {
        if (b.section == CtlSection::speech) {
            continue; // row 0, x 0
        }
        if (b.head) {
            auto r = ends.size() - 1;
            if (ends[r] > 0 && ends[r] + speech_head::group_gap + b.width > width) {
                ends.push_back(0);
                ++r;
            }
            b.row = static_cast<int>(r);
            b.x = ends[r] + (ends[r] > 0 ? speech_head::group_gap : 0);
            ends[r] = b.x + b.width;
            continue;
        }
        std::size_t r = 0;
        while (r < ends.size() && ends[r] > 0 && ends[r] + section_gap + b.width > width) {
            ++r;
        }
        if (r == ends.size()) {
            ends.push_back(0);
        }
        b.row = static_cast<int>(r);
        b.x = ends[r] + (ends[r] > 0 ? section_gap : 0);
        ends[r] = b.x + b.width;
    }
    return static_cast<int>(ends.size());
}

ShapeControlsLayout layout_speech(const Rect& area, int page, EnvView env, ShapeSoundView sound)
{
    using namespace shape_ctl;
    ShapeControlsLayout l;
    const int fit = std::max(1, (area.h - top + row_gap) / (row_h + row_gap));
    auto blocks = speech_blocks(sound.b);
    int rows = flow_speech(blocks, area.w);
    if (rows > fit) {
        // Pages: a page button at the right, the blocks flowed in the rest.
        blocks = speech_blocks(sound.b);
        rows = flow_speech(blocks, area.w - page_w - item_gap);
        l.pages = (rows + fit - 1) / fit;
    }
    l.page = std::clamp(page, 0, l.pages - 1);
    l.rows = std::min(rows - l.page * fit, fit);
    const int first = l.page * fit;
    const auto place = [&](ShapeCtl c, int row, int x, int w) {
        l.rects[idx(c)] = {area.x + x, area.y + top + row * (row_h + row_gap), w, row_h};
        l.shown[idx(c)] = true;
    };
    for (const auto& b : blocks) {
        const int row = b.row - first;
        if (row < 0 || row >= fit) {
            continue;
        }
        int x = b.x;
        if (b.section == CtlSection::speech) {
            ShapeCtl last = ShapeCtl::sound;
            for (const auto& p : speech_row_one) {
                if (speech_twin(p.ctl)) {
                    l.rects[idx(p.ctl)] = l.rects[idx(last)]; // B's OCT and cents in A's place
                    l.shown[idx(p.ctl)] = true;
                    continue;
                }
                place(p.ctl, row, x, p.width);
                last = p.ctl;
                x += p.width + item_gap;
            }
        } else if (b.head) {
            const int hw = speech_head_width(*b.head);
            l.heads[static_cast<std::size_t>(*b.head)] = {area.x + x, area.y + top + row * (row_h + row_gap), hw, row_h};
            x += hw;
            for (const auto c : speech_group_ctls(*b.head)) {
                x += item_gap;
                place(c, row, x, shape_ctl_spec(c).width);
                x += shape_ctl_spec(c).width;
            }
        } else {
            bool started = false;
            for (const auto& spec : specs) {
                if (spec.section != b.section || shape_ctl_place_of(spec.id) ||
                    (spec.id == ShapeCtl::remove_b && !sound.b)) {
                    continue;
                }
                x += started ? item_gap : 0;
                started = true;
                place(spec.id, row, x, spec.width);
                x += spec.width;
            }
        }
    }
    // The envelope views' tiles in the amp's places (issue #152, #171, #358).
    for (const auto& spec : specs) {
        if (spec.section != CtlSection::env) {
            continue;
        }
        if (const auto twin = shape_ctl_place_of(spec.id)) {
            l.rects[idx(spec.id)] = l.rects[idx(*twin)];
            l.shown[idx(spec.id)] = l.shown[idx(*twin)];
        }
    }
    for (const auto& spec : specs) {
        if (!shape_ctl_in_view(spec.id, env, sound)) {
            l.shown[idx(spec.id)] = false;
        }
    }
    if (l.pages > 1) {
        l.page_button = {area.right() - page_w, area.y + top, page_w, row_h};
    }
    return l;
}

} // namespace

std::string_view speech_head_text(SpeechHead head) noexcept
{
    switch (head) {
    case SpeechHead::move: return "PITCH\nMOVEMENT";
    case SpeechHead::colour: return "VOICE\nCOLOUR";
    case SpeechHead::robot: return "ROBOT";
    case SpeechHead::count: break;
    }
    return {};
}

std::span<const ShapeCtl> speech_head_controls(SpeechHead head) noexcept
{
    return speech_group_ctls(head);
}

int shape_control_rows(int width, bool b) noexcept
{
    int rows = 1;
    (void)flow(width, rows, b);
    return rows;
}

ShapeControlsLayout layout_shape_controls(const Rect& area, int page, EnvView env, ShapeSoundView sound)
{
    using namespace shape_ctl;
    ShapeControlsLayout l;
    if (area.empty()) {
        return l;
    }
    if (sound.speech && !sound.osc) {
        return layout_speech(area, page, env, sound); // issue #421: its own rows
    }
    const int fit = std::max(1, (area.h - top + row_gap) / (row_h + row_gap));
    int rows = 1;
    auto row_of = flow(area.w, rows, sound.b);
    int width = area.w;
    if (rows > fit) {
        // Pages: a page button at the right, the sections flowed in the rest.
        width = area.w - page_w - item_gap;
        row_of = flow(width, rows, sound.b);
        l.pages = (rows + fit - 1) / fit;
    }
    l.page = std::clamp(page, 0, l.pages - 1);
    l.rows = std::min(rows - l.page * fit, fit);
    const int first = l.page * fit;
    // Place each control.
    std::array<int, static_cast<std::size_t>(CtlSection::count)> x_of{};
    std::array<bool, static_cast<std::size_t>(CtlSection::count)> started{};
    std::vector<int> row_x(static_cast<std::size_t>(rows), 0);
    for (const auto& s : sections(sound.b)) {
        if (is_speech_section(s.id)) {
            continue;
        }
        const auto i = static_cast<std::size_t>(s.id);
        auto& rx = row_x[static_cast<std::size_t>(row_of[i])];
        x_of[i] = rx + (rx > 0 ? section_gap : 0);
        rx = x_of[i] + s.width;
    }
    for (const auto& spec : specs) {
        const auto sec = static_cast<std::size_t>(spec.section);
        const int row = row_of[sec] - first;
        if (row < 0 || row >= fit || shape_ctl_place_of(spec.id) || is_speech_section(spec.section) ||
            (spec.id == ShapeCtl::remove_b && !sound.b)) {
            continue;
        }
        const int x = x_of[sec] + (started[sec] ? item_gap : 0);
        started[sec] = true;
        x_of[sec] = x + spec.width;
        l.rects[idx(spec.id)] = {area.x + x, area.y + top + row * (row_h + row_gap), spec.width, row_h};
        l.shown[idx(spec.id)] = true;
    }
    // Issue #152: the filter's tiles in the amp's places; each view shows its
    // own. Issue #169: an oscillator's controls in the sample's.
    for (const auto& spec : specs) {
        if (const auto twin = shape_ctl_place_of(spec.id)) {
            l.rects[idx(spec.id)] = l.rects[idx(*twin)];
            l.shown[idx(spec.id)] = l.shown[idx(*twin)];
        }
    }
    // Issue #185: MODE spans ROOT's - and +; the readouts' place is the
    // count, then UNDO at its right.
    {
        const Rect down = l.rects[idx(ShapeCtl::root_down)];
        const Rect up = l.rects[idx(ShapeCtl::root_up)];
        if (!down.empty() && !up.empty()) {
            l.rects[idx(ShapeCtl::slice_mode)] = {down.x, down.y, up.right() - down.x, down.h};
        }
        const Rect r = l.rects[idx(ShapeCtl::time_readout)];
        if (!r.empty()) {
            const int undo_w = shape_ctl_spec(ShapeCtl::slice_undo).width;
            l.rects[idx(ShapeCtl::slice_to_clip)] = {r.x, r.y, std::max(0, r.w - undo_w - item_gap), r.h};
            l.rects[idx(ShapeCtl::slice_undo)] = {r.right() - undo_w, r.y, undo_w, r.h};
        }
    }
    // Issue #191: WARP's strip, to its right in its row (before the page
    // button): the count, SENS, AUTO WARP, CLEAR, UNDO. While the view is on
    // it covers the controls there (they are hidden).
    {
        constexpr std::array<ShapeCtl, 5> strip{ShapeCtl::warp_count, ShapeCtl::warp_sens, ShapeCtl::warp_auto,
                                                ShapeCtl::warp_clear, ShapeCtl::warp_undo};
        const Rect w = l.rects[idx(ShapeCtl::warp)];
        const int right = l.pages > 1 ? area.right() - page_w - item_gap : area.right();
        if (!w.empty() && l.shown[idx(ShapeCtl::warp)]) {
            int x = w.right();
            for (const auto c : strip) {
                x += item_gap;
                const int cw = std::max(0, std::min(shape_ctl_spec(c).width, right - x));
                l.rects[idx(c)] = {x, w.y, cw, w.h};
                x += cw;
            }
            if (sound.warp_edit && !sound.osc) {
                const Rect cover{w.right(), w.y, std::max(0, right - w.right()), w.h};
                for (const auto& spec : specs) {
                    const auto i = idx(spec.id);
                    const auto& r = l.rects[i];
                    if (spec.id == ShapeCtl::warp || shape_ctl_place_of(spec.id) == ShapeCtl::warp || r.empty()) {
                        continue;
                    }
                    if (r.x < cover.right() && cover.x < r.right() && r.y < cover.bottom() && cover.y < r.bottom()) {
                        l.shown[i] = false;
                    }
                }
            }
        } else {
            for (const auto c : strip) {
                l.rects[idx(c)] = {};
                l.shown[idx(c)] = false;
            }
        }
    }
    for (const auto& spec : specs) {
        if (!shape_ctl_in_view(spec.id, env, sound)) {
            l.shown[idx(spec.id)] = false;
        }
    }
    if (l.pages > 1) {
        l.page_button = {area.right() - page_w, area.y + top, page_w, row_h};
    }
    return l;
}

TempoStripLayout layout_tempo_strip(const ShapeControlsLayout& layout, const Rect& area)
{
    using namespace shape_ctl;
    TempoStripLayout t;
    const auto i = idx(ShapeCtl::tempo);
    if (!layout.shown[i] || area.empty()) {
        return t;
    }
    const Rect& tile = layout.rects[i];
    const int right = layout.pages > 1 ? area.right() - page_w - item_gap : area.right();
    t.strip = {tile.x, tile.y, std::max(tile.w, right - tile.x), tile.h};
    const int y = tile.y + label_h;
    const int h = tile.h - label_h;
    constexpr int buttons = tempo_strip::halve_w + tempo_strip::double_w + tempo_strip::set_w +
                            tempo_strip::cancel_w + 4 * item_gap;
    const int text_w = std::clamp(t.strip.w - buttons, 0, tempo_strip::text_w);
    int x = t.strip.x;
    const auto next = [&](int w) {
        const Rect r{x, y, w, h};
        x += w + item_gap;
        return r;
    };
    t.text = next(text_w);
    t.halve = next(tempo_strip::halve_w);
    t.dbl = next(tempo_strip::double_w);
    t.set = next(tempo_strip::set_w);
    t.cancel = next(tempo_strip::cancel_w);
    return t;
}

OscStripLayout layout_osc_strip(const ShapeControlsLayout& layout, const Rect& area, SoundSlot slot)
{
    using namespace shape_ctl;
    OscStripLayout s;
    const auto i = idx(slot == SoundSlot::b ? ShapeCtl::osc_into_b : ShapeCtl::osc_into_a);
    if (!layout.shown[i] || area.empty()) {
        return s;
    }
    const Rect& tile = layout.rects[i];
    const int right = layout.pages > 1 ? area.right() - page_w - item_gap : area.right();
    const int w = osc_strip::osc_w + osc_strip::speech_w + osc_strip::cancel_w + 2 * item_gap;
    const int x = std::max(area.x, std::min(tile.x, right - w));
    s.strip = {x, tile.y, w, tile.h};
    const int y = tile.y + label_h;
    const int h = tile.h - label_h;
    s.osc = {x, y, osc_strip::osc_w, h};
    s.speech = {s.osc.right() + item_gap, y, osc_strip::speech_w, h};
    s.cancel = {s.speech.right() + item_gap, y, osc_strip::cancel_w, h};
    return s;
}

bool osc_strip_covers(const OscStripLayout& strip, const Rect& r) noexcept
{
    return tempo_strip_covers(TempoStripLayout{strip.strip, {}, {}, {}, {}, {}}, r);
}

bool tempo_strip_covers(const TempoStripLayout& strip, const Rect& r) noexcept
{
    const Rect& s = strip.strip;
    return !s.empty() && !r.empty() && r.x < s.right() && s.x < r.right() && r.y < s.bottom() && s.y < r.bottom();
}

// ---------------------------------------------------------------------------
// Panel knobs (issue #237)

std::optional<ShapeGroup> shape_section_group(CtlSection section) noexcept
{
    switch (section) {
    case CtlSection::time:
    case CtlSection::root: return ShapeGroup::pitch;
    case CtlSection::play:
    case CtlSection::channels: return ShapeGroup::loop; // issue #295: how the sound plays
    case CtlSection::env: return ShapeGroup::env;
    case CtlSection::warp: return ShapeGroup::warp;
    case CtlSection::tape: return ShapeGroup::tape;
    case CtlSection::filter: return ShapeGroup::filter;
    case CtlSection::fm: return ShapeGroup::fm;
    case CtlSection::ab: return ShapeGroup::ab;
    case CtlSection::speech: return ShapeGroup::speech; // issue #421
    case CtlSection::speech_move: return ShapeGroup::speech_move;
    case CtlSection::speech_colour: return ShapeGroup::speech_colour;
    case CtlSection::speech_robot: return ShapeGroup::speech_robot;
    case CtlSection::tempo:
    case CtlSection::new_a:
    case CtlSection::count: break;
    }
    return std::nullopt;
}

std::optional<ShapeGroup> shape_ctl_group(ShapeCtl ctl, ShapeSoundView sound) noexcept
{
    // Issue #421: SPEECH's first row takes SOUND, DIRECTION, OCT, CENTS and VARI.
    if (sound.speech && !sound.osc) {
        for (const auto& p : speech_row_one) {
            if (p.ctl == ctl) {
                return ShapeGroup::speech;
            }
        }
    }
    return shape_section_group(shape_ctl_spec(ctl).section);
}

std::string_view shape_group_id(ShapeGroup group) noexcept
{
    switch (group) {
    case ShapeGroup::pitch: return "shape_pitch";
    case ShapeGroup::loop: return "shape_loop";
    case ShapeGroup::env: return "shape_env";
    case ShapeGroup::warp: return "shape_warp";
    case ShapeGroup::tape: return "shape_tape";
    case ShapeGroup::filter: return "shape_filter";
    case ShapeGroup::fm: return "shape_fm";
    case ShapeGroup::ab: return "shape_ab";
    case ShapeGroup::speech: return "shape_speech";
    case ShapeGroup::speech_move: return "shape_speech_move";
    case ShapeGroup::speech_colour: return "shape_speech_colour";
    case ShapeGroup::speech_robot: return "shape_speech_robot";
    case ShapeGroup::count: break;
    }
    return {};
}

std::optional<KnobControlKind> shape_knob_kind(ShapeCtl ctl)
{
    switch (shape_ctl_spec(ctl).kind) {
    case CtlKind::tile:
    case CtlKind::slider: return KnobControlKind{};
    case CtlKind::choice: return choice_kind(shape_ctl_choices(ctl)); // issue #241
    case CtlKind::on: return KnobControlKind::toggle();
    case CtlKind::tap:
    case CtlKind::display: break; // buttons (KEEP PITCH, WARP's view too) and readouts
    }
    return std::nullopt;
}

std::vector<ShapeCtl> shape_group_controls(ShapeGroup group, EnvView env, ShapeSoundView sound)
{
    // Issue #241 (ADR 0279): the continuous controls, the choices and the ON
    // squares, in reading order: the sections' order, then each control's
    // place left to right (a twin, such as a filter or FM tile, an
    // oscillator's or SLICES' control, at the place it takes; the specs are
    // in place order within a section, and only one twin of a place is in a
    // view).
    std::vector<ShapeCtl> out;
    const auto wanted = [&](ShapeCtl c) {
        return shape_knob_kind(c) && shape_ctl_in_view(c, env, sound) && shape_ctl_group(c, sound) == group;
    };
    // Issue #421 (ADR 0434): SPEECH's rows in their places' order.
    if (group == ShapeGroup::speech) {
        for (const auto& p : speech_row_one) {
            if (wanted(p.ctl)) {
                out.push_back(p.ctl);
            }
        }
        return out;
    }
    for (const auto head : {SpeechHead::move, SpeechHead::colour, SpeechHead::robot}) {
        if (shape_section_group(shape_ctl_spec(speech_group_ctls(head).front()).section) == group) {
            for (const auto c : speech_group_ctls(head)) {
                if (wanted(c)) {
                    out.push_back(c);
                }
            }
            return out;
        }
    }
    for (const auto section : {CtlSection::time, CtlSection::root, CtlSection::play, CtlSection::tempo,
                               CtlSection::env, CtlSection::new_a, CtlSection::channels, CtlSection::warp,
                               CtlSection::tape,
                               CtlSection::filter, CtlSection::fm, CtlSection::ab}) {
        if (shape_section_group(section) != group) {
            continue;
        }
        const auto first = out.size();
        for (const auto& s : specs) {
            if (s.section == section && wanted(s.id)) {
                out.push_back(s.id);
            }
        }
        const auto place = [](ShapeCtl c) { return idx(shape_ctl_place_of(c).value_or(c)); };
        std::stable_sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
                         [&](ShapeCtl a, ShapeCtl b) { return place(a) < place(b); });
    }
    if (group == ShapeGroup::env && env == EnvView::pitch) {
        // Issue #358 (ADR 0378): Pitch is K1, P.Decay K2; the switch after them.
        std::stable_partition(out.begin(), out.end(), [](ShapeCtl c) { return c != ShapeCtl::envelope; });
    }
    if (group == ShapeGroup::filter) {
        // Issue #440: the HZ / KEY switch after Env, so Filter, Cutoff, Reso
        // and Env stay on knobs 1-4.
        std::stable_partition(out.begin(), out.end(), [](ShapeCtl c) { return c != ShapeCtl::cutoff_mode; });
    }
    return out;
}

std::vector<KnobPanel> shape_knob_panels(const ShapeControlsLayout& layout, const std::array<bool, shape_ctl_count>& visible,
                                         EnvView env, ShapeSoundView sound)
{
    std::vector<KnobPanel> out;
    for (std::size_t g = 0; g < shape_group_count; ++g) {
        const auto group = static_cast<ShapeGroup>(g);
        const auto ctls = shape_group_controls(group, env, sound);
        if (ctls.empty()) {
            continue; // nothing for the knobs: not a panel
        }
        KnobPanel p;
        p.id = std::string(shape_group_id(group));
        p.follows_track = true;
        p.controls.reserve(ctls.size());
        p.kinds.reserve(ctls.size());
        p.control_rects.reserve(ctls.size());
        bool any = false;
        for (const auto c : ctls) {
            p.add(shape_action_name(c), shape_knob_kind(c).value_or(KnobControlKind{}));
            const bool shown = visible[idx(c)];
            p.control_rects.push_back(shown ? layout.rects[idx(c)] : Rect{});
            any = any || shown;
        }
        // The areas: per row, every visible control of the group's sections
        // (its choices, squares and taps too: a tap there focuses it).
        const auto add = [&](const Rect& r) {
            any = true;
            auto it = std::find_if(p.areas.begin(), p.areas.end(), [&](const Rect& a) {
                return a.y + shape_panel_pad == r.y; // the same row
            });
            if (it == p.areas.end()) {
                p.areas.push_back({r.x - shape_panel_pad, r.y - shape_panel_pad, r.w + 2 * shape_panel_pad,
                                   r.h + 2 * shape_panel_pad});
                return;
            }
            const int x = std::min(it->x, r.x - shape_panel_pad);
            const int right = std::max(it->right(), r.right() + shape_panel_pad);
            const int bottom = std::max(it->bottom(), r.bottom() + shape_panel_pad);
            *it = {x, it->y, right - x, bottom - it->y};
        };
        for (const auto& s : specs) {
            const auto i = idx(s.id);
            const Rect& r = layout.rects[i];
            if (shape_ctl_group(s.id, sound) != group || !visible[i] || r.empty()) {
                continue;
            }
            add(r);
        }
        // Issue #421: a SPEECH group's head too (shown with its controls).
        for (const auto head : {SpeechHead::move, SpeechHead::colour, SpeechHead::robot}) {
            const Rect& r = layout.heads[static_cast<std::size_t>(head)];
            if (any && !r.empty() &&
                shape_section_group(shape_ctl_spec(speech_group_ctls(head).front()).section) == group) {
                add(r);
            }
        }
        if (!any) {
            p.areas.clear();
            p.control_rects.clear();
        }
        std::sort(p.areas.begin(), p.areas.end(), [](const Rect& a, const Rect& b) { return a.y < b.y; });
        out.push_back(std::move(p));
    }
    return out;
}

std::string shape_wave_panel_id(SoundSlot slot)
{
    return slot == SoundSlot::b ? "shape_wave_b" : "shape_wave_a";
}

std::vector<std::string> shape_wave_knob_controls(const ShapeSound& sound, SoundSlot slot)
{
    std::vector<std::string> out;
    if (!sound.present || !sound.shapeable || sound.is_osc() || sound.is_keymap() || sound.frames <= 0) {
        return out;
    }
    out.push_back(shape_handle_action_name(Handle::start, slot));
    out.push_back(shape_handle_action_name(Handle::end, slot));
    if (sound.loop_on) {
        out.push_back(shape_handle_action_name(Handle::loop_start, slot));
        out.push_back(shape_handle_action_name(Handle::loop_end, slot));
    }
    return out;
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string shape_action_name(ShapeCtl ctl)
{
    return "shape_" + std::string(shape_ctl_spec(ctl).name);
}

std::string shape_handle_action_name(Handle handle, SoundSlot slot, EnvView env)
{
    std::string s = slot == SoundSlot::b ? "shape_b_" : "shape_a_";
    // The view's tile (issue #152; FM: issue #171).
    const auto tile = [env](ShapeCtl amp, ShapeCtl filter, ShapeCtl fm) {
        return shape_action_name(env == EnvView::filter ? filter : env == EnvView::fm ? fm : amp);
    };
    switch (handle) {
    case Handle::start: return s + "start";
    case Handle::end: return s + "end";
    case Handle::loop_start: return s + "loop_start";
    case Handle::loop_end: return s + "loop_end";
    case Handle::attack: return tile(ShapeCtl::attack, ShapeCtl::filter_attack, ShapeCtl::fm_attack);
    case Handle::decay: return tile(ShapeCtl::decay, ShapeCtl::filter_decay, ShapeCtl::fm_decay);
    case Handle::release: return tile(ShapeCtl::release, ShapeCtl::filter_release, ShapeCtl::fm_release);
    case Handle::pitch: return shape_action_name(ShapeCtl::pitch_decay); // issue #358
    case Handle::none: break;
    }
    return {};
}

std::optional<ShapeAction> parse_shape_action(std::string_view name)
{
    if (name == shape_zoom_action || name == shape_scroll_action) {
        ShapeAction a;
        a.view = name == shape_zoom_action ? ShapeAction::View::zoom : ShapeAction::View::scroll;
        return a;
    }
    if (name == shape_page_action) {
        ShapeAction a;
        a.page = true;
        return a;
    }
    if (name == shape_tempo_set_action) { // issue #174
        ShapeAction a;
        a.tempo_set = true;
        return a;
    }
    // Issue #353.
    const auto speech = [](ShapeAction::Speech what, SoundSlot slot = SoundSlot::a) {
        ShapeAction a;
        a.speech = what;
        a.slot = slot;
        return a;
    };
    if (name == shape_speech_into_a_action || name == shape_speech_into_b_action) {
        return speech(ShapeAction::Speech::into, name == shape_speech_into_b_action ? SoundSlot::b : SoundSlot::a);
    }
    if (name == shape_speech_voice_action) {
        return speech(ShapeAction::Speech::voice);
    }
    if (name == shape_speech_language_action) {
        return speech(ShapeAction::Speech::language);
    }
    if (name == shape_speech_undo_action) {
        return speech(ShapeAction::Speech::undo);
    }
    for (const auto& s : specs) {
        if (s.kind != CtlKind::display && name == shape_action_name(s.id)) {

            ShapeAction a;
            a.ctl = s.id;
            return a;
        }
    }
    for (const auto slot : {SoundSlot::a, SoundSlot::b}) {
        for (const auto h : {Handle::start, Handle::end, Handle::loop_start, Handle::loop_end}) {
            if (name == shape_handle_action_name(h, slot)) {
                ShapeAction a;
                a.handle = h;
                a.slot = slot;
                return a;
            }
        }
    }
    return std::nullopt;
}

bool is_shape_value_action(std::string_view name)
{
    const auto a = parse_shape_action(name);
    if (!a || a->page || a->tempo_set || a->speech != ShapeAction::Speech::none) {
        return false;
    }
    if (a->handle != Handle::none || a->view != ShapeAction::View::none) {
        return true;
    }
    const auto kind = shape_ctl_spec(*a->ctl).kind;
    return kind == CtlKind::tile || kind == CtlKind::slider;
}

engine::SamplerZone set_shape_handle(const engine::SamplerZone& zone, Handle handle, SoundSlot slot, float normal)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present) {
        return zone;
    }
    const double frame = static_cast<double>(std::clamp(normal, 0.0f, 1.0f)) * static_cast<double>(s.frames);
    // Free, like a drag without SHIFT (ADR 0126).
    return drag_handle(zone, slot, handle, frame, static_cast<double>(zone.amp.sustain_level), false);
}

std::optional<float> shape_handle_normal(const engine::SamplerZone& zone, Handle handle, SoundSlot slot)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present || s.frames <= 0) {
        return std::nullopt;
    }
    std::int64_t frame = 0;
    switch (handle) {
    case Handle::start: frame = s.start; break;
    case Handle::end: frame = s.end; break;
    case Handle::loop_start: frame = s.loop_start; break;
    case Handle::loop_end: frame = s.loop_end; break;
    default: return std::nullopt;
    }
    return std::clamp(static_cast<float>(static_cast<double>(frame) / static_cast<double>(s.frames)), 0.0f, 1.0f);
}

} // namespace pun::ui
