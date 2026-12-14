// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Events from the audio thread to the UI thread (ADR 0003, issue #2).
// Fixed-size, trivially copyable, carried by EventQueue.
// Output meters: MeterEvent (issue #41).
//
// cpu_load is not measured by the engine: the caller that owns the deadline
// (the device adapter) times render() and posts it with
// Engine::post_cpu_load (issue #5).
//
// Every event carries `sample_time`: the engine sample time (frames rendered
// since the last Engine::prepare) at which it happened. 0 for events built
// without one. Track levels (issue #13) are posted per track with a live
// source, after the input levels.
//
// Read an Event by switching on `type` and then reading only the matching
// member of `payload`. Build one with the make_* functions.

#include <pun/engine/spsc_queue.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace pun::engine {

enum class EventType : std::uint8_t {
    voice_count,
    cpu_load,
    playhead,  // once per engine block, at the block's first sample
    transport, // the transport armed, started, stopped or changed tempo (issue #30: armed = pending start)
    input_level, // per input channel, once per engine block that had inputs
    key_not_cached, // a note on a key with no pitch-cache copy, not sounded (issue #9, ADR 0027)
    key,            // the zone's key note: analysing, detected, unknown or set by hand (issue #12)
    root_set,       // SET ROOT took a played note as the root; the note was not sounded (issue #12)
    track_level,    // per track with a live source, once per engine block: its source's peak (issue #13)
    beat,           // a beat boundary of the bar grid, at its exact frame, playing or not (issue #19)
    take_armed,     // STOP armed, a beat of its countdown, or disarmed (issue #14)
    take,           // a take was kept, or nothing was (issue #14)
    voice_position, // per sounding voice, at a fixed rate: where it reads in its sound (issue #16)
    clip_note,      // a playing clip sent a note on or off to its track, at its exact frame (issue #32)
    clip_step,      // a playing clip entered a step, or stopped playing (issue #32)
    clip_launch,    // a clip launch or stop is pending, took effect, or was cancelled (issue #33)
    rec_armed,      // ● REC armed (to start or to stop), a beat of its countdown, or disarmed (issue #36)
    rec_started,    // a REC pass started on its bar line (issue #36)
    rec_stopped,    // a REC pass stopped (issue #36)
    meter,          // a track channel's, an FX slot's (issue #62) or MAIN's output peak, or a track compressor's gain reduction (issue #47), at EngineConfig::meter_hz (issue #41)
    midi_fx_step,   // a MIDI effect (the arpeggiator) played a step, or stopped stepping (issue #55)
    scene_launch,   // a scene launch (or STOP ALL) is pending, took effect, or was cancelled; a scene stopped (issue #59)
    scene_position, // the playing scene started or crossed a bar line: where it is in its length (issue #60, ADR 0170)
    take_rec,       // a REC take started, or stopped (at a press or the cap) (issue #98)
    chain_position, // the SONG CHAIN: a step started, a bar line while it plays, or its state changed (issue #145)
};

struct VoiceCountEvent {
    std::uint32_t active_voices;
};

struct CpuLoadEvent {
    // Render time of a block divided by the block's duration: 1.0 means the
    // deadline was reached.
    float load;
};

struct PlayheadEvent {
    std::int64_t sample_position; // transport position in samples
    double beat_position;         // transport position in quarter-note beats
};

struct TransportEvent {
    double tempo_bpm;             // the tempo asked for (from the grid's next beat on)
    std::uint32_t beats_per_bar;
    bool playing;
    bool armed;                   // PLAY pressed, waiting for the grid's next bar line (issue #30)
};

struct InputLevelEvent {
    std::uint32_t channel; // index into the input buffers given to render()
    float peak;            // largest absolute sample value in the block
};

struct KeyNotCachedEvent {
    std::uint8_t note; // the note the sound plays (B: key + offset); its pitch cache renders it next
    std::uint8_t sound; // 0: A, 1: B (issue #17)
    std::uint8_t track; // the track whose instrument got the note (issue #29)
};

