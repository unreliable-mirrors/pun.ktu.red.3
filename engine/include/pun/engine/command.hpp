// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Commands from the UI/control thread to the audio thread (ADR 0003,
// issue #2). Fixed-size, trivially copyable, carried by CommandQueue.
//
// Read a Command by switching on `type` and then reading only the matching
// member of `payload`. Build one with the make_* functions.

#include <pun/engine/clip.hpp>
#include <pun/engine/spsc_queue.hpp>

#include <cstdint>
#include <type_traits>

namespace pun::engine {

using ParameterId = std::uint32_t;

enum class CommandType : std::uint8_t {
    note_on,
    note_off,
    set_parameter,
    transport,
    set_tempo,
    stop_take, // STOP on a track: arm, or keep at once while armed (issue #14)
    play_clip, // the clip a track plays, or none (issue #32)
    launch_clip, // launch or stop a clip on a track, quantized (issue #33)
    rec,       // ● REC on a track: arm, stop at the bar line, stop at once, or disarm (issue #36)
    repoint_clip, // a track's clip id becomes another, seamlessly (shared clips, issue #39)
    panic,        // PANIC / PANIC HOLD (issue #53): every note off; HOLD also clears the tails
    launch_scene, // launch a scene on every track, or STOP ALL, at one quantize point (issue #59)
    launch_cell,  // launch a scene cell: its clip on its track, quantized, tagged with its scene (issue #75)
    clear_track,  // a cleared track's sound (issue #92): its voices end, its STOP disarms
    audition,     // the audition voice's start / move / stop (issue #105; Engine::start_audition)
    modulation,   // a change to the modulation bank (issue #108; Engine::set_modulator, assign_modulation, ...)
    chain,        // the SONG CHAIN: play from a step, jump, next / previous, RESUME (issue #145)
    analysis_tap, // a spectrum analysis tap starts or stops (issue #223; Engine::add_analysis_tap, drop_analysis_tap)
    join_track,   // DUPLICATE: a track's copy joins what the original plays, in sync (issue #232; Engine::duplicate_track)
    set_beats_per_bar, // the meter, 3/4 or 4/4, from the grid's next bar line (issue #281, ADR 0323)
    hear,              // HEAR: start or stop the HEAR player (issue #327, ADR 0362; Engine::start_hear)
    print_clip,        // PRINT FX: a track's clip becomes its print at its loop start, MIDI FX OFF (issue #446)
};

enum class TransportAction : std::uint8_t {
    start,
    stop,
};

// Which track a note goes to (issue #29): `to_selected_track` (live input,
// the default) is the selected track at the note on (Engine::select_track),
// and for a note off the track its note on went to, whatever is selected
// by then; another value is that track.
inline constexpr std::uint8_t to_selected_track = 0xFF;

struct NoteOnCommand {
    std::uint8_t note;  // MIDI note number, 0-127
    std::uint8_t track; // to_selected_track, or a track (issue #29)
    float velocity;     // 0.0-1.0
};

struct NoteOffCommand {
    std::uint8_t note;
    std::uint8_t track; // to_selected_track (where its note on went), or a track (issue #29)
};

struct SetParameterCommand {
    ParameterId parameter;
    float value;
};

struct TransportCommand {
    TransportAction action; // start: PLAY from bar 1 on the grid's next bar line; stop: stop at once (issue #30)
    // start: the count-in (issue #78; Engine::set_count_in_bars) runs first.
    // False (REC starting the transport): no count-in, and one in progress
    // ends: the transport arms for the next bar line.
    bool count_in;
};

struct SetTempoCommand {
    double bpm; // quarter notes per minute; the clock ignores values it cannot follow
};

// The meter (issue #281, ADR 0323): beats (quarter notes) per bar, 3 or 4;
// the clock ignores other values. It starts at the grid's next bar line.
struct SetBeatsPerBarCommand {
    std::uint32_t beats_per_bar;
};

// STOP pressed on a track (issue #14, ADR 0021). Not armed: arms, and the
// take is kept at the next bar line. Armed: keeps the take at once, cut at
// the sample this command is due.
//
// Issue #98 (ADR 0121): KEEP N BARS is the same press with `bars` set (1, 2,
// 4 or 8; 0: the track's take length, as STOP); REC (`rec` true) starts a
// take at the sample this command is due, and the next REC stops it there.
struct StopTakeCommand {
    std::uint32_t track;
    std::uint8_t into; // the sound the take goes into: 0 A (STOP), 1 B (STOP INTO B, issue #17)
    std::uint8_t bars; // KEEP N BARS: N; 0: the track's take length
    bool rec;          // REC: start, or stop and keep (issue #98)
};

// The clip a track plays (issue #32): looping, in phase with the transport,
// from the frame this command is due. clip 0 (no_clip): the track stops
// playing a clip (its clip notes get their note offs there).
struct PlayClipCommand {
    std::uint32_t clip; // ClipId (clip.hpp)
    std::uint8_t track;
};

// Launch a clip on a track, or stop the track's clip (clip 0), at the next
// quantize point (issue #33; engine.hpp). quantize: a LaunchQuantize
// (clip.hpp); project (0) takes the clip's own, else the project's, as they
// are when the command is due.
struct LaunchClipCommand {
    std::uint32_t clip;     // ClipId; 0: stop
    std::uint8_t track;
    std::uint8_t quantize;  // LaunchQuantize
};

// ● REC on a track (issue #36; record.hpp): what it does depends on the
// track's REC phase when it is due.
struct RecCommand {
    std::uint32_t track;
};

// A track's clip `from` becomes `to` (issue #39): the clip it plays, or the
// launch it has pending, keeps its position, its sounding notes and its
// phase; only the id it looks up changes (the copy an edit of a shared clip
// made, or the original again on undo). Ids above 2^24 - 1 can't be sent
// (Engine::repoint refuses them).
struct RepointClipCommand {
    std::uint32_t from;          // ClipId
    std::uint32_t to : 24;       // ClipId
    std::uint32_t track : 8;
};

// PRINT FX (issue #446, ADR 0469): the track's clip `from` becomes `to` (its
// print) at `from`'s next loop start while the track plays it, else at once,
// and the MIDI FX in `slots` (a bit each) switch OFF there. Resolved as one
// repoint of the track (counted with them). Ids above 2^24 - 1 can't be
// sent (Engine::print_midi_fx refuses them).
struct PrintClipCommand {
    std::uint32_t from : 24;  // ClipId
    std::uint32_t slots : 8;
    std::uint32_t to : 24;    // ClipId
    std::uint32_t track : 8;
};

// PANIC (issue #53, ADR 0066): every voice on every track gets its note off
// (into its release), sustain released, the clips' sounding notes off (the
// clips play on); the transport is untouched. `hold` (PANIC HOLD) also
// silences the tracks over 10 ms, then cuts the voices, clears the DELAY and
// REVERB tails, resets the FX chains' state and every gain reduction, and
// fades the tracks back in. The note offs come at the command's frame; the
// HOLD fade starts with its block's mix (Engine::panic_hold).
struct PanicCommand {
    bool hold;
};

// Launch a scene (issue #59; engine.hpp): every track takes its slot at one
// quantize point. scene 0 (no_scene): STOP ALL. `generation`: the scene
// store's publish count (24 bits) when it was sent: a snapshot that new or
// newer without the scene means it was deleted (the launch is cancelled);
// an older one means it isn't there yet (the launch waits for it).
struct LaunchSceneCommand {
    std::uint32_t scene;            // SceneId; 0: STOP ALL
    std::uint32_t generation : 24;
    std::uint32_t quantize : 8;     // LaunchQuantize; project: the scene's own, else the project's
};

// Launch one scene cell (issue #75; engine.hpp): `clip`, the slot's clip when
// it was sent, on `track` as a launch_clip, the track tagged with `scene`
// (24 bits; 0: untagged) like a scene launch's, so an edit from that cell
// moves the track with the slot (ADR 0099).
struct LaunchCellCommand {
    std::uint32_t clip;          // ClipId; 0: stop
    std::uint32_t scene : 24;    // SceneId
    std::uint32_t track : 5;     // < 32 tracks (VoicePositionEvent::track_mask)
    std::uint32_t quantize : 3;  // LaunchQuantize
};

// The audio side of Engine::clear_track_sound (issue #92): the track's
// sounding clip notes get their note offs, every voice of the track ends
// within Engine::panic_release_ms (a shorter release runs as it is), and a
// STOP armed on it disarms. Nothing else changes.
struct ClearTrackCommand {
    std::uint8_t track;
};

// The audition voice (issue #105): the request it stands for waits in the
// Engine's audition queue (a region does not fit in a Command); `serial`
// pairs the two. Sent by Engine::start_audition / move_audition /
// stop_audition, always due at once (offset 0), so they apply in order.
struct AuditionCommand {
    std::uint32_t serial;
};

// The modulation bank (issue #108, ADR 0135): the request it stands for
// (mod_matrix.hpp: ModRequest) waits in the Engine's modulation queue;
// `serial` pairs the two. Always due at once (offset 0), so they apply in
// order.
// HEAR (issue #327, ADR 0362): Engine::start_hear (start, `clip` with
// `track`'s sound) and stop_hear. Always due at once (offset 0).
struct HearCommand {
    std::uint32_t clip; // ClipId (clip.hpp)
    std::uint8_t track;
    bool start;
};

struct ModulationCommand {
    std::uint32_t serial;
};

// The SONG CHAIN (issue #145, ADR 0170; Engine::play_chain ...). `step`: the
// step index for play and jump.
enum class ChainAction : std::uint8_t {
    play,     // play from `step`
    jump,     // jump to `step` on the next bar line
    next,     // the step after the playing (or cued) one
    previous, // the step before it
    resume,   // RESUME after HELD
};

struct ChainCommand {
    ChainAction action;
    std::uint16_t step;
};

// A spectrum analysis tap (issue #223, ADR 0249; analysis_tap.hpp), sent by
// Engine::add_analysis_tap / drop_analysis_tap, always due at once. `on`:
// tap `id` starts in `slot` at `point` (`track` for a track's PRE or POST),
// its ring already allocated; off: the slot's tap `id` stops (another id
// there is left alone).
struct AnalysisTapCommand {
    std::uint32_t id;
    std::uint8_t slot;
    std::uint8_t point; // AnalysisPoint
    std::uint8_t track;
    bool on;
};

// DUPLICATE (issue #232, ADR 0268; Engine::duplicate_track): track `dst`,
// the copy of track `src`, joins what src plays. Sent twice, always due at
// once (offset 0), so both apply on the same frame:
//   - `pending` false: dst's channel, if MUTED, settles at once (no fade
//     out of the gain it had); then, if src plays `from` (not no_clip),
//     dst plays `to` from where src is: the same origin and position, so
//     its next note on is src's (no sounding notes are copied).
//   - `pending` true: if src has a launch of `from` waiting (no_clip: a
//     stop), dst waits with a launch of `to` the same way (its quantize,
//     its scene); if that launch has landed meanwhile (src plays `from`),
//     dst joins it as above.
// Ids above 2^24 - 1 can't be sent (Engine::duplicate_track leaves the copy
// stopped then).
struct JoinTrackCommand {
    std::uint32_t from : 24;   // ClipId: src's
    std::uint32_t src : 5;     // < 32 tracks (VoicePositionEvent::track_mask)
    std::uint32_t pending : 1;
    std::uint32_t to : 24;     // ClipId: dst's copy of `from`
    std::uint32_t dst : 5;
};

struct Command {
    CommandType type;
    // Sample-accurate timing (ADR 0003, 0016): delay in samples from the start
    // of the engine block in which the audio thread takes the command off the
    // queue. 0 = "as soon as possible" (the start of the next block), which is
    // what live input from the UI uses. An offset at or beyond that block's
    // length is not clamped: the engine holds the command and applies it at
    // exactly that sample in a later block (see Engine).
    std::uint32_t sample_offset;
    union Payload {
        NoteOnCommand note_on;
        NoteOffCommand note_off;
        SetParameterCommand set_parameter;
        TransportCommand transport;
        SetTempoCommand set_tempo;
        SetBeatsPerBarCommand set_beats_per_bar;
        StopTakeCommand stop_take;
        PlayClipCommand play_clip;
        LaunchClipCommand launch_clip;
        RecCommand rec;
        RepointClipCommand repoint_clip;
        PrintClipCommand print_clip;
        PanicCommand panic;
        LaunchSceneCommand launch_scene;
        LaunchCellCommand launch_cell;
        ClearTrackCommand clear_track;
        AuditionCommand audition;
        ModulationCommand modulation;
        ChainCommand chain;
        AnalysisTapCommand analysis_tap;
        JoinTrackCommand join_track;
        HearCommand hear;
    } payload;

