// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// PREVIEW (issue #449; ADR 0471 item 5, 0474 item 4, 0475 as built): FROM
// SET's preview of a sound or a clip of another set, before it is copied.
//
// The preview is rendered ahead, then played. A render (control thread, a
// worker in the app) puts what is heard into an engine of its own
// (ExportRender: a fresh Engine, no device, the live one untouched), so it
// sounds exactly as the other set plays it: every sound kind (samples,
// keymaps, oscillators, SPEECH), SHAPE (envelopes, filter, FM, tape,
// direction, KEEP PITCH), and for a clip the track's MIDI FX, ARP and GLIDE
// included. The live engine then only plays the rendered audio
// (Engine::start_preview): one preallocated player, nothing allocated,
// locked or waited for on the audio thread (ADR 0003).
//
// - render_sound_preview: the sound (A or B) alone with its track's SHAPE,
//   one note at C3 (MIDI 60, velocity 100), held for the sound's length (a
//   sample's S..E as recorded, within 0.25..8 s; 2 s for an oscillator,
//   keymap or SPEECH), then its release until silence (at most 30 s).
//   Unity level, centre, no MIDI FX or TRACK FX. Played once.
// - render_clip_preview: the clip looped with its track's sound, SHAPE,
//   Level, Pan, VARI and MIDI FX; not its TRACK FX or COMP, MUTE or SOLO.
//   At the given tempo and meter (the live set's), the clip's tick 0 on a
//   bar line. Two passes are rendered: the first is played once from the
//   start, then the second loops (it carries the first's release tails
//   across the seam, so the loop sounds as the clip playing on does).
//
// The master COMP and LIMIT are off in both: the preview is heard as the
// sound is, like the audition (it joins CUE, or MAIN after the LIMIT).
//
// Not followed while it plays: a tempo or meter change (a new tap renders
// at the new one), the other set's modulators (not copied either, ADR 0471).

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/set_state.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pun::engine {

// What the live player plays. Immutable once handed to the engine.
struct PreviewAudio {
    std::vector<float> left;
    std::vector<float> right; // as long as left
    double sample_rate = 0.0; // the rate rendered at; the engine plays it only at its own
    // Looping: after the first pass ([0, size)) the frames [loop_start,
    // size) repeat. Not looping: played once.
    bool loop = false;
    std::int64_t loop_start = 0;
    // Where it starts while the transport runs (playing, armed, counting
    // in): bar (the next bar line), beat (the next beat), immediate (at
    // once; project reads as bar). While stopped: at once, always.
    LaunchQuantize quantize = LaunchQuantize::immediate;
    // The clip's length in beats (0 for a sound): for a playhead.
    std::uint32_t beats = 0;
    // The caller's tag, echoed by Engine::preview_status (0: none).
    std::uint32_t id = 0;

    [[nodiscard]] std::int64_t frames() const noexcept { return static_cast<std::int64_t>(left.size()); }
    [[nodiscard]] std::int64_t loop_frames() const noexcept { return frames() - loop_start; }
};

enum class PreviewState : std::uint8_t {
    off,     // nothing (stopped, done, or never started)
    waiting, // for its quantize point
    playing,
};

// Engine::preview_status(): as of the last block.
struct PreviewStatus {
    std::uint32_t id = 0;          // PreviewAudio::id of the audio taken last (also once off: it ended or was cut; 0: none)
    PreviewState state = PreviewState::off;
    std::int64_t position = 0;     // frames into its audio (looping: within it, the seam wrapped)
    bool on_cue = false;           // heard on CUE (else MAIN)
};

struct PreviewSetup {
    double sample_rate = 48000.0; // the live engine's
    double tempo_bpm = 120.0;     // the live set's
    std::uint32_t beats_per_bar = 4;
    LaunchQuantize quantize = LaunchQuantize::bar; // a clip's (PreviewAudio::quantize)
    std::uint32_t id = 0;                          // PreviewAudio::id
    // Checked between blocks and pitch-cache keys: true stops the render
    // (the result is empty). nullptr: never.
    const std::atomic<bool>* cancel = nullptr;
    // Debug builds: the offline engine's audio-thread violations (ExportSettings).
    ViolationHandler violation_handler = nullptr;
    void* violation_context = nullptr;
};

struct PreviewRender {
    std::unique_ptr<PreviewAudio> audio; // nullptr: nothing to hear, cancelled or failed
    std::string error;                   // failed: why (ExportResult::error)
};

// The sound A or B of `track` at C3 (see the top of this file). Nothing
// (no audio) for a slot without a sound.
[[nodiscard]] PreviewRender render_sound_preview(const SetTrack& track, SoundSlot slot, const PreviewSetup& setup);

// `clip` looped with `track`'s sound and `channel`'s Level, Pan, VARI and
// MIDI FX (its TRACK FX, COMP, MUTE and SOLO left out). Nothing for an empty
// track.
[[nodiscard]] PreviewRender render_clip_preview(const SetTrack& track, const SetChannel& channel,
                                                const ClipContents& clip, const PreviewSetup& setup);

// Whether the slot holds a sound (a sample, keymap, oscillator or SPEECH).
[[nodiscard]] bool has_preview_sound(const SetTrack& track, SoundSlot slot) noexcept;

} // namespace pun::engine