// Where the root in effect comes from (issue #12).
enum class RootOrigin : std::uint8_t {
    given,    // the zone's own root_key / fine_tune_cents (before the first analysis lands)
    detected, // pitch detection on the shaped sound
    unknown,  // detection was not confident: the sound plays at its own pitch on C3 (60)
    by_hand,  // - / +, fine or SET ROOT; wins over detection until the source changes
};

// The key note of the zone's sound, posted when it or the analysis state
// changes (the ANALYZING... -> KEY step of the post-take checklist, ADR
// 0021, 0025). Not posted by the audio thread: sample_time is 0.
struct KeyEvent {
    std::uint8_t root_note;   // the root in effect
    RootOrigin origin;
    bool analyzing;           // an analysis of a newer sound is on its way
    bool detected;            // the last analysis landed and was confident
    float root_cents;         // the sound's pitch above root_note, in cents (the zone's fine tune is minus this)
    float confidence;         // of the last analysis, 0..1 (0 before one)
    std::uint8_t sound;       // whose key: 0 A, 1 B (issue #17)
    std::uint8_t track;       // of which track's instrument (issue #29)
};

// The source level of a track with a live source (inputs or master),
// per engine block at its first sample (issue #13). A mono source has
// right == left.
struct TrackLevelEvent {
    std::uint32_t track;
    float left;  // peak absolute value in the block
    float right;
};

// A beat boundary of the bar grid (issue #19), posted at the boundary's
// exact frame whether or not the transport plays. beat == 0 is a bar line.
struct BeatEvent {
    std::uint32_t bar;           // 0-based bars since the grid's origin
    std::uint32_t beat;          // 0-based beat within the bar
    std::uint32_t beats_per_bar;
    float tempo_bpm;             // the tempo from this beat on

    [[nodiscard]] constexpr bool bar_line() const noexcept { return beat == 0; }
};

// STOP (issue #14, ADR 0021): armed, waiting for the bar line. Posted by
// the audio thread when STOP arms (at the press), at every beat of the
// countdown (at the beat's frame) and when it disarms (at the bar line, or
// at a second press). beats_left counts the beat boundaries to come up to
// and including the bar line (4 when armed just after a bar line in 4/4;
// 0 when disarmed). bars: the take length it will keep (after any fallback).
struct TakeArmEvent {
    std::uint32_t track;
    std::uint32_t beats_left;
    std::uint32_t bars;
    bool armed;
};

// REC (issue #98, ADR 0121): a take from a press to a press. Posted by the
// audio thread at the frame the take starts (recording true) and at the
// frame it stops (recording false): the second press, or the cap (the take
// limit, 30 s, after its start; `capped`). Its take event follows from the
// copier, with bars 0.
struct TakeRecEvent {
    std::uint32_t track;
    bool recording;
    bool capped;       // stopped by the take limit, not by a press
    std::uint8_t into; // 0 A, 1 B
};

enum class TakeResult : std::uint8_t {
    kept,            // the take is the track's sound now
    nothing_to_keep, // silence (or no live source): nothing kept; the track keeps listening
    lost,            // the range could not be copied (source changed, or copied too late)
};

// A take's outcome (issue #14). Posted by the take copier (not the audio
// thread: sample_time is the take's end, in engine sample time), or by the
// audio thread for STOP on a track without a live source.
struct TakeEvent {
    std::uint32_t track;
    TakeResult result;
    std::uint8_t bars;
    std::uint8_t sound;          // kept into: 0 A, 1 B (STOP INTO B, issue #17)
    // Issue #294 (ADR 0337): the CHANNELS a kept SOUND IN take was set to,
    // as SoundChannels (sample.hpp): 0 STEREO; 1 L, 2 R when its other side
    // was silent (below -60 dBFS throughout: the app shows ONE SIDE
    // SILENT: PLAYING L ON BOTH). Also TakeInfo::channels.
    std::uint8_t channels;
    std::uint32_t frames;        // the take's length
    std::uint32_t padded_frames; // silence at its start (the buffer was not full yet)
};