    [[nodiscard]] static constexpr Command make_note_on(std::uint8_t note, float velocity,
                                                        std::uint32_t sample_offset = 0,
                                                        std::uint8_t track = to_selected_track) noexcept
    {
        Command c{CommandType::note_on, sample_offset, {}};
        c.payload.note_on = NoteOnCommand{note, track, velocity};
        return c;
    }

    [[nodiscard]] static constexpr Command make_note_off(std::uint8_t note,
                                                         std::uint32_t sample_offset = 0,
                                                         std::uint8_t track = to_selected_track) noexcept
    {
        Command c{CommandType::note_off, sample_offset, {}};
        c.payload.note_off = NoteOffCommand{note, track};
        return c;
    }

    [[nodiscard]] static constexpr Command make_set_parameter(ParameterId parameter, float value,
                                                              std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::set_parameter, sample_offset, {}};
        c.payload.set_parameter = SetParameterCommand{parameter, value};
        return c;
    }

    [[nodiscard]] static constexpr Command make_transport(TransportAction action,
                                                          std::uint32_t sample_offset = 0,
                                                          bool count_in = true) noexcept
    {
        Command c{CommandType::transport, sample_offset, {}};
        c.payload.transport = TransportCommand{action, count_in};
        return c;
    }

    [[nodiscard]] static constexpr Command make_set_tempo(double bpm, std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::set_tempo, sample_offset, {}};
        c.payload.set_tempo = SetTempoCommand{bpm};
        return c;
    }

    [[nodiscard]] static constexpr Command make_set_beats_per_bar(std::uint32_t beats_per_bar,
                                                                  std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::set_beats_per_bar, sample_offset, {}};
        c.payload.set_beats_per_bar = SetBeatsPerBarCommand{beats_per_bar};
        return c;
    }

    [[nodiscard]] static constexpr Command make_stop_take(std::uint32_t track, std::uint32_t sample_offset = 0,
                                                          std::uint8_t into = 0, std::uint8_t bars = 0) noexcept
    {
        Command c{CommandType::stop_take, sample_offset, {}};
        c.payload.stop_take = StopTakeCommand{track, into, bars, false};
        return c;
    }

    // REC (issue #98): starts a take on the track, or stops and keeps it.
    [[nodiscard]] static constexpr Command make_take_rec(std::uint32_t track, std::uint32_t sample_offset = 0,
                                                         std::uint8_t into = 0) noexcept
    {
        Command c{CommandType::stop_take, sample_offset, {}};
        c.payload.stop_take = StopTakeCommand{track, into, 0, true};
        return c;
    }

    [[nodiscard]] static constexpr Command make_play_clip(std::uint8_t track, std::uint32_t clip,
                                                          std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::play_clip, sample_offset, {}};
        c.payload.play_clip = PlayClipCommand{clip, track};
        return c;
    }

    [[nodiscard]] static constexpr Command make_launch_clip(std::uint8_t track, std::uint32_t clip,
                                                            LaunchQuantize quantize = LaunchQuantize::project,
                                                            std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::launch_clip, sample_offset, {}};
        c.payload.launch_clip = LaunchClipCommand{clip, track, static_cast<std::uint8_t>(quantize)};
        return c;
    }

    [[nodiscard]] static constexpr Command make_rec(std::uint32_t track, std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::rec, sample_offset, {}};
        c.payload.rec = RecCommand{track};
        return c;
    }

    [[nodiscard]] static constexpr Command make_repoint_clip(std::uint8_t track, std::uint32_t from,
                                                             std::uint32_t to) noexcept
    {
        Command c{CommandType::repoint_clip, 0, {}};
        c.payload.repoint_clip = RepointClipCommand{from, to & 0xFFFFFFu, track};
        return c;
    }

    [[nodiscard]] static constexpr Command make_print_clip(std::uint8_t track, std::uint32_t from, std::uint32_t to,
                                                           std::uint8_t slots) noexcept
    {
        Command c{CommandType::print_clip, 0, {}};
        c.payload.print_clip = PrintClipCommand{from & 0xFFFFFFu, slots, to & 0xFFFFFFu, track};
        return c;
    }

    [[nodiscard]] static constexpr Command make_launch_scene(std::uint32_t scene, std::uint32_t generation,
                                                             LaunchQuantize quantize = LaunchQuantize::project,
                                                             std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::launch_scene, sample_offset, {}};
        c.payload.launch_scene =
            LaunchSceneCommand{scene, generation & 0xFFFFFFu, static_cast<std::uint32_t>(quantize) & 0xFFu};
        return c;
    }

    [[nodiscard]] static constexpr Command make_launch_cell(std::uint32_t scene, std::uint8_t track, std::uint32_t clip,
                                                            LaunchQuantize quantize = LaunchQuantize::project,
                                                            std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::launch_cell, sample_offset, {}};
        c.payload.launch_cell = LaunchCellCommand{clip, (scene <= 0xFFFFFFu ? scene : 0u) & 0xFFFFFFu, track & 0x1Fu,
                                                  static_cast<std::uint32_t>(quantize) & 0x7u};
        return c;
    }

    [[nodiscard]] static constexpr Command make_panic(bool hold = false) noexcept
    {
        Command c{CommandType::panic, 0, {}};
        c.payload.panic = PanicCommand{hold};
        return c;
    }

    // Sent by Engine::clear_track_sound; on its own it only ends the voices.
    [[nodiscard]] static constexpr Command make_clear_track(std::uint8_t track) noexcept
    {
        Command c{CommandType::clear_track, 0, {}};
        c.payload.clear_track = ClearTrackCommand{track};
        return c;
    }

    // Sent by the Engine's audition calls, with their request (issue #105).
    // Sent by Engine::start_hear / stop_hear (issue #327).
    [[nodiscard]] static constexpr Command make_hear(bool start, std::uint8_t track = 0,
                                                     std::uint32_t clip = 0) noexcept
    {
        Command c{CommandType::hear, 0, {}};
        c.payload.hear = HearCommand{clip, track, start};
        return c;
    }
    [[nodiscard]] static constexpr Command make_audition(std::uint32_t serial) noexcept
    {
        Command c{CommandType::audition, 0, {}};
        c.payload.audition = AuditionCommand{serial};
        return c;
    }
    // The SONG CHAIN (issue #145): Engine::play_chain, chain_jump ...
    [[nodiscard]] static constexpr Command make_chain(ChainAction action, std::uint16_t step = 0,
                                                      std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::chain, sample_offset, {}};
        c.payload.chain = ChainCommand{action, step};
        return c;
    }
    // Sent by Engine::add_analysis_tap / drop_analysis_tap (issue #223).
    [[nodiscard]] static constexpr Command make_analysis_tap(std::uint32_t id, std::uint8_t slot, std::uint8_t point,
                                                             std::uint8_t track, bool on) noexcept
    {
        Command c{CommandType::analysis_tap, 0, {}};
        c.payload.analysis_tap = AnalysisTapCommand{id, slot, point, track, on};
        return c;
    }
    // Sent by Engine::duplicate_track (issue #232).
    [[nodiscard]] static constexpr Command make_join_track(std::uint8_t src, std::uint8_t dst, std::uint32_t from,
                                                           std::uint32_t to, bool pending) noexcept
    {
        Command c{CommandType::join_track, 0, {}};
        c.payload.join_track = JoinTrackCommand{from & 0xFFFFFFu, src & 0x1Fu, pending ? 1u : 0u, to & 0xFFFFFFu,
                                                dst & 0x1Fu};
        return c;
    }
    // Sent by the Engine's modulation calls, with their request (issue #108).
    [[nodiscard]] static constexpr Command make_modulation(std::uint32_t serial) noexcept
    {
        Command c{CommandType::modulation, 0, {}};
        c.payload.modulation = ModulationCommand{serial};
        return c;
    }
};

static_assert(std::is_trivially_copyable_v<Command>);
static_assert(sizeof(Command) <= 16, "keep commands small: they are copied through the ring buffer");

// UI/control thread (producer) -> audio thread (consumer).
using CommandQueue = SpscQueue<Command>;

} // namespace pun::engine