// Where a sounding voice reads (issue #16), for the UI's playheads. The
// engine reports every sounding voice in one round, at a fixed rate
// (EngineConfig::voice_position_hz), at the first frame of the block in
// which the round falls due: sample_time is that frame, `position` the
// fractional frame of the zone's (shaped) sound the voice reads there.
// Cached copies have the sound's length, so the position is one scale for
// every key. A live voice reports the frame being heard, which lies outside
// [0, frames) before its sound begins. The events of a round are numbered
// index 0..count-1; a voice not in the latest round has ended. When the last
// voice ends, one event with count 0 (and index 0) says so. A round reports
// at most max_count voices.
//
// Tape length (issue #23): `tape_left_ms` is the voice's tape left, in
// milliseconds of real time (no_tape: the tape is off), for the per-note
// "tape left" bar (ADR 0025). It is carried here, in the same rounds, to
// keep Event at 32 bytes (index and count shrank to 8 bits for it).
struct VoicePositionEvent {
    static constexpr std::uint16_t no_tape = 0xFFFF;
    static constexpr std::uint8_t max_count = 255;
    // A/B (issue #17): a B layer's playhead has this bit set in `voice`
    // (its slot below it); index and count run over every layer, A and B.
    static constexpr std::uint16_t b_voice = 0x8000;
    // Tracks (issue #29): the track whose instrument the voice plays is in
    // bits 10-14 of `voice` (tracks 0-31), the slot in bits 0-9.
    static constexpr std::uint16_t slot_mask = 0x03FF;
    static constexpr unsigned track_shift = 10;
    static constexpr std::uint16_t track_mask = 0x1F;
    [[nodiscard]] static constexpr std::uint16_t make_voice(std::size_t slot, std::size_t track, bool b) noexcept
    {
        return static_cast<std::uint16_t>((slot & slot_mask) | ((track & track_mask) << track_shift) | (b ? b_voice : 0u));
    }
    // Keymaps (issue #201, ADR 0233): a keymap layer plays without the tape
    // (0228), so its tape_left_ms names the keymap zone it plays instead:
    // keymap_tape + the zone (0-255). Tape times stay under keymap_tape.
    static constexpr std::uint16_t keymap_tape = 0xFE00;
    [[nodiscard]] static constexpr std::uint16_t keymap_tape_of(int zone) noexcept
    {
        return static_cast<std::uint16_t>(keymap_tape + (zone & 0xFF));
    }
    // The keymap zone (-1: none, the field is the tape left or no_tape).
    [[nodiscard]] constexpr int keymap_zone() const noexcept
    {
        return tape_left_ms >= keymap_tape && tape_left_ms != no_tape ? tape_left_ms - keymap_tape : -1;
    }
    [[nodiscard]] constexpr bool is_b() const noexcept { return (voice & b_voice) != 0; }
    [[nodiscard]] constexpr std::uint16_t slot() const noexcept { return static_cast<std::uint16_t>(voice & slot_mask); }
    [[nodiscard]] constexpr std::uint8_t track() const noexcept
    {
        return static_cast<std::uint8_t>((voice >> track_shift) & track_mask);
    }

    double position;
    std::uint16_t voice; // the voice slot (and track, layer): a playhead's identity while the note sounds
    std::uint8_t index;
    std::uint8_t count;
    std::uint16_t tape_left_ms;
    std::uint8_t note;
    bool reverse;        // playing towards the sound's start (as heard)
};

struct RootSetEvent {
    std::uint8_t note;  // the note that became the root
    std::uint8_t track; // of the track the note went to (issue #29)
};

// Clips (issue #32). A playing clip posts a clip_note for every note on and
// note off it sends to its track's instrument, at the note's exact frame
// (offs before ons at one frame), so the notes sounding now are the ons not
// yet followed by their off. It posts a clip_step once per step of the
// clip's step length, at the step's first frame (after that frame's notes),
// and once with playing false when it stops (clip stopped or changed,
// transport stopped, clip removed); every clip note still sounding got its
// off first. Rate: one step event per step per playing track, plus one per
// note on and off.
struct ClipNoteEvent {
    std::uint32_t clip;     // ClipId
    std::uint8_t track;
    std::uint8_t pitch;
    std::uint8_t velocity;  // 1-127 (the note on's, for a note off too)
    bool on;
};

struct ClipStepEvent {
    static constexpr std::uint16_t no_step = 0xFFFF;
    std::uint32_t clip;     // ClipId (0 when it stopped because the clip was removed)
    std::uint16_t step;     // 0-based step of the clip's view (no_step when stopped)
    std::uint16_t steps;    // steps in the clip
    std::uint8_t track;
    std::uint8_t sounding;  // clip notes sounding on the track after this frame's notes
    bool playing;
};

// Launching (issue #33). A launch or a stop waits for its quantize point;
// these say where it is, so the UI can blink a pending launch. Per track, at
// the frame it happens:
//   pending:   a launch of `clip` (0: a stop of the track's clip) waits for
//              its quantize point. It replaces the track's earlier pending
//              one (at most one per track).
//   cancelled: the track's pending launch (or stop) of `clip` won't happen
//              (a stop with nothing playing, a direct play_clip).
//   started:   `clip` started playing on the track.
//   stopped:   `clip` stopped playing on the track (a stop, a launch
//              replacing it, the transport stopping).
// At a quantize point where a launch replaces a clip: stopped (the old one,
// after its note offs) then started (the new one, before its first notes).
// When the transport stops, each playing clip is stopped and pending again
// (it starts with the transport, as in ADR 0063), unless the track has
// another launch pending.
enum class ClipLaunchKind : std::uint8_t { pending, started, stopped, cancelled };

struct ClipLaunchEvent {
    std::uint32_t clip;   // ClipId (0 for a pending or cancelled stop)
    std::uint8_t track;
    ClipLaunchKind kind;
    std::uint8_t quantize; // LaunchQuantize (clip.hpp) it waits for (pending; else 0)
};

// Scene launch (issue #59): at the frame it happens.
//   pending:   a launch of `scene` (0: STOP ALL) waits for `quantize`; it
//              replaces the earlier pending one (which, if another scene,
//              was posted cancelled first).
//   started:   `scene` is the one playing now (every track took its slot).
//   stopped:   `scene` stopped being the one playing (another scene or STOP
//              ALL landed, or the transport stopped: it is pending again).
//              Posted before the started of a scene replacing it.
//   cancelled: the pending launch of `scene` won't happen.
// Each track's own clip_launch events (pending, started, stopped,
// cancelled) go out as for a clip launch, after the scene's.
using SceneLaunchKind = ClipLaunchKind;

struct SceneLaunchEvent {
    std::uint32_t scene;    // SceneId (0: STOP ALL, pending or cancelled)
    SceneLaunchKind kind;
    std::uint8_t quantize;  // LaunchQuantize it waits for (pending; else 0)
    // SceneLaunchSource (scene.hpp): hand, or chain (the SONG CHAIN).
    // pending, started, cancelled: the launch's; stopped: the launch that
    // had started the scene.
    std::uint8_t source;
};

// Where the playing scene is in its length (issue #60, ADR 0170), at most
// once per bar. Posted when it starts (bar 0) and at each bar line it
// counts; a scene started off a bar line (beat or immediate quantize) has a
// lead-in to its first bar line, which isn't counted (no event there).
// After its last bar it goes on at bar 0 (a scene loops until something
// else is launched). For the UI's "BAR 3/8".
struct ScenePositionEvent {
    std::uint32_t scene; // SceneId playing
    std::uint16_t bar;   // 0-based bar within its length
    std::uint16_t bars;  // its length in bars now (AUTO: the longest clip)
};

// Where the SONG CHAIN is (issue #145, ADR 0170, 0171). Posted when a step
// starts (bar 0, pass 0), on every grid bar line while the chain plays and
// isn't HELD, and on every change of state: started (a step cued), a jump,
// HELD, RESUME, stopped (playing false). Engine::chain_position() reads the
// last one posted. Counts past 16 bits saturate.
struct ChainPositionEvent {
    static constexpr std::uint8_t playing = 1; // flags: the chain plays (HELD included)
    static constexpr std::uint8_t held = 2;    //   a hand scene launch holds it (RESUME rejoins)
    static constexpr std::uint8_t cued = 4;    //   a step launch waits for the next bar line: `next` is it
    // flags >> next_shift & 3: what comes after the playing step.
    static constexpr std::uint8_t next_shift = 3;
    enum class Next : std::uint8_t {
        none, // not playing
        step, // `next` (a cued step, or the one after this)
        end,  // the transport STOPs where this step ends
        loop, // LOOP: back to step 1 (`next` 0)
    };

    std::uint32_t step_id; // ChainStepId playing (no_chain_step: none yet, or stopped)
    std::uint16_t bars;    // the step's length in bars, one pass (AUTO: taken when it started)
    std::uint16_t elapsed; // the chain's bars played: the steps before this one, and this one's bars so far
    std::uint16_t total;   // the chain's bars: every step's length x repeat
    std::uint8_t step;     // the playing step's index
    std::uint8_t bar;      // 0-based bar within the pass
    std::uint8_t pass;     // 0-based pass (repeat)
    std::uint8_t repeats;  // the step's repeat, 1-16
    std::uint8_t next;     // the next step's index (Next::step, loop)
    std::uint8_t flags;

    [[nodiscard]] constexpr bool is_playing() const noexcept { return (flags & playing) != 0; }
    [[nodiscard]] constexpr bool is_held() const noexcept { return (flags & held) != 0; }
    [[nodiscard]] constexpr bool is_cued() const noexcept { return (flags & cued) != 0; }
    [[nodiscard]] constexpr Next next_kind() const noexcept { return static_cast<Next>((flags >> next_shift) & 3u); }
    // The bar within the step, across its passes.
    [[nodiscard]] constexpr std::uint32_t bar_in_step() const noexcept
    {
        return static_cast<std::uint32_t>(pass) * bars + bar;
    }
};

// ● REC (issue #36). Per track, at the frame it happens:
//   rec_armed:   at the press that arms (to start, or `stopping`: to stop at
//                the bar line), at every beat boundary of the countdown and
//                at the disarm (armed false: the bar line came, or a press
//                while armed cancelled the pass). `beats_left` counts the
//                boundaries still to come, the bar line included (as
//                take_armed).
//   rec_started: the pass started, on its bar line.
//   rec_stopped: the pass stopped (at the bar line, at once on a second
//                press, or when the transport stopped).
struct RecEvent {
    std::uint32_t pass;       // the track's pass number (RecStatus::pass)
    std::uint32_t beats_left; // rec_armed while armed; else 0
    std::uint8_t track;
    bool armed;    // rec_armed: armed (false: disarmed)
    bool stopping; // rec_armed: the countdown is to the stop
};

// Output meters (issue #41, ADR 0060, 0066): the peak per side of what a
// track channel sends to MAIN (after Level, Pan and MUTE), or of MAIN
// itself (after the master gain: what goes out), over the last meter
// window (EngineConfig::meter_hz, 30 Hz by default). Posted at the first
// frame after the window, for every channel whose window had sound, plus
// one with 0 / 0 when a channel falls silent; a silent channel posts
// nothing more. Above 1.0 is above 0 dBFS (the CLIP block).
//
// Per-effect meters (issue #62, ADR 0060): the same event with `slot` set
// to an FX slot (0 .. fx_slot_count - 1) of track `channel`: the peak per
// side of that slot's output after its Mix, posted like a channel's (only
// while it has sound, one 0 / 0 when it falls silent, is emptied or turned
// OFF, or the chain is BYPASSed). `slot` is `channel_output` for a
// channel's own output and for MAIN.
//
// Track compressor gain reduction (issue #47, ADR 0067): `slot` is
// `compressor_gr` and the values are not peaks but dB of gain reduction
// (>= 0): `left` the largest reduction in the window, `right` the
// reduction at its end. Posted only while the compressor reduces (more
// than comp_gr_meter_floor_db), plus one 0 / 0 when it stops reducing or
// is turned off.
//
// A COMP slot's gain reduction (issue #255, ADR 0300): `slot` is
// fx_gr_base + the FX slot (fx_gr(), is_fx_gr(), fx_gr_slot()), the values
// dB of reduction as compressor_gr's (`left` the window's largest, `right`
// the reduction at its end), posted while it reduces plus one 0 / 0 when it
// stops, is turned OFF or leaves the slot. A GATE slot's (issue #335, ADR
// 0383) is the same, with `open`: the gate is open (attacking, open or
// holding); closed it reduces by its RANGE, so it is posted all the time it
// is closed, and also when `open` changes (with RANGE at 0 dB too).
struct MeterEvent {
    static constexpr std::uint32_t main_channel = 0xFFFFFFFFu;
    // Issue #52: the CUE output (after CUE MIX and the CUE level), posted
    // like MAIN's channel_output while the cue pair is live.
    static constexpr std::uint32_t cue_channel = 0xFFFFFFFCu;
    static constexpr std::uint8_t channel_output = 0xFFu;
    static constexpr std::uint8_t compressor_gr = 0xFEu; // on a track, or main_channel (the master COMP)
    // Issue #51, on main_channel only: the limiter's gain reduction (dB,
    // as compressor_gr), and CLIP latching in this window (left / right:
    // the window's peaks after the fader, linear; > 1 on a side that clipped).
    static constexpr std::uint8_t limiter_gr = 0xFDu;
    static constexpr std::uint8_t clip = 0xFCu;
    // Issue #255: a COMP or GATE slot's gain reduction, fx_gr_base + the slot (8 slots: 0xF0..0xF7).
    static constexpr std::uint8_t fx_gr_base = 0xF0u;
    static constexpr std::uint8_t fx_gr_slots = 8;
    [[nodiscard]] static constexpr std::uint8_t fx_gr(std::size_t fx_slot) noexcept
    {
        return static_cast<std::uint8_t>(fx_gr_base + fx_slot);
    }
    std::uint32_t channel; // the track, or main_channel
    float left;
    float right;
    std::uint8_t slot; // an FX slot of the track, compressor_gr or channel_output (issue #62); make_meter sets it
    bool open;         // fx_gr of a GATE slot that is open (issue #335); false for every other meter

    [[nodiscard]] constexpr bool is_main() const noexcept { return channel == main_channel; }
    [[nodiscard]] constexpr bool is_cue() const noexcept { return channel == cue_channel; }
    [[nodiscard]] constexpr bool is_fx_slot() const noexcept { return slot < fx_gr_base; }
    [[nodiscard]] constexpr bool is_fx_gr() const noexcept
    {
        return slot >= fx_gr_base && slot < fx_gr_base + fx_gr_slots;
    }
    [[nodiscard]] constexpr std::size_t fx_gr_slot() const noexcept { return static_cast<std::size_t>(slot - fx_gr_base); }
    [[nodiscard]] constexpr bool is_compressor_gr() const noexcept { return slot == compressor_gr; }
    [[nodiscard]] constexpr bool is_limiter_gr() const noexcept { return slot == limiter_gr; }
    [[nodiscard]] constexpr bool is_clip() const noexcept { return slot == clip; }
};

// MIDI FX steps (issue #55, ADR 0059): the arpeggiator in `slot` of
// `track`'s MIDI FX chain played step `step` of its `steps`-step pattern
// (note `pitch`), at the step's exact frame; or, with playing false, it
// stopped stepping (no notes left, reset by a chain change or BYPASS,
// PANIC): no step lit. One per step: at 1/32 triplet and 200 BPM that is
// 40 a second per arp, 2560 a second with 4 arps on each of 16 tracks
// (the queue holds 4096; the UI drains it every frame).
struct MidiFxStepEvent {
    std::uint16_t step;
    std::uint16_t steps;
    std::uint8_t track;
    std::uint8_t slot;
    std::uint8_t pitch;
    std::uint8_t velocity; // 1-127
    bool playing;
};

struct Event {
    EventType type;
    std::int64_t sample_time;
    union Payload {
        VoiceCountEvent voice_count;
        CpuLoadEvent cpu_load;
        PlayheadEvent playhead;
        TransportEvent transport;
        InputLevelEvent input_level;
        KeyNotCachedEvent key_not_cached;
        KeyEvent key;
        RootSetEvent root_set;
        TrackLevelEvent track_level;
        BeatEvent beat;
        TakeArmEvent take_armed;
        TakeRecEvent take_rec;
        TakeEvent take;
        VoicePositionEvent voice_position;
        ClipNoteEvent clip_note;
        ClipStepEvent clip_step;
        ClipLaunchEvent clip_launch;
        RecEvent rec;
        MeterEvent meter;
        MidiFxStepEvent midi_fx_step;
        SceneLaunchEvent scene_launch;
        ScenePositionEvent scene_position;
        ChainPositionEvent chain_position;
    } payload;

    [[nodiscard]] static constexpr Event make_input_level(std::uint32_t channel, float peak,
                                                          std::int64_t sample_time = 0, std::uint8_t /*sound*/ = 0) noexcept
    {
        Event e{EventType::input_level, sample_time, {}};
        e.payload.input_level = InputLevelEvent{channel, peak};
        return e;
    }

    [[nodiscard]] static constexpr Event make_key_not_cached(std::uint8_t note, std::int64_t sample_time = 0,
                                                             std::uint8_t sound = 0, std::uint8_t track = 0) noexcept
    {
        Event e{EventType::key_not_cached, sample_time, {}};
        e.payload.key_not_cached = KeyNotCachedEvent{note, sound, track};
        return e;
    }

    [[nodiscard]] static constexpr Event make_key(const KeyEvent& key, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::key, sample_time, {}};
        e.payload.key = key;
        return e;
    }

    [[nodiscard]] static constexpr Event make_root_set(std::uint8_t note, std::int64_t sample_time = 0,
                                                        std::uint8_t track = 0) noexcept
    {
        Event e{EventType::root_set, sample_time, {}};
        e.payload.root_set = RootSetEvent{note, track};
        return e;
    }

    [[nodiscard]] static constexpr Event make_track_level(std::uint32_t track, float left, float right,
                                                          std::int64_t sample_time = 0, std::uint8_t /*sound*/ = 0) noexcept
    {
        Event e{EventType::track_level, sample_time, {}};
        e.payload.track_level = TrackLevelEvent{track, left, right};
        return e;
    }

    [[nodiscard]] static constexpr Event make_voice_count(std::uint32_t active_voices,
                                                          std::int64_t sample_time = 0, std::uint8_t /*sound*/ = 0) noexcept
    {
        Event e{EventType::voice_count, sample_time, {}};
        e.payload.voice_count = VoiceCountEvent{active_voices};
        return e;
    }

    [[nodiscard]] static constexpr Event make_cpu_load(float load, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::cpu_load, sample_time, {}};
        e.payload.cpu_load = CpuLoadEvent{load};
        return e;
    }

    [[nodiscard]] static constexpr Event make_playhead(std::int64_t sample_position, double beat_position,
                                                       std::int64_t sample_time = 0, std::uint8_t /*sound*/ = 0) noexcept
    {
        Event e{EventType::playhead, sample_time, {}};
        e.payload.playhead = PlayheadEvent{sample_position, beat_position};
        return e;
    }

    [[nodiscard]] static constexpr Event make_beat(std::uint32_t bar, std::uint32_t beat, std::uint32_t beats_per_bar,
                                                   float tempo_bpm, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::beat, sample_time, {}};
        e.payload.beat = BeatEvent{bar, beat, beats_per_bar, tempo_bpm};
        return e;
    }

    [[nodiscard]] static constexpr Event make_take_armed(std::uint32_t track, bool armed, std::uint32_t beats_left,
                                                        std::uint32_t bars, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::take_armed, sample_time, {}};
        e.payload.take_armed = TakeArmEvent{track, beats_left, bars, armed};
        return e;
    }

    [[nodiscard]] static constexpr Event make_take_rec(std::uint32_t track, bool recording, bool capped,
                                                       std::uint8_t into, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::take_rec, sample_time, {}};
        e.payload.take_rec = TakeRecEvent{track, recording, capped, into};
        return e;
    }

    [[nodiscard]] static constexpr Event make_take(std::uint32_t track, TakeResult result, std::uint32_t bars,
                                                  std::uint32_t frames, std::uint32_t padded_frames,
                                                  std::int64_t sample_time = 0, std::uint8_t sound = 0,
                                                  std::uint8_t channels = 0) noexcept
    {
        Event e{EventType::take, sample_time, {}};
        e.payload.take = TakeEvent{track, result, static_cast<std::uint8_t>(bars), sound, channels,
                                   frames, padded_frames};
        return e;
    }

    [[nodiscard]] static constexpr Event make_voice_position(const VoicePositionEvent& position,
                                                             std::int64_t sample_time = 0, std::uint8_t /*sound*/ = 0) noexcept
    {
        Event e{EventType::voice_position, sample_time, {}};
        e.payload.voice_position = position;
        return e;
    }

    [[nodiscard]] static constexpr Event make_clip_note(const ClipNoteEvent& note, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::clip_note, sample_time, {}};
        e.payload.clip_note = note;
        return e;
    }

    [[nodiscard]] static constexpr Event make_clip_step(const ClipStepEvent& step, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::clip_step, sample_time, {}};
        e.payload.clip_step = step;
        return e;
    }

    [[nodiscard]] static constexpr Event make_clip_launch(const ClipLaunchEvent& launch,
                                                          std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::clip_launch, sample_time, {}};
        e.payload.clip_launch = launch;
        return e;
    }

    [[nodiscard]] static constexpr Event make_scene_launch(const SceneLaunchEvent& launch,
                                                           std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::scene_launch, sample_time, {}};
        e.payload.scene_launch = launch;
        return e;
    }

    [[nodiscard]] static constexpr Event make_scene_position(const ScenePositionEvent& position,
                                                             std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::scene_position, sample_time, {}};
        e.payload.scene_position = position;
        return e;
    }

    [[nodiscard]] static constexpr Event make_chain_position(const ChainPositionEvent& position,
                                                             std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::chain_position, sample_time, {}};
        e.payload.chain_position = position;
        return e;
    }

    [[nodiscard]] static constexpr Event make_midi_fx_step(const MidiFxStepEvent& step,
                                                           std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::midi_fx_step, sample_time, {}};
        e.payload.midi_fx_step = step;
        return e;
    }

    [[nodiscard]] static constexpr Event make_meter(std::uint32_t channel, float left, float right,
                                                    std::int64_t sample_time = 0,
                                                    std::uint8_t slot = MeterEvent::channel_output,
                                                    bool open = false) noexcept
    {
        Event e{EventType::meter, sample_time, {}};
        e.payload.meter = MeterEvent{channel, left, right, slot, open};
        return e;
    }

    // type: rec_armed, rec_started or rec_stopped (issue #36).
    [[nodiscard]] static constexpr Event make_rec(EventType type, const RecEvent& rec,
                                                  std::int64_t sample_time = 0) noexcept
    {
        Event e{type, sample_time, {}};
        e.payload.rec = rec;
        return e;
    }

    [[nodiscard]] static constexpr Event make_transport(double tempo_bpm, std::uint32_t beats_per_bar,
                                                        bool playing, bool armed = false,
                                                        std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::transport, sample_time, {}};
        e.payload.transport = TransportEvent{tempo_bpm, beats_per_bar, playing, armed};
        return e;
    }
};

static_assert(std::is_trivially_copyable_v<Event>);
static_assert(sizeof(Event) <= 32, "keep events small: they are copied through the ring buffer");

// Audio thread (producer) -> UI thread (consumer).
using EventQueue = SpscQueue<Event>;

} // namespace pun::engine
