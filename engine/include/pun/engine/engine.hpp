// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The engine's render entry point (ADR 0003, 0007, 0008, 0016; issue #3).
//
// One Engine is one complete, independent instrument: it owns its command
// and event queues, snapshot exchange, housekeeping thread, audio-thread
// guard and transport clock. Nothing is global (ADR 0007), so any number of
// engines can live and render in one process. The device callback and
// offline export call the same render() (ADR 0003, 0008).
//
// Threads:
//   - control thread: constructs, prepare()s, push_command()s,
//     publish()es snapshots, pop_event()s, destroys. (One thread for all of
//     these, or hand over with proper synchronisation.)
//   - audio thread: render(). Never concurrently with prepare() or the
//     destructor. Follows the real-time rules: no allocation, locks, I/O or
//     waiting; checked in debug builds by the engine's AudioThreadGuard.
//   - housekeeping thread (owned): frees replaced snapshots.
//
// Per engine block (render() splits a call into blocks of at most
// max_block_size frames):
//   1. pick up the latest snapshot (SnapshotExchange::acquire);
//   1b. turn sounding voices to the zone's playback direction (issue #16);
//   2. Clock::begin_block;
//   3. drain the command queue into the schedule: a command popped in this
//      block with sample_offset k is due at engine sample time
//      block_start + k, whether or not k is inside this block (ADR 0016);
//   4. post a playhead event (transport position at the block's first frame)
//      and, when render() was given inputs, one input_level event per input
//      channel (issue #5);
//   4a. when a round falls due, one voice_position event per sounding voice
//      (issue #16: at EngineConfig::voice_position_hz, at the block's first
//      frame, before that frame's commands);
//   4b. pick up the latest ListenSet (tracks, issue #13);
//   5. render, splitting the block at every due command so each takes effect
//      at exactly its sample; commands due at the same sample apply in queue
//      order;
//      The clock advances segment by segment, split again at every beat
//      boundary of the bar grid, which is posted as a beat event at its
//      exact frame, playing or not (issue #19); a command due at a
//      boundary's frame applies before the boundary is posted;
//      An armed transport (PLAY, issue #30) starts on the grid's next bar
//      line: a transport event at that frame, after the beat event;
//   5b. monitor into the track buses, each bus through its TRACK FX chain
//       (issue #42), the track channels into MAIN, master
//       gain, meters, listen buffers, track levels (tracks, below);
//   6. sample_time += frames.
//
// Time comes only from the sample counter (ADR 0008): "engine sample time"
// is the number of frames rendered since the last prepare().
//
// Sound (issue #4): a VoicePool plays the snapshot's sampler zone. Every
// note on/off applies at its exact sample; voice-count events are posted at
// the exact sample the count changes.
//
// Sample lifetime: samples live in ProjectSnapshots (shared_ptr), and a
// voice reads its sample through a raw pointer for as long as it sounds,
// possibly long after a newer snapshot has replaced the one it started
// under. So the engine does not retire a replaced snapshot at once: it
// holds it (a fixed array, room for one per voice slot) until no voice
// started under it is still sounding, and only then hands it to
// housekeeping, which frees it (and with it any sample no other snapshot
// shares). The audio thread never touches a shared_ptr count and never
// frees. If the hold array is full the engine keeps its current snapshot
// and swaps at a later block (as with a full retire queue, ADR 0015).
//
// Pitches (issue #9, ADR 0027): the engine owns a PitchCache. publish()
// tells it the zone's sound (sample, root, fine tune); it renders a
// pitch-shifted copy per key off the audio thread and publishes PitchSets,
// which the engine picks up at the start of a block like snapshots and
// holds the same way while a voice plays a copy from one. A note on a key
// that has no current copy is reported to the cache (rendered next); if it
// is not sounded either, a key_not_cached event is posted.
//
// Shaping (issue #11, ADR 0024): a zone with a `source` plays it trimmed and
// varispeeded by its SoundShape. publish() resolves the shape (read_shape);
// if it needs a render it is handed to the SoundShaper, which renders on its
// own thread, coalescing (only the latest setting is rendered), and the
// engine then publishes the snapshot again with the rendered sound as
// `zone.sample`. Until then the zone keeps playing the last render of the
// same source (with the snapshot's other changes live at once); a new
// source with a shape is published only once its render is ready. A render
// that lands after newer settings is still published (closer to them than
// what plays), unless what plays already is what was asked for. Sounding
// notes keep their sample (held snapshots, as above); new notes use the new
// one, and the pitch cache starts over for it (a new sound). Snapshots are
// published from the control thread and the shaper's thread, one at a time
// (a lock on the writer side; never the audio thread).
//
// KEEP PITCH (issue #188, ADR 0209): a BARS sound with SoundShape::keep_pitch
// resolves to a stretched readout (ShapeReadout::stretch). Its SoundStretcher
// renders the trim time-stretched to the bars' length (render_stretched_shape,
// on the stretch workers), and until that lands the sound plays the
// varispeed render of the same setting (tape-style, ShapeReadout::tape(),
// from the shaper as above): ShapeStatus::stretching with its progress. The
// stretched copy is then published like any render (key detection, the pitch
// cache starts over for it: its keys are made from it). A newer setting
// cancels the stretch in progress; the copy for an older setting is dropped.
// Such a sound follows the song's tempo: a zone published with one takes the
// tempo asked for (push_command's set_tempo), and follow_tempo() (the
// housekeeping thread, restore_set) sets it on every such sound when the
// tempo changes and re-renders it, tape-style at the new tempo first. The
// stretched copy has exactly the varispeed render's frames, so loops and
// trims map to it the same way. Old sets open with keep_pitch off.
//
// Key note (issue #12, ADR 0024 step 4): each new sound a zone with a source
// plays (every render, and the source as is) is handed to the KeyAnalyzer,
// which detects its pitch on its own thread, coalescing like the shaper.
// Until the result lands the old root stays and notes keep playing; then the
// snapshot is published again with the detected root (root_key = the
// nearest note, fine_tune_cents = minus the sound's cents rounded to whole
// cents, so every key, the root included, plays in tune), or C3 (60) at no
// fine tune when the detection is unknown. Before the first result, the
// zone's own root_key / fine_tune_cents are used. A root set by hand
// (set_root, nudge_root, set_root_cents, SET ROOT) wins over every later
// detection until the zone's source changes; it moves with the varispeed
// (a speed change of +7.02 ST moves it by +7.02 ST), since that is exactly
// how the pitch moves. Zones without a source keep the root they were given.
//
// SET ROOT (arm_set_root): the next note on, wherever it comes from, is
// not sounded (nor its note off); the audio thread posts root_set and
// leaves the mode, and the housekeeping thread (or apply_pending_root())
// makes that note the root, keeping the cents in effect. Key changes are
// posted as key events, on a second queue that pop_event() also drains.
//
// Tracks (issue #13, ADR 0021): EngineConfig::tracks tracks, made at
// construction (see track.hpp). Each has a source (none, inputs, or the
// master), a monitor switch, and while its source is live a ListenBuffer
// holding the last EngineConfig::listen_seconds (30 s) of it. The buffers
// are allocated off the audio thread: by set_track_source() (a new, empty
// one: changing the source clears it) and by prepare() (new ones for every
// live track, sized for the new rate; listening starts over). Before the
// first prepare() a source is only recorded. The control side keeps the
// tracks under a lock (never taken by the audio thread) and publishes them
// as a ListenSet through a SnapshotExchange; the housekeeping thread frees
// replaced sets, and with them buffers nobody else holds. track_status()
// hands out a buffer (shared) for reading from another thread (#14).
//
// Per engine block, the voices render into their track's bus (issue #41),
// then every monitored input track adds its source to its bus (a mono
// source to both sides; a monitored master track is not added: it would
// feed back), every bus goes through its TRACK FX chain (in place;
// fx_chain.hpp), its compressor (in place, when on; track_compressor.hpp)
// and its channel (Level, Pan, MUTE;
// track_channel.hpp) into MAIN in track order (no sends or returns since
// ADR 0245: DELAY and REVERB are TRACK FX), the master gain is applied,
// MAIN goes through the master COMP ▸ LIMIT (track_compressor.hpp,
// master_limiter.hpp; the limiter delays it by output_latency(); the
// master level's boost above 0 dB goes before the LIMIT, ADR 0376) and the
// master fader, CLIP is checked, and MAIN is the master (meter events at
// meter_hz). Then every live track
// writes its source's block to its buffer: input channels as given to render() (a
// missing channel writes silence), or the master's left and right exactly
// as rendered in this block (frame-aligned: frame f of the buffer is engine
// sample time start_time() + f). Then one track_level event per live track
// (the source's peak per side).
//
// STOP (issue #14; take.hpp): a stop_take command arms the track; the audio
// thread counts the beats down (take_armed events) and, at the bar line (or
// a second press), marks the take's range from the bar lines it has seen and
// pushes the mark on a fixed queue. The take copier (copy_takes(), on the
// housekeeping thread) copies the range out of the ring once it is written,
// shifted by the input latency for input sources, and publishes it as the
// zone's source with a duration in bars (shaping, then key detection), or
// keeps nothing if it is silent; either way it posts a take event (on the
// key event queue, which is not the audio thread's).
//
// Kept takes to disk (issue #15; take_sink.hpp): with a TakeSink set
// (set_take_sink), the copier hands it each kept take before publishing it,
// and the root of that take (at speed 1) every time it changes while the take
// is the zone's source. The engine does no file I/O itself.
//
// A/B dual sample (issue #17, ADR 0006, 0025, 0028, 0029): the zone has two
// sounds, A (the zone's own fields) and B (SamplerZone::b). Everything above
// about shaping, key detection, the root by hand, SET ROOT, the pitch cache
// and kept takes' roots holds for each sound on its own: each has its own
// SoundShaper, KeyAnalyzer and PitchCache, its own requested / playing
// shape, detection and root by hand. The calls that act on one take a
// SoundSlot (A by default). A snapshot is published once every sound with a
// source plays a render of that source (a new source on either waits for
// its render; until then the voices keep the last published snapshot).
// The voices play both (VoicePool: a voice is an A/B pair), with the zone's
// B offset and A/B balance (set per block). STOP INTO B (press_stop with
// SoundSlot::b) keeps the take into B the same way STOP keeps it into A,
// leaving the other sound as it is; a RECENT SOUNDS load goes into B by
// publishing it as SamplerZone::b's source (expect_reloaded_take matches
// either sound). REMOVE B (issue #436, ADR 0458) publishes the zone with B
// empty: the block that first plays it fades B's sounding notes out (the
// steal fade, VoicePool::fade_b) while A's play on, and B's memory goes with
// the held snapshot, off the audio thread.
//
// Instruments (issue #29, ADR 0058): each track has its own instrument, so
// everything above about "the zone" holds per track: its own snapshots
// (ProjectSnapshot::zone is that track's zone), shapers, key analysers,
// pitch caches (A and B), root by hand and held snapshots. One VoicePool
// plays every track, with a zone per track (voices tagged with theirs,
// shared stealing and live shifters). select_track() picks the selected
// track: live input plays it, and only it may play un-cached keys live
// (ADR 0027); the others play from their caches. A note command goes to
// the selected track unless it names one (Command, to_selected_track); its
// note off goes to the track the note on went to, whatever is selected by
// then. A take (STOP, STOP INTO B) goes into its own track's zone. Calls
// without a track act on the selected track. The shapers, analysers and
// pitch caches of every track run on two small shared WorkerPools, not on
// threads of their own. A track nothing was published for costs a few kB
// and no work per block.
//
// Clips (issue #32, ADR 0062, 0063): the engine owns the ClipStore
// (clip_store()). A track plays a clip (play_clip(), a command, so it takes
// effect at its frame): looping, in phase with the transport. Clip tick t of
// a playing clip sounds at song tick s with t = s mod the clip's length,
// where song ticks count 960 per transport beat from the transport's start
// (bar 1 is clip tick 0 of every clip). A tick is placed within its beat on
// the grid's actual beat frames: tick q of a beat L frames long that
// starts at frame B sounds at B + ceil(q L / 960). Beats fall on whole
// frames and a tempo change waits for the next beat (ADR 0061), so nothing
// drifts and every block size gives the same frames. Notes go to the
// track's instrument (an explicit track: never SET ROOT, never the selected
// track's live routing) at their exact frame; the render is split there.
// The audio thread keeps only the clip's id, the next song tick to play and
// the pitches it has sounding (with their end tick), and looks the clip up
// in the ClipSet acquired at the block's start. A new clip version (an edit)
// is taken at the block it arrives in: notes ahead of the playhead play,
// notes added behind it wait for the next loop, and a sounding note the edit
// removed (or shortened to before now) gets its note off at once. Every note
// on gets its note off: at its end (notes never cross the clip's end, the
// model cuts them there, so the loop seam ends them), when the track's clip
// stops or changes, when the clip is removed, when the transport stops, and
// at prepare(). A track given a clip while the transport is stopped (or
// armed) is idle and starts with the transport, on its bar line; given one
// while it plays, it starts at once, at the transport's phase (notes from
// the current tick on; a note that would have started before is not
// chased). Events: clip_note and clip_step (event.hpp).
//
// Launching (issue #33, ADR 0004, 0065): launch_clip() / launch_stop() take
// effect at the next quantize point: the next bar line (the default), the
// next beat, or at once (LaunchQuantize, clip.hpp). The quantize is the
// clip's own (its contents), else the project's (set_launch_quantize()); for
// a stop, the playing clip's. Quantize points are the grid's beat frames, so
// a launch lands exactly on the beat event's frame at any block size. At the
// point the track's clip (if any) stops (its notes off there) and the new
// one starts from its tick 0 (the clip's tick 0 is the point's song tick).
// Launching the clip that plays restarts it from its start at the point.
// While the transport is stopped or armed a launch waits and starts with the
// transport, on its bar line. A track has at most one launch (or stop)
// pending: a new one replaces it; a stop while a launch is pending replaces
// it with a stop of the playing clip, or, with nothing playing, cancels it.
// When the transport stops, each playing clip is stopped and pending again,
// so the next PLAY starts it from bar 1 (ADR 0063). play_clip() is the
// direct set of issue #32: at once, at the transport's phase; it replaces a
// pending launch. Events: clip_launch (pending, started, stopped, cancelled).
//
// MIDI always listening (issue #34, ADR 0056; played_notes.hpp): every
// track keeps the live notes played on it, as played (before MIDI FX, ADR
// 0059), in a preallocated ring the audio thread writes when it applies a
// note command: the track the note went to, its exact frame, pitch,
// velocity, grid beat and (while playing) transport beat. Clip notes are not
// recorded, nor a note SET ROOT takes. notes_played() reads it from another
// thread without blocking the audio thread. prepare() forgets the notes
// (sample times start over).
//
// + ADD LAST (issue #35, ADR 0068; add_last.hpp): add_last() keeps what was
// played over the last clip length into the track's current clip (the clip
// playing on it, else the one waiting to), as one new clip version, on the
// control thread. The audio thread publishes each track's current clip and
// the grid beat its tick 0 last started at (track_clip()) when they change.
//
// ● REC (issue #36, ADR 0069; record.hpp): press_rec() arms the track (with
// no clip it makes one and launches it at the bar; with the transport
// stopped it starts the transport too, so both start on the bar line). The
// audio thread counts down like STOP (rec_armed events), starts the pass on
// the grid's bar line (rec_started) and stops it on a bar line or at once
// (rec_stopped); it publishes the track's REC phase and pass through a
// seqlock. update_recording(), on the control thread, reads the pass from
// the played notes and publishes clip versions as it goes; a pass is one
// undo step (RecordResult::previous).
//
// Shared clips (issue #39, ADR 0056): a track points at a clip by id, and
// one clip may be used by several tracks (clip_usage(): the tracks whose
// current clip, playing or pending, it is; and the scene slots pointing at
// it, issue #58). An edit,
// + ADD LAST or ● REC from a track into a clip that has another use and
// is not LINKED goes into a copy (ClipStore::duplicate: CLIP_012 2) for that
// track, with no prompt: the copy is published first, then a repoint
// command makes the track's player look up the copy's id instead, at the
// block it is taken (or as soon as the copy is in the snapshot). Position,
// phase and sounding notes stay; the sounding notes are checked against
// the copy as after an edit, so the swap is seamless. The original is
// untouched for its other uses. The copy step is the copy's first undo
// step: undoing it repoints the track back to the original, and the copy
// is removed once nothing uses it (no redo). A LINKED clip is edited in
// place for every use.
//
// Scene launch (issue #59, ADR 0074, 0098; the next ADR as built):
// launch_scene() sets every track at one quantize point (the scene's own,
// else the project's): a slot with a clip launches it (as launch_clip: the
// clip playing there stops, the slot's starts from its tick 0, the same clip
// restarts), an empty slot stops its track. The audio thread holds one
// pending scene launch: when it takes the command it reads the scene in that
// block's SceneSet and makes every track's pending launch a "follower" of
// it (replacing the track's own pending launch); the followers all take
// effect at the frame the scene's quantize point comes, together. A launch
// or stop of one track afterwards (launch_clip) takes that track out of the
// pending scene. A scene not yet in the snapshot is waited for; one deleted
// meanwhile cancels the launch. A second scene launch before the point
// replaces the pending one; launching the scene playing restarts it.
// stop_all() is a scene launch of no scene: every track stops at one point.
// The playing scene stays current until another scene or STOP ALL lands, or
// the transport stops (it is then pending again, and starts with the
// transport). Launched tracks restart their FX (restart_track_fx, ADR 0079).
// Events: scene_launch (pending, started, stopped, cancelled), plus each
// track's clip_launch; scene_launch_state() says which scene is playing and
// which waits. The SONG CHAIN (issue #145) launches scenes through the same
// audio-thread path (source chain); a hand launch (this one) HOLDs it.
// launch_cell() (issue #75) launches one cell, its track alone, as
// launch_clip, but tags the track with the cell's scene like a scene launch,
// so a later edit from that cell moves the track to the copy too.
//
// The playing scene's bars (issue #60; ADR 0170 removed its follow
// actions, THEN / GO TO / repeat): the playing scene counts the bar lines
// from the frame it started (a start off a bar line has a lead-in to its
// first bar line, not counted), on the grid's bar lines. Its length (AUTO:
// its longest clip) is read at each bar line, so an edit counts from the
// next one. A scene plays until something else is launched; scene_position
// events say where it is in its length (bar, bars), at most once per bar.
// The SONG CHAIN (#145) counts its steps on the same bar lines (chain_bar_line).
//
// A tempo per scene (issue #339, ADR 0370; engine_tempo.cpp): on the frame a
// scene launch lands (by hand or the SONG CHAIN's), a scene with a TEMPO
// sets the song's: at once, or over RAMP bars, linear in beats. A ramp runs
// on through scenes without a TEMPO; another TEMPO starts from where it is; a
// set_tempo ends it; STOP holds the tempo where it got to. PLAY after STOP
// lands the scene again, with its TEMPO unless set_tempo was used since. A
// clock that follows an outside source refuses a scene's tempo. The set's own
// tempo (set_tempo_bpm(), what capture_set saves) is only set_tempo's: a
// launch is no change to the set. KEEP PITCH sounds are stretched ahead for
// the scenes' tempos, and a note plays the copy nearest the tempo it starts at.
//
// MIDI FX (issue #54, ADR 0059; midi_fx.hpp): every track has a chain of up
// to 4 MIDI effects between its notes (live, after SET ROOT and the
// played-notes buffer, and its clip's) and its instrument. Each note goes
// into the chain at its frame; the chain's output goes to the instrument at
// the frame it comes out. The render splits at every running chain's next
// pending event, so a delayed or stepped note sounds at its exact frame. At
// a block's start each chain takes up a change (ending the notes it sent
// and feeding the held ones through the new chain). An empty, all-OFF or
// BYPASSed chain sends every note straight on, as with no chain.

#include <pun/engine/add_last.hpp>
#include <pun/engine/analysis_tap.hpp>
#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/audition.hpp>
#include <pun/engine/preview.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/clip_history.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/clips_part.hpp>
#include <pun/engine/clock.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/key_analyzer.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/mod_readout.hpp>
#include <pun/engine/played_notes.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/record.hpp>
#include <pun/engine/snapshot_exchange.hpp>
#include <pun/engine/sound_shaper.hpp>
#include <pun/engine/sound_stretcher.hpp>
#include <pun/engine/take.hpp>
#include <pun/engine/take_sink.hpp>
#include <pun/engine/track.hpp>
#include <pun/engine/track_channel.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/midi_fx_print.hpp>
#include <pun/engine/chain.hpp>
#include <pun/engine/scene_history.hpp>
#include <pun/engine/scene_store.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/engine/worker_pool.hpp>

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace pun::engine {

// A shared clip's uses (issue #39, ADR 0056): which tracks use it now, and
// (issue #58) which scene slots point at it. The copy-on-edit rule counts
// every use in both lists.
inline constexpr std::size_t no_track = static_cast<std::size_t>(-1);

struct ClipUsage {
    std::vector<std::uint32_t> tracks; // ascending
    std::vector<SceneSlot> scenes;     // by scene id, then track
    bool linked = false;

    [[nodiscard]] std::size_t uses() const noexcept { return tracks.size() + scenes.size(); }
    [[nodiscard]] bool shared() const noexcept { return uses() > 1; }
    // A use other than track `track` (no_track: any use). Every scene slot
    // is another use.
    [[nodiscard]] bool used_besides(std::size_t track) const noexcept
    {
        if (!scenes.empty()) {
            return true;
        }
        for (const std::uint32_t t : tracks) {
            if (t != track) {
                return true;
            }
        }
        return false;
    }
    // A use other than scene slot `slot`. Every track is another use.
    [[nodiscard]] bool used_besides(const SceneSlot& slot) const noexcept
    {
        if (!tracks.empty()) {
            return true;
        }
        for (const SceneSlot& s : scenes) {
            if (!(s == slot)) {
                return true;
            }
        }
        return false;
    }
};

struct EngineConfig {
    std::size_t command_capacity = 1024;  // UI -> audio queue
    std::size_t event_capacity = 4096;    // audio -> UI queue; events are dropped when full
    std::size_t schedule_capacity = 1024; // commands held for a later sample
    std::size_t snapshot_retire_capacity = 64;
    std::chrono::milliseconds housekeeping_period{5};

    // Sampler voice pool (issue #4): playable voices, plus extra slots in
    // which stolen voices fade out. Allocated at construction.
    std::size_t voices = VoicePool::default_voices;
    std::size_t steal_fade_slots = VoicePool::default_fade_slots;
    // Live shifters for keys not cached yet (issue #9, ADR 0027), and their
    // settings (configured in prepare()).
    std::size_t live_shifters = VoicePool::default_live_shifters;
    // HEAR (issue #327, ADR 0362): the HEAR player's own voices, fade slots
    // and live shifters, apart from the tracks' (so it never steals theirs).
    std::size_t hear_voices = 16;
    std::size_t hear_fade_slots = 4;
    std::size_t hear_live_shifters = 2;
    // Playheads (issue #16): rounds of voice_position events per second, one
    // event per sounding voice each (64 voices at 100 Hz: 6400 events/s,
    // ~107 per 60 Hz UI frame). 0: none. Rounds fall on block starts, so
    // they are at most one block apart from the rate's grid.
    double voice_position_hz = 100.0;
    PitchShifterSettings pitch_shifter;
    // The pitch cache (issue #9, ADR 0027): background thread, range, render
    // quality.
    PitchCacheSettings pitch_cache;
    // Keymaps (issue #196, ADR 0223): the most audio every keymap sound's
    // cached copies take together, in bytes (1 GB). Each keymap sound plans
    // copies of its played and requested keys only (issue #251, ADR 0294)
    // within what the others' plans leave (PitchCache::set_keymap); past
    // it, keys are not cached.
    std::size_t keymap_cache_bytes = std::size_t{1} << 30;
    // The shaped-sound renderer (issue #11): background thread or manual.
    SoundShaperSettings sound_shaper;
    // The key analyser (issue #12): background thread or manual, detection settings.
    KeyAnalyzerSettings key_analyzer;
    // Background threads shared by every track's instrument (issue #29):
    // the pitch caches render on `pitch_workers` threads, the shapers and
    // analysers on `sound_workers` (with their settings' background on).
    std::size_t pitch_workers = 2;
    std::size_t sound_workers = 2;
    // KEEP PITCH (issue #188): the stretched copies render on
    // `stretch_workers` threads of their own (a stretch takes far longer
    // than a varispeed render; the shapers' tape-style renders don't wait
    // behind it), with the shaper's background setting and these settings.
    std::size_t stretch_workers = 1;
    StretchSettings stretch;
    // Issue #339: KEEP PITCH copies rendered ahead for the scenes' TEMPOs: at
    // most this many tempos (in scene order, besides the set's own), and this
    // much audio in all, the pitched keys included.
    std::size_t tempo_copies = 8;
    std::size_t tempo_copy_bytes = std::size_t{512} << 20;

    // Tracks (issue #13): how many (made at construction), and how much of
    // a live source each one's rolling buffer holds (ADR 0021: 30 s).
    // 16 (issue #28, ADR 0052: the TRACKS row). Only a track with a live
    // source has a buffer (32 s with the margin: 12.3 MB stereo at 48 kHz).
    std::size_t tracks = 16;
    double listen_seconds = 30.0;
    // Track channels (issue #41): how long a Level / Pan / MUTE move ramps
    // (linear, per frame), and how often the meters post (events per
    // second per sounding channel, MAIN included).
    double channel_smoothing_ms = 20.0;
    double meter_hz = 30.0;
    // TRACK FX (issue #42; fx_chain.hpp): how long an effect fades in or out
    // (a remove, its tail too), to a new ON / Mix, a move's crossfade, and
    // BYPASS.
    double fx_fade_ms = 20.0;
    // STOP (issue #14): each buffer holds listen_seconds (the longest take)
    // plus this margin, the time the take copier has to copy a take out once
    // its last frame is written. A take whose peak is below the threshold
    // (-60 dBFS) is silence: nothing is kept. Marks waiting for the copier.
    double take_copy_margin_seconds = 2.0;
    float take_silence_threshold = 0.001f;
    std::size_t take_mark_capacity = 64;
    // The housekeeping thread runs the take copier every period; off: only
    // Engine::copy_takes() does (tests, offline renders).
    bool take_copier_background = true;

    // MIDI always listening (issue #34): each track's played-notes ring
    // (events; the oldest is dropped when it is full), and the window
    // notes_played() looks back over, in bars of the grid.
    std::size_t played_notes_capacity = PlayedNotesBuffer::default_capacity;
    std::uint32_t played_notes_bars = 8;

    // Transport clock to follow instead of the engine's own InternalClock
    // (a host or external sync clock). Not owned; must outlive the engine.
    Clock* clock = nullptr;

    // Debug builds: where audio-thread violations go (nullptr: print and
    // abort). Ignored in release builds.
    ViolationHandler violation_handler = nullptr;
    void* violation_context = nullptr;
};

// EXPORT stems (issue #158, ADR 0182): a tap on the mix, for an offline
// export (ExportRender) only. Called from inside render(), on its thread and
// under the audio-thread rules (no allocation, locks, I/O or waiting), once
// per block for each track (source 0 .. track_count() - 1), with that
// track's share of MAIN for the block: its bus after TRACK FX (its DELAYs
// and REVERBs included, ADR 0245), compressor, Level / Pan / MUTE (the
// samples it adds to MAIN).
// nullptr (both sides): the source added nothing this block (silence).
// The pointers are the mixer's own buses, valid during the call only.
// MAIN's input to the master (COMP, LIMIT, fader) is the sources' sum times
// `gain` (the master gain, ProjectSnapshot::master_gain).
struct StemTap {
    using Fn = void (*)(void* context, std::size_t source, const float* left, const float* right,
                        std::uint32_t frames, float gain) noexcept;
    Fn fn = nullptr; // nullptr: no tap (the live engine; nothing is called)
    void* context = nullptr;
};

namespace detail {
// Engine's queue elements, at namespace scope: a nested struct with default
// member initializers isn't default-constructible for GCC until the
// enclosing class is complete, and SpscQueue<T> checks that at the member
// declaration (GCC bug 96645).

// STOP (issue #14). A take's range, marked by the audio thread for the copier.
struct TakeMark {
    std::uint32_t track = 0;
    std::uint32_t bars = 0;
    const ListenBuffer* buffer = nullptr; // the buffer it was marked on (compared, never dereferenced)
    std::int64_t start = 0;               // engine sample time, before the latency shift
    std::int64_t end = 0;
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    bool at_press = false;
    std::uint8_t into = 0; // 0: A, 1: B (STOP INTO B, issue #17)
};

// AUDITION (issue #105; engine_audition.cpp). The requests behind the
// audition commands (control thread -> audio thread, paired by serial).
enum class AuditionOp : std::uint8_t { start, move, stop };
struct AuditionRequest {
    std::uint32_t serial = 0;
    AuditionOp op = AuditionOp::stop;
    SoundSlot sound = SoundSlot::a;
    std::uint32_t track = 0;
    AuditionRegion region;
};
} // namespace detail

// HEAR (issue #327, ADR 0362): where the HEAR player is (Engine::hear_status).
enum class HearState : std::uint8_t {
    off,     // nothing to hear
    waiting, // started while the transport runs: plays from the next bar line
    playing,
};
struct HearStatus {
    ClipId clip = no_clip;
    std::uint32_t track = 0;
    HearState state = HearState::off;
    bool on_cue = false; // the last block put it on CUE (else MAIN)
};

class Engine {
public:
    explicit Engine(const EngineConfig& config = {});
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Control thread, not while rendering. Allocates everything render()
    // needs. May be called again with another rate or size: the sound state
    // is reset (sources silenced, scheduled commands discarded), engine
    // sample time restarts at 0, the clock is re-prepared (the internal
    // clock keeps its beat position, tempo and play state), and commands
    // still in the queue and the current snapshot carry over.
    // Throws std::invalid_argument unless sample_rate > 0 and
    // max_block_size > 0.
    void prepare(double sample_rate, std::uint32_t max_block_size);

    // Audio thread. Writes `frames` frames to each of `channels` caller-owned
    // buffers (outputs[c][0..frames)); a null channel pointer is skipped.
    // `frames` may differ on every call; calls longer than max_block_size
    // are a contract violation (asserted in debug) but render correctly as
    // several blocks. Before prepare() it writes silence.
    // The mix is stereo: with one channel it writes (left + right) / 2
    // (a mono sample comes out unchanged); with two or more, channel 0 is
    // left, 1 is right (MAIN), and the rest are silent, except the CUE pair
    // (issue #52; set_cue_output) when it is within `channels`.
    void render(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept;

    // Audio thread. As above, with the device's input buffers
    // (inputs[c][0..frames), a null channel pointer is skipped). Inputs
    // reach the output only through a monitored track, and the listen
    // buffer only of a track listening to them (issue #13); per engine
    // block the engine posts one input_level event per input channel (peak
    // absolute value, at the block's first sample). With in_channels == 0
    // this is exactly the overload above (input tracks listen to silence).
    void render(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                std::uint32_t out_channels, std::uint32_t frames) noexcept;

    // Audio thread, from the code that calls render() (the device adapter):
    // posts a cpu_load event stamped `sample_time`. The engine does not time
    // itself; the caller knows the deadline it has to meet.
    void post_cpu_load(float load, std::int64_t sample_time) noexcept { post(Event::make_cpu_load(load, sample_time)); }

    // The engine's audio-thread guard, so a caller can mark its whole device
    // callback (render() marks itself too; scopes nest).
    [[nodiscard]] const AudioThreadGuard& audio_thread_guard() const noexcept { return guard_; }

    // Control thread. False if the command queue is full (nothing queued).
    // A queued command that changes set state bumps set_revision().
    [[nodiscard]] bool push_command(const Command& command) noexcept
    {
        if (!commands_.try_push(command)) {
            return false;
        }
        note_set_command(command);
        return true;
    }

    // SETS (issue #135, ADR 0166; set_state.hpp). Control thread; the audio
    // thread does no work for either.
    //   capture_set: the set as asked for so far (a tempo just pushed is in
    //     it, before the audio thread takes it at the next beat).
    //   restore_set: clamps the state and applies it as the controls would:
    //     the tempo through the command queue, each track's sounds (issue
    //     #136) through the publish path (shaping, key detection and pitch
    //     caches start over for new sounds on their own threads; a root by
    //     hand is applied with them). A track the set leaves out is emptied;
    //     one that already holds what the set holds is not published again.
    //     The mixer and FX (issue #137) through their setters, only what
    //     differs (a TRACK FX or MIDI FX slot of another type gets a new
    //     effect); a channel the set leaves out goes back to its defaults.
    //     Clips and scenes (issue #138): what plays stops (a STOP ALL at
    //     once, and every track's clip stopped), the clip and scene undo
    //     history and the deleted scenes are forgotten, then each store
    //     holds exactly the set's clips and scenes under their own ids, in
    //     one publish each (a clip or scene already holding the same
    //     contents keeps its version). Slots are fitted to the track count.
    //     Recording into a clip is not stopped here: the caller stops it.
    //     The SONG CHAIN (issue #144) after the scenes: its undo history
    //     is forgotten and the store holds the set's steps, numbered
    //     afresh (nothing published if the steps and LOOP are the same).
    //     The modulators (issue #139) last, through the side queue as from
    //     the controls: a modulator whose settings differ gets them whole
    //     (a new type starts at its settings; one left alone runs on), and
    //     the assignment table ends up as the set's, in its order (the run
    //     both share from the start is kept; an assignment to a track this
    //     engine doesn't have is left out).
    //     False if the queue was full (the set may then be partly applied).
    //     The engine is 4/4 only for now: a set's metre is kept in the file
    //     but not applied.
    // Both copy sample pointers, never audio; both allocate and take the
    // shaping lock (never the audio thread's).
    [[nodiscard]] SetState capture_set() const;
    bool restore_set(const SetState& state);
    // Issue #182 (ADR 0208, factory sounds): one track's parts of a set, for
    // a factory sound and its UNDO. Control thread, as restore_set; nothing
    // else (the clips, the scenes, the other tracks) is touched.
    //   capture_track / restore_track: the track's instrument (SetTrack),
    //     through the publish path; nothing is published when it holds that
    //     already. False for a track out of range.
    //   capture_channel / restore_track_channel: its channel strip, each
    //     setting through its setter, only what differs.
    //   capture_modulators / restore_modulator_bank: the bank and the
    //     assignment table, through the side queue (false: the queue was
    //     full, and the bank may be partly applied).
    // Each restore clamps what it is given (clamp_set_track, ...).
    [[nodiscard]] SetTrack capture_track(std::size_t track) const;
    bool restore_track(std::size_t track, const SetTrack& want);
    [[nodiscard]] SetChannel capture_channel(std::size_t track) const { return channel_set(track); }
    bool restore_track_channel(std::size_t track, const SetChannel& want);
    [[nodiscard]] SetModulators capture_modulators() const { return modulators_set(); }
    bool restore_modulator_bank(const SetModulators& want);
    // Issue #451 (ADR 0477, set-wide UNDO): the two small parts, the same
    // way. Control thread; neither stops what plays.
    //   capture_master / restore_master: COMP, LIMIT and the level, each
    //     through its setter, only what differs (never fails: no queue).
    //   capture_transport / restore_transport: the tempo and the meter
    //     through the command queue (the tempo lands at the next beat, as
    //     from TEMPO - / +; the meter at the next bar line), the launch
    //     quantize and + ADD LAST's length at once. All or nothing: false,
    //     and nothing changed, when the queue hasn't room for both commands
    //     (try again next frame). A tempo the set already asked for isn't
    //     sent again (a scene's TEMPO playing goes on).
    // Each restore clamps what it is given.
    [[nodiscard]] SetMaster capture_master() const noexcept { return master_set(); }
    bool restore_master(const SetMaster& want);
    [[nodiscard]] SetTransport capture_transport() const noexcept;
    bool restore_transport(const SetTransport& want);
    // Issue #459 (ADR 0477, set-wide UNDO): the clips (clips_part.hpp).
    // Control thread; nothing that plays stops or relaunches.
    //   capture_clips: every clip (its version and meta), every scene slot
    //     holding one, every track's clip (current_track_clip).
    //   restore_clips: from `from` to `to`, only what differs between them:
    //     a clip's contents republished as a new version (as undo_clip), its
    //     LINKED and meta; a clip `to` has and the store hasn't brought back
    //     under its id (that version). A use `from` holds of one clip and
    //     `to` of its copy, or of its original (copy-on-edit, a print) is
    //     pointed across, if it still holds it: a track by a seamless repoint,
    //     a scene slot by a new scene version. A scene slot that still holds
    //     `from`'s clip takes `to`'s whatever they are (a clip put in or
    //     taken out, as FROM SET's copies; issue #461), when `to`'s clip is
    //     there by now (or it is empty). A print taken back switches
    //     the MIDI FX it printed ON again (OFF for one put back). A clip
    //     `from` has and `to` hasn't goes into `let_go`: the caller removes
    //     it once nothing uses it (let_go_clip). All or nothing: false, and
    //     nothing changed, when the command queue hasn't room for the
    //     repoints, or when a clip to change has a ● REC pass armed or
    //     recording into it (ADR 0072: it waits for the pass).
    //   let_go_clip: a clip an undo took back, removed when nothing uses it:
    //     no track plays it or waits for it with another clip playing (a
    //     launch waiting on a track with nothing playing is cancelled first:
    //     nothing stops), no repoint in flight, no scene slot, no REC pass.
    //   command_fence / commands_taken: the commands pushed so far, and
    //     whether the audio thread has taken every one up to a fence (so a
    //     launch sent before shows in track_clip()).
    [[nodiscard]] ClipsPart capture_clips() const;
    bool restore_clips(const ClipsPart& from, const ClipsPart& to, std::vector<ClipId>& let_go);
    enum class ClipLetGo : std::uint8_t {
        gone,      // removed now, or not in the store
        cancelled, // a waiting launch of it cancelled: try again once that is taken
        used,      // still used: try again later
    };
    ClipLetGo let_go_clip(ClipId clip);
    [[nodiscard]] std::uint64_t command_fence() const noexcept { return commands_.pushed(); }
    [[nodiscard]] bool commands_taken(std::uint64_t fence) noexcept { return commands_.taken() >= fence; }
    // Issue #451 (ADR 0477): which parts of the set changed since the last
    // call (set_change_* bits, set_state.hpp), for the set's undo history
    // and its guard; the call clears them. Every place that bumps
    // set_revision() names its part. Control thread, one caller.
    [[nodiscard]] std::uint32_t take_set_changes() noexcept;
    // Any thread: bumped by every change to set state (for the unsaved dot):
    // a new tempo, and any change to a track's sounds as the player set them
    // (a publish whose zone differs in what a set holds, a kept take, a
    // cleared track, a root by hand set or cleared), and any mixer or FX
    // setter whose value differs from before (issue #137; the same value
    // again, or a refused one, doesn't), and any change to the clips and
    // scenes (issue #138: the stores count them, ClipStore::changes,
    // SceneStore::changes; a new version with the same contents doesn't)
    // or to the SONG CHAIN (issue #144, ChainStore::changes)
    // or the project's launch quantize, or any modulation call that changes
    // the bank (issue #139: a setting, a MACRO's value, an assignment; the
    // same value again doesn't). Derived changes (a render or a key
    // detection landing, meters, a modulator running) don't bump it. A restore_set that
    // changes something bumps it too, so take the revision after it as the
    // opened set's.
    [[nodiscard]] std::uint64_t set_revision() const noexcept
    {
        return set_revision_.load(std::memory_order_acquire) + clip_store_.changes() + scene_store_.changes() +
               chain_store_.changes();
    }

    // SPEECH (issue #350, ADR 0374; speech_sound.hpp). Control thread. A
    // track's SPEECH sounds hold the rendered speech of their texts; the
    // engine can't make it.
    //   missing_speech: what still needs rendering, each once: every SPEECH
    //     sound's default text and the TEXT of every clip it may play (in its
    //     track's scene slots, playing, waiting to, or on HEAR). Such a text
    //     is silent until its speech is added. Cheap enough for a timer.
    //   add_speech: the speech for one, taken by every sound of that voice
    //     whose text it is or that a clip of the set has (so a clip can move).
    //     New notes say it from the next block; not a change of the set
    //     (set_revision). Returns how many sounds took it (0: nothing asks
    //     for it any more).
    // Which syllable a note says: a clip's note by its place in the clip
    // (note_syllables); a live note the next one, notes within 30 ms together,
    // from the first again after PLAY, a launch on the track, PANIC or another
    // text, in the TEXT of the clip playing on the track. MIDI FX notes say
    // what the last note that went in does, except an ARP's steps (issue
    // #410, ADR 0433): over a clip, each step the next syllable, counted from
    // the pass's start (the steps the clip's notes make before it, so every
    // pass, launch and join says the same there; issue #424, ADR 0449); live,
    // the first step after a note went in says that note's syllable, each
    // later step the next (the live count goes on with them); the notes of
    // one step (a CHORD after the ARP) share it.
    [[nodiscard]] std::vector<SpeechRequest> missing_speech() const;
    std::size_t add_speech(const SpeechRequest& request, const std::shared_ptr<const SpeechAudio>& speech);
    // MODE WORLD (issue #420, speech_world.hpp): a WORLD sound's renders are
    // analysed off the audio thread, one at a time, on the sound workers
    // (with SoundShaperSettings::background; else render_shape_next() goes
    // on to it, as EXPORT's PREPARING does), and the analysis is published
    // to every WORLD sound with that speech. Until it lands, notes sing as
    // TUNE. Not the audio thread. False if none was waiting.
    bool analyse_world_next();
    // Control thread: renders of WORLD sounds not analysed yet.
    [[nodiscard]] std::size_t world_waiting() const;

    // PANIC (issue #53, ADR 0066; command.hpp): a panic command, as soon as
    // possible. False if the queue is full. Never stops the transport.
    //   PANIC: every voice on every track gets its note off and goes into
    //     its own release capped at panic_release_ms, held key or not (the engine has no sustain
    //     pedal yet; one added later is released here too); the clips'
    //     sounding notes get their note offs (the clips play on, their
    //     next notes sound).
    //   PANIC HOLD (`hold`): PANIC, and the track buses (after the FX chain
    //     and the compressor, so MAIN and CUE) fade to silence over
    //     panic_fade_ms; silent, the voices are cut, every FX chain's
    //     effects reset (every DELAY's and REVERB's tail forgotten, ADR
    //     0245), every track compressor's and the master
    //     COMP's reduction reset and the LIMIT reset (its own 5 ms fade);
    //     then the tracks fade back in over panic_fade_ms.
    // The 1 s hold that makes a tap a HOLD belongs to the input layer.
    // Issue #74: PANIC caps every voice's release (held, already releasing
    // or fading) at panic_release_ms, click-free; a shorter release runs as
    // it is. The clips' next notes take their own release again.
    // PANIC HOLD is unchanged: its voices are cut under its fade anyway.
    static constexpr double panic_fade_ms = 10.0;
    static constexpr double panic_release_ms = 50.0;
    [[nodiscard]] bool panic(bool hold = false) noexcept { return push_command(Command::make_panic(hold)); }
    // Any thread: PANIC HOLD's fade is running (out, silent or back in).
    [[nodiscard]] bool panic_holding() const noexcept { return panic_holding_.load(std::memory_order_relaxed); }

    // Instruments (issue #29; see the top of this file). Any thread but the
    // audio thread: which track live input plays (and may play un-cached
    // keys live), and which track the calls below without a track act on.
    // False (nothing changed) for a track out of range. Track 0 at first.
    bool select_track(std::size_t track) noexcept;
    [[nodiscard]] std::size_t selected_track() const noexcept
    {
        return selected_track_.load(std::memory_order_relaxed);
    }

    // Control thread. The track's instrument: snapshot->zone becomes its zone
    // (shaped, keyed, pitch-cached on its own), snapshot->master_gain the
    // engine's master gain. The engine picks it up at the start of a block.
    // Without a track: the selected track. A track out of range: ignored.
    void publish(std::unique_ptr<const ProjectSnapshot> snapshot) { publish(selected_track(), std::move(snapshot)); }
    void publish(std::size_t track, std::unique_ptr<const ProjectSnapshot> snapshot);
    // Any thread: the master gain the last publish() set (1 at first).
    [[nodiscard]] float master_gain() const noexcept { return master_gain_.load(std::memory_order_relaxed); }

    // Control thread (issue #92): clears the track's sound, for a deleted
    // track whose engine track + ADD may take again. Not publish() with an
    // empty zone: a ProjectSnapshot also carries the master gain, so that
    // would set the master too. The track gets an empty zone (A and B, with
    // default settings; nothing sounds on it); its shapers and key analysers
    // drop their work, its pitch caches their keys, its last take (and any
    // take still being copied for it) goes. On the audio thread its sounding
    // clip notes get their note offs, every voice of the track ends within
    // panic_release_ms (a shorter release runs as it is) and a STOP armed on
    // it disarms. The old sounds are freed on housekeeping once no voice
    // plays them (see the top of this file), never on the audio thread. The
    // master gain, every other track and the track's channel, FX, source
    // and clips are untouched. False for a track out of range, or (the
    // sound is still cleared) if the command queue was full: then voices
    // already sounding play out their own releases.
    bool clear_track_sound(std::size_t track);
    // Control thread (issue #172): the track as in a fresh set, for a
    // deleted track (and one + ADD takes), so nothing of what it held
    // carries over to the next track in its place. Its clip stops (a REC
    // pass is pressed once: armed disarms, recording stops at the bar line);
    // its sound goes (clear_track_sound) and its zone takes the defaults
    // (SetTrack{}, a root by hand too); its channel goes back to SetChannel{}
    // (Level, Pan, MUTE, compressor, TRACK FX, MIDI FX);
    // CUE off, no source, monitor off, the take length back to
    // default_take_bars; its slot in every scene is emptied (no scene undo
    // step: the delete is not undone either); the assignments that target
    // it (per-track domains, not SEL) are removed, and the LFO / ENV / NOTE
    // / RANDOM modulators listening to it listen to the selected track
    // (SEL) instead; every other track's COMP (TRACK FX) keyed from it goes
    // back to KEY SELF (issue #256, ADR 0300). All through the setters and publishes as from the
    // controls; the audio thread only takes them up. False for a track out
    // of range, or if a command could not be sent (the rest is done).
    bool reset_track(std::size_t track);

    // DUPLICATE (issue #232, ADR 0268). Control thread: `dst` becomes a
    // copy of `src`. The app picks dst (the lowest engine track not on the
    // TRACKS row: ui::TrackList::add; with all 16 on, TrackList::full()
    // refuses before this); the engine can't tell a free track from an
    // empty one in use, so it takes dst as given:
    //   - dst is reset first (reset_track: nothing of what it held stays);
    //   - the sound (capture_track / restore_track: sample or oscillator,
    //     keymap, envelopes, filter, FM, tape; through the publish path, so
    //     shaping, key detection and pitch caches run for dst on their
    //     threads; loaded and recorded audio is shared, never copied);
    //   - the channel (capture_channel: Level, Pan, COMP, TRACK FX and MIDI
    //     FX with every slot's settings, GLIDE among them), MUTED, not
    //     SOLO; CUE stays off; the input source, monitor and take length;
    //   - every clip of src's (the clip in its slot of every scene, and the
    //     clip it plays or waits to launch): one new clip per distinct clip
    //     (ClipStore::duplicate: CLIP_012 2, version 1, never LINKED, no undo
    //     history), put in dst's slot of each scene where src's slot held
    //     the original (a new scene version, no scene undo step). Two of
    //     src's slots sharing a clip share its copy, as in src;
    //   - if src plays a clip (or waits to launch one), dst plays (waits
    //     for) its copy in sync: the same origin and position, from src's
    //     next note on (join_track; see command.hpp), muted until unmuted;
    //   - each modulation assignment that targets src (a per-track domain,
    //     not SEL) gets a copy targeting dst, while the 256 last (the rest:
    //     mod_dropped, as they were, targeting src). Modulators aren't
    //     duplicated; one listening to src's notes still listens to src.
    // Not copied: SOLO, CUE, REC arming; the app's MIDI learn bindings.
    // Refused (nothing changed): src or dst out of range, src == dst, or a
    // REC pass armed or recording on dst (it isn't free). A command that
    // didn't get through (a full queue) leaves the copy partial: error
    // queue_full. Allocates; the audio thread only takes up the setters,
    // publishes and the two join_track commands.
    enum class DuplicateError : std::uint8_t { none, out_of_range, same_track, dst_recording, queue_full };
    struct DuplicateTrackResult {
        bool ok = false; // the copy was made, every command sent
        DuplicateError error = DuplicateError::none;
        std::size_t clips_copied = 0; // new clips
        std::size_t scene_slots = 0;  // scene slots of dst's that got one
        ClipId playing = no_clip;     // the copy dst joins (src's clip playing, else waiting; no_clip: none)
        std::size_t mod_copied = 0;   // assignments copied to dst
        std::vector<ModAssignment> mod_dropped; // src's assignments with no room left for their copy
    };
    DuplicateTrackResult duplicate_track(std::size_t src, std::size_t dst);

    // Shaping (issue #11). What was asked for and what plays.
    struct ShapeStatus {
        bool shaping = false;         // the last published zone has a source
        ShapeReadout requested;       // its shape, resolved (the readouts to show)
        ShapeReadout playing;         // the shape of the sound last published to the voices
        bool up_to_date = false;      // playing is what was requested
        SoundShaper::Stats renders;   // renders, coalesced requests, render times
        // KEEP PITCH (issue #188): the request is stretched (requested.stretch)
        // and its stretched copy doesn't play yet: the sound plays tape-style
        // (STRETCHING), the copy `stretch_progress` (0 to 1) of the way.
        bool stretching = false;
        double stretch_progress = 0.0;
        SoundStretcher::Stats stretches;
    };
    // Control thread. Of sound A, or B (issue #17), of the selected track or `track`.
    [[nodiscard]] ShapeStatus shape_status(SoundSlot sound = SoundSlot::a) const
    {
        return shape_status(selected_track(), sound);
    }
    [[nodiscard]] ShapeStatus shape_status(std::size_t track, SoundSlot sound) const;
    // Control thread: the sound last published to the voices (diagnostics,
    // tests). Holding it keeps it alive.
    [[nodiscard]] std::shared_ptr<const Sample> playing_sound(SoundSlot sound = SoundSlot::a) const
    {
        return playing_sound(selected_track(), sound);
    }
    [[nodiscard]] std::shared_ptr<const Sample> playing_sound(std::size_t track, SoundSlot sound) const;
    // Control thread (issue #82, the SHAPE waveform): a copy of the zone last
    // published for the track (what publish() was given, or the zone a kept
    // take went into), so the UI can draw it and publish an edited copy;
    // nullopt for nothing published yet or a track out of range. The serial
    // changes with every such publish (any thread, no lock): the UI copies
    // the zone only when it moved.
    [[nodiscard]] std::optional<SamplerZone> track_zone(std::size_t track) const;
    [[nodiscard]] std::uint64_t track_zone_serial(std::size_t track) const noexcept;
    // Not the audio thread; only with SoundShaperSettings::background off:
    // renders a waiting shape on this thread and publishes it. False if
    // there was none. Without a track: the first track with one waiting
    // (A's, else B's; or the given sound's).
    bool render_shape_next();
    bool render_shape_next(SoundSlot sound);
    bool render_shape_next(std::size_t track, SoundSlot sound);
    // The same for KEEP PITCH's stretched copies (issue #188). The overloads
    // without one render a waiting shape first, then a waiting stretch
    // (render_shape_next() does both: an export's PREPARING waits for the
    // stretched copies too).
    bool render_stretch_next();
    bool render_stretch_next(std::size_t track, SoundSlot sound);
    // Control thread: waits until no shape or stretch waits or renders (any
    // track, either sound); true if idle.
    bool wait_for_shape(std::chrono::milliseconds timeout);
    // Control thread (and the housekeeping thread, every period): KEEP
    // PITCH follows the song's tempo (issue #188). A tempo asked for since
    // the last call (push_command, restore_set) sets every BARS sound with
    // KEEP PITCH to it (SoundShape::tempo_bpm) and re-renders it: tape-style
    // at the new tempo at once (a varispeed render), then its stretched
    // copy. True if any sound changed. A sound published with KEEP PITCH
    // takes the tempo at once (publish).
    bool follow_tempo();

    // A tempo per scene (issue #339; see the top of this file).
    // Any thread. The set's tempo: the last set_tempo pushed, or the set
    // opened. And the song's: that, or the TEMPO of the last scene to land
    // since (in a ramp: where it is going; tempo_bpm() is where it is).
    [[nodiscard]] double set_tempo_bpm() const noexcept { return set_tempo_bpm_.load(std::memory_order_relaxed); }
    [[nodiscard]] double song_tempo_bpm() const noexcept;
    // Control thread. Where the chain's bar lines fall in time, played once
    // from step 1 at the set's tempo (as EXPORT renders it). Beats: the
    // set's meter's bars (set_meter()). For a part of it: an empty timeline
    // at the tempo those `before` it leave (the rest of a ramp included),
    // then its own steps added.
    [[nodiscard]] SongTimeline chain_timeline() const;
    [[nodiscard]] SongTimeline timeline_after(std::span<const ChainStep> before,
                                              double rate = SongTimeline::default_rate) const;
    void add_to_timeline(SongTimeline& timeline, std::span<const ChainStep> steps) const;
    // EXPORT, before the first block: a ramp already under way where the
    // range starts (from the tempo set to `bpm`, `beats` beats on).
    void set_start_ramp(double bpm, double beats) noexcept;
    // Not the audio thread; only with SoundShaperSettings::background off:
    // renders a KEEP PITCH copy (or one of its keys) for a scene's tempo;
    // false if none is missing. render_shape_next() and
    // render_stretch_next() without arguments go on to it.
    bool render_tempo_copy_next();
    // Control thread: no copy for the scenes' tempos is missing.
    [[nodiscard]] bool tempo_copies_ready() const;

    // Key note (issue #12; see the top of this file).
    struct KeyStatus {
        bool keyed = false;           // the zone has a source: its root is detected or set by hand
        bool analyzing = false;       // an analysis of the sound playing (or a newer one) is on its way
        RootOrigin origin = RootOrigin::given;
        std::uint8_t root_note = 60;  // the root in effect
        double root_cents = 0.0;      // the sound's pitch above it (the zone's fine tune is minus this)
        bool detected = false;        // an analysis has landed for this source
        PitchDetection detection;     // the last one
        bool set_root_armed = false;  // SET ROOT waits for a note
        KeyAnalyzer::Stats analyses;
    };
    // Control thread. Of sound A, or B (issue #17), of the selected track or `track`.
    [[nodiscard]] KeyStatus key_status(SoundSlot sound = SoundSlot::a) const
    {
        return key_status(selected_track(), sound);
    }
    [[nodiscard]] KeyStatus key_status(std::size_t track, SoundSlot sound) const;
    // Control thread. The root by hand: `note` and the sound's pitch above
    // it in cents. False (nothing done) unless the sound has a source.
    // Without a track: the selected track's.
    bool set_root(std::uint8_t note, double cents = 0.0, SoundSlot sound = SoundSlot::a)
    {
        return set_root(selected_track(), note, cents, sound);
    }
    bool set_root(std::size_t track, std::uint8_t note, double cents, SoundSlot sound);
    // - / + by semitones, keeping the cents in effect.
    bool nudge_root(int semitones, SoundSlot sound = SoundSlot::a)
    {
        return nudge_root(selected_track(), semitones, sound);
    }
    bool nudge_root(std::size_t track, int semitones, SoundSlot sound);
    // Fine: the cents above the root note in effect.
    bool set_root_cents(double cents, SoundSlot sound = SoundSlot::a)
    {
        return set_root_cents(selected_track(), cents, sound);
    }
    bool set_root_cents(std::size_t track, double cents, SoundSlot sound);
    // Back to the detected root.
    bool clear_root(SoundSlot sound = SoundSlot::a) { return clear_root(selected_track(), sound); }
    bool clear_root(std::size_t track, SoundSlot sound);
    // Any thread but the audio thread: SET ROOT on / off, for sound A or B
    // of the track the next note on goes to.
    void arm_set_root(bool armed, SoundSlot sound = SoundSlot::a) noexcept
    {
        set_root_sound_.store(static_cast<std::uint8_t>(sound), std::memory_order_relaxed);
        set_root_armed_.store(armed, std::memory_order_release);
    }
    // Not the audio thread: applies a note taken by SET ROOT now (the
    // housekeeping thread does it within a period otherwise). False if none.
    bool apply_pending_root();
    // Issue #455 (set-wide UNDO, ADR 0477 item 5): SET ROOT's landing is a
    // step, made where it is applied. With `on` the housekeeping thread
    // leaves a taken note alone and the caller applies it
    // (apply_pending_root, on the control thread); pending_root() is the
    // track and sound it goes to, while one waits.
    void set_root_by_caller(bool on) noexcept { root_by_caller_.store(on, std::memory_order_release); }
    struct PendingRoot {
        std::size_t track = 0;
        SoundSlot sound = SoundSlot::a;
    };
    [[nodiscard]] std::optional<PendingRoot> pending_root() const noexcept
    {
        if (pending_root_note_.load(std::memory_order_acquire) < 0) {
            return std::nullopt;
        }
        return PendingRoot{pending_root_track_.load(std::memory_order_relaxed),
                           pending_root_sound_.load(std::memory_order_relaxed) == 1 ? SoundSlot::b : SoundSlot::a};
    }
    // Not the audio thread; only with KeyAnalyzerSettings::background off:
    // analyses a waiting sound on this thread and applies it. False if none.
    // Without a track: the first track with one waiting (A's, else B's; or
    // the given sound's).
    bool analyze_key_next();
    bool analyze_key_next(SoundSlot sound);
    bool analyze_key_next(std::size_t track, SoundSlot sound);
    // Control thread: waits until no analysis waits or runs (any track,
    // either sound); true if idle.
    bool wait_for_key(std::chrono::milliseconds timeout);

    // Tracks (issue #13; see the top of this file).
    [[nodiscard]] std::size_t track_count() const noexcept { return track_count_; }
    // Any thread but the audio thread. Sets the track's source; a change
    // gives it a new, empty buffer (allocated here when the engine is
    // prepared, at its rate). False (nothing done) for a track out of range
    // or an invalid source. Setting the same source again keeps the buffer.
    bool set_track_source(std::size_t track, TrackSource source);
    // Any thread but the audio thread. False for a track out of range.
    bool set_track_monitor(std::size_t track, bool on);

    // Track channels (issue #41, ADR 0060; track_channel.hpp): every track
    // renders its voices and its monitored input into its own bus, which
    // goes through Level, Pan and MUTE into MAIN. Any thread; the audio
    // thread picks a change up at its next block and ramps to it over
    // EngineConfig::channel_smoothing_ms. Level in dB, -inf to +6 (clamped);
    // pan -1 to +1 (clamped). False for a track out of range or NaN.
    bool set_track_level(std::size_t track, float db) noexcept;
    bool set_track_pan(std::size_t track, float pan) noexcept;
    bool set_track_mute(std::size_t track, bool on) noexcept;
    // VARI (issue #296, ADR 0340; voice_pool.hpp): the track's live,
    // tape-style speed, x0.25 to x4 (clamped), x1 at first: every voice of
    // its sound, those playing too, plays at its usual rate x VARI, pitch and
    // time together. Any thread; the audio thread takes it up at its next
    // block and slides to it over 20 ms. A change bumps the set revision
    // (SetChannel::vari). False for a track out of range or NaN.
    // Modulated at sound_address(track, SoundParam::vari).
    bool set_track_vari(std::size_t track, float vari) noexcept;
    // Any thread: as set (1 for a track out of range), and as it plays now
    // (smoothed, with its modulation; updated every block).
    [[nodiscard]] float track_vari(std::size_t track) const noexcept;
    [[nodiscard]] float track_vari_now(std::size_t track) const noexcept;
    // SOLO (issue #176, ADR 0203). Any thread. While any track is soloed,
    // every track not soloed is silent on MAIN (MUTE's fade);
    // a muted track stays silent soloed or not; a cued
    // track goes to CUE as it would. A change bumps the set revision. False
    // for a track out of range; track_solo() is false for one.
    bool set_track_solo(std::size_t track, bool on) noexcept;
    [[nodiscard]] bool track_solo(std::size_t track) const noexcept;
    [[nodiscard]] bool any_track_solo() const noexcept;
    struct TrackChannelStatus {
        float level_db = 0.0f;
        float pan = 0.0f;
        bool mute = false;
    };
    // Any thread. Defaults for a track out of range.
    [[nodiscard]] TrackChannelStatus track_channel(std::size_t track) const noexcept;

    // TRACK FX (issue #42, ADR 0060, 0245; fx_chain.hpp): up to 8 effect slots per
    // track, on the track's bus before Level / Pan / MUTE. Any thread but
    // the audio thread; changes apply click-free from the next block (fades
    // and crossfades of EngineConfig::fx_fade_ms). False for a track or
    // slot out of range, or what FxChain refuses.
    // Fills `slot` with a new effect (add or replace); none empties it.
    bool set_track_fx(std::size_t track, std::size_t slot, EffectType type);
    bool remove_track_fx(std::size_t track, std::size_t slot);
    bool duplicate_track_fx(std::size_t track, std::size_t slot);
    // MOVE ◀ ▶: swaps the slot with its neighbour (direction -1 / +1).
    bool move_track_fx(std::size_t track, std::size_t slot, int direction);
    bool set_track_fx_on(std::size_t track, std::size_t slot, bool on);
    bool set_track_fx_mix(std::size_t track, std::size_t slot, float mix); // 0..1, clamped
    bool set_track_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value);
    // Rate MOD (issue #302, ADR 0348): the modulator (0..15: M1..M16) a
    // TREMOLO or an AUTOPAN follows while its rate_mode is 2 (MOD); kept in
    // the other modes. False for another type or modulator.
    bool set_track_fx_rate_source(std::size_t track, std::size_t slot, std::size_t modulator);
    // Chain BYPASS: the effects keep running, the track hears its bus dry.
    bool set_track_fx_bypass(std::size_t track, bool on);
    // A scene launch (issue #43; scenes will call it): the track's effects
    // restart() from the next block (TREMOLO: its phase, if its On Scene
    // Launch is on). False for a track out of range.
    bool restart_track_fx(std::size_t track);
    // Any thread but the audio thread. Empty for a track out of range.
    [[nodiscard]] FxChainStatus track_fx(std::size_t track) const;
    // Any thread, as of the last block (issue #337): the step the CHOP in a slot
    // plays (0..15) and the pattern it is in; step -1 for any other slot, a
    // CHOP that is OFF, and out of range.
    [[nodiscard]] FxPlayingStep track_fx_step(std::size_t track, std::size_t slot) const noexcept
    {
        return track < fx_.size() && fx_[track] ? fx_[track]->playing_step(slot) : FxPlayingStep{};
    }
    // The track's chain (tests; nullptr out of range).
    [[nodiscard]] FxChain* track_fx_chain(std::size_t track) noexcept
    {
        return track < fx_.size() ? fx_[track].get() : nullptr;
    }
    // MIDI FX (issue #54, ADR 0059; midi_fx.hpp): up to 4 MIDI effects per
    // track between its notes and its instrument. Any thread but the audio
    // thread; a change applies at the next block. False for a track or slot
    // out of range, or what MidiFxChain refuses. As TRACK FX: fill (none
    // empties), remove, duplicate, MOVE, ON / OFF, a parameter, BYPASS.
    bool set_track_midi_fx(std::size_t track, std::size_t slot, MidiFxType type);
    bool remove_track_midi_fx(std::size_t track, std::size_t slot);
    bool duplicate_track_midi_fx(std::size_t track, std::size_t slot);
    bool move_track_midi_fx(std::size_t track, std::size_t slot, int direction);
    bool set_track_midi_fx_on(std::size_t track, std::size_t slot, bool on);
    bool set_track_midi_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value);
    bool set_track_midi_fx_bypass(std::size_t track, bool on);
    // Any thread but the audio thread. Empty for a track out of range.
    [[nodiscard]] MidiFxChainStatus track_midi_fx(std::size_t track) const;
    // The track's chain (tests; nullptr out of range).
    [[nodiscard]] MidiFxChain* track_midi_fx_chain(std::size_t track) noexcept
    {
        return track < midi_fx_.size() ? midi_fx_[track].get() : nullptr;
    }
    // Track compressor (issue #47, ADR 0067; track_compressor.hpp): a fixed
    // stage on every track's bus after its TRACK FX chain and before Level /
    // Pan / MUTE. OFF by default. Any thread; the audio thread picks a
    // change up at its next block and ramps over
    // EngineConfig::channel_smoothing_ms. Parameters are clamped to their
    // range. False for a track out of range or NaN.
    bool set_track_comp_on(std::size_t track, bool on) noexcept;
    bool set_track_comp_auto_makeup(std::size_t track, bool on) noexcept;
    bool set_track_comp_param(std::size_t track, CompParam p, float value) noexcept;
    // Any thread. Defaults for a track out of range.
    [[nodiscard]] TrackCompressorStatus track_comp(std::size_t track) const noexcept;
    // The track's compressor (tests: its reduction; nullptr out of range).
    [[nodiscard]] const TrackCompressor* track_compressor(std::size_t track) const noexcept
    {
        return track < track_count_ ? &comps_[track] : nullptr;
    }

    // MASTER (issue #51, ADR 0066): MAIN (the tracks, x the master
    // gain) goes through a fixed COMP ▸ LIMIT, then the master fader, then
    // out. Any thread; the audio thread picks a change up at its next block.
    // The master compressor is a TrackCompressor (track_compressor.hpp;
    // same parameters, detector, knee and AUTO): OFF by default.
    void set_master_comp_on(bool on) noexcept;
    void set_master_comp_auto_makeup(bool on) noexcept;
    bool set_master_comp_param(CompParam p, float value) noexcept;
    [[nodiscard]] TrackCompressorStatus master_comp() const noexcept { return master_comp_.status(); }
    [[nodiscard]] const TrackCompressor& master_compressor() const noexcept { return master_comp_; }
    // The limiter (master_limiter.hpp): ON by default (ceiling -0.3 dBFS,
    // True Peak, lookahead 1 ms, release 50 ms). ON / OFF, Lookahead and
    // True Peak change MAIN's latency: a 5 ms fade out and in.
    void set_master_limit_on(bool on) noexcept;
    void set_master_limit_true_peak(bool on) noexcept;
    bool set_master_limit_param(LimitParam p, float value) noexcept;
    [[nodiscard]] MasterLimiterStatus master_limit() const noexcept { return limiter_.status(); }
    [[nodiscard]] const MasterLimiter& master_limiter() const noexcept { return limiter_; }
    // The master level (ADR 0372): -inf to +6 dB (higher is clamped to
    // master_level_max_db), ramped like a track's Level. False for NaN.
    // Its cut (below 0 dB) is the master fader after the limiter; its boost
    // (above 0 dB) is a gain on MAIN before the LIMIT (after the COMP, CLICK
    // and HEAR), so the ceiling still holds (ADR 0376).
    bool set_master_level_db(float db) noexcept;
    [[nodiscard]] float master_level_db() const noexcept { return master_fader_.level_db(); }
    // CLIP: latched when a sample of MAIN after the fader exceeds 0 dBFS
    // (with LIMIT on, only by a bug), until cleared. A MeterEvent with slot
    // MeterEvent::clip marks the window it latched in.
    [[nodiscard]] bool master_clip() const noexcept { return clip_.load(std::memory_order_relaxed); }
    void clear_master_clip() noexcept { clip_.store(false, std::memory_order_relaxed); }
    // The engine's output latency in frames: how late MAIN is against the
    // engine's sample time (the limiter's lookahead and True Peak delay; 0
    // with LIMIT off). The app or the device layer compensates with it;
    // takes of a master source are shifted back by it.
    [[nodiscard]] std::uint32_t output_latency() const noexcept { return limiter_.latency(); }

    // CUE (issue #52, ADR 0053, 0066): a second stereo output for
    // auditioning off the main mix. Any thread; the audio thread picks a
    // change up at its next block.
    // - The cue pair: render() writes CUE to output channels `first` and
    //   `first + 1` (indices into the outputs given to render(); the device
    //   adapter maps its chosen pair to them). The pair is live in a block
    //   when first >= 2 (MAIN keeps 0 / 1) and first + 1 < the channels
    //   given, both non-null; otherwise CUE is unavailable: nothing is
    //   written to it and a cued track stays on MAIN (it "changes nothing",
    //   so a 2-output device or an offline export never has cue).
    // - A cued track's channel output (after Level, Pan, MUTE) goes to the
    //   CUE bus instead of MAIN, crossfaded over the channel's smoothing
    //   time (its TRACK FX, DELAY and REVERB included, go with it). Several
    //   tracks may be on cue.
    // - The CUE output: the cued tracks' sum, delayed by output_latency()
    //   so it lines up with MAIN, blended with MAIN after the limiter and
    //   before the master fader: out = cue_level x ((1 - mix) x CUE + mix x
    //   MAIN), mix the CUE MIX (0 cue only .. 1 main only; 0.3 by default:
    //   30 % MAIN, 70 % CUE), then a safety clamp at 0 dBFS (no limiter).
    //   The master gain and COMP / LIMIT apply to MAIN only.
    static constexpr std::uint32_t cue_output_none = 0xFFFFFFFFu;
    void set_cue_output(std::uint32_t first_channel) noexcept
    {
        cue_first_.store(first_channel, std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t cue_output() const noexcept { return cue_first_.load(std::memory_order_relaxed); }
    // True when the last block wrote CUE to its pair.
    [[nodiscard]] bool cue_live() const noexcept { return cue_live_.load(std::memory_order_relaxed); }
    // False for a track out of range.
    bool set_track_cue(std::size_t track, bool on) noexcept;
    [[nodiscard]] bool track_cue(std::size_t track) const noexcept;
    // CUE MIX in [0, 1] (clamped), the share of MAIN; NaN refused.
    bool set_cue_mix(float main_share) noexcept;
    [[nodiscard]] float cue_mix() const noexcept { return cue_mix_.load(std::memory_order_relaxed); }
    // CUE level: -inf to +6 dB, ramped like a track's Level; NaN refused.
    bool set_cue_level_db(float db) noexcept { return cue_fader_.set_level_db(db); }
    [[nodiscard]] float cue_level_db() const noexcept { return cue_fader_.level_db(); }

    // CLICK (issue #78, ADR 0066, 0070): a metronome. Any thread; the
    // audio thread picks a change up at its next block (the level at the
    // next click).
    // - A click on each grid beat boundary while the transport plays (the
    //   bar line it starts on included), at the boundary's frame: a
    //   synthesised blip (click_sound()), the accent (higher and louder)
    //   on each bar line. Not while stopped or armed.
    // - The count-in: PLAY with set_count_in_bars(n), n = 1 or 2, starts
    //   counting at the grid's next bar line (at once if the next frame is
    //   one) and the transport starts n bars later, on a bar line. The
    //   count-in clicks even with CLICK off. While counting the transport
    //   reports armed (transport events and transport_mode()); STOP ends
    //   it. REC starting the transport has no count-in.
    // - The route: CUE (the default) adds it to the cue bus, before the
    //   delay that lines CUE up with MAIN; MAIN adds it to MAIN after COMP
    //   and before LIMIT (so it can't clip with LIMIT on; the limiter's
    //   delay lines it up). CUE with the pair not live falls back to MAIN.
    //   Either way it comes out output_latency() frames after its beat,
    //   with the music played on that beat.
    // - Export: set_export(true) silences it and skips the count-in.
    enum class ClickRoute : std::uint8_t { cue, main };
    static constexpr float click_level_max_db = 0.0f;
    static constexpr std::uint32_t count_in_max_bars = 2;
    void set_click_on(bool on) noexcept { click_on_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] bool click_on() const noexcept { return click_on_.load(std::memory_order_relaxed); }
    // -inf to 0 dB (higher clamps); NaN refused. -6 dB by default.
    bool set_click_level_db(float db) noexcept;
    [[nodiscard]] float click_level_db() const noexcept { return click_level_db_.load(std::memory_order_relaxed); }
    void set_click_route(ClickRoute route) noexcept { click_route_.store(route, std::memory_order_relaxed); }
    [[nodiscard]] ClickRoute click_route() const noexcept { return click_route_.load(std::memory_order_relaxed); }
    // True when the last block's click went to CUE (the route CUE, the pair live).
    [[nodiscard]] bool click_on_cue() const noexcept { return click_on_cue_.load(std::memory_order_relaxed); }
    // 0 (the default), 1 or 2 bars; more refused. Taken when PLAY is pressed.
    bool set_count_in_bars(std::uint32_t bars) noexcept;
    [[nodiscard]] std::uint32_t count_in_bars() const noexcept { return count_in_bars_.load(std::memory_order_relaxed); }
    // The count-in at the first frame of the last block: 0 when none runs,
    // else the clicks left (all of them while it waits for its bar line).
    [[nodiscard]] std::uint32_t count_in_beats_left() const noexcept
    {
        return count_in_left_.load(std::memory_order_relaxed);
    }
    // Clicks while the transport is stopped (HUM's SING, issue #357): on every
    // beat of the grid's bars [from_bar, to_bar) (BeatEvent::bar), as the
    // count-in's, CLICK on or off; a beat the transport plays from is CLICK's
    // alone. Nothing is started. An empty range: none (the default). The
    // audio thread picks a change up at its next beat.
    void set_click_bars(std::uint32_t from_bar, std::uint32_t to_bar) noexcept
    {
        click_bars_.store(from_bar < to_bar ? (std::uint64_t{from_bar} << 32) | to_bar : 0, std::memory_order_relaxed);
    }
    // AUDITION (issue #105, ADR 0130, 0133; audition.hpp): one audition voice
    // that loops a region of a track's sound while a SHAPE marker is held.
    // Control thread (the calls push commands; false when a queue is full).
    // - start_audition: plays `sound` of `track` (its source frames: the
    //   zone's source, or its sample without one, as the track's current
    //   snapshot has it when the command is due) from region.start, looping
    //   [start, end) raw, at the sound's own pitch and speed; with
    //   region.crossfade > 0 (frames of that sound: a loop marker's
    //   audition, e.g. ZoneLoop::crossfade_ms x 0.001 x the source's rate)
    //   the wrap is the zone loop's X-Fade seam. A newer start replaces the
    //   one playing (it fades out over 5 ms while the new one starts). A
    //   track without that sound: the audition stops.
    // - move_audition: the region moves; a changed start jumps the read to
    //   it, a changed end only moves the wrap (a read past it wraps at once).
    // - stop_audition: a 5 ms fade, then silent. PANIC (and PANIC HOLD)
    //   stops it the same way; export (set_export) cuts it.
    // - Where it goes: into the CUE bus when CUE is live (after the cued
    //   tracks' sum is lined up with MAIN, before CUE MIX's blend, so at the
    //   CUE level and through its 0 dBFS clamp); otherwise into MAIN at
    //   unity after COMP ▸ LIMIT and before the master fader (not limited
    //   and not delayed by the lookahead, so it is heard as the sound is;
    //   the master fader and meters see it, and so does a master track's
    //   listen buffer). The track's own notes play on.
    // - Lifetime: the voice holds the snapshot its sound came from the way
    //   a voice does (the top of this file), so a sound replaced mid-
    //   audition plays on until the audition lets go of it.
    [[nodiscard]] bool start_audition(std::size_t track, SoundSlot sound, const AuditionRegion& region) noexcept;
    [[nodiscard]] bool move_audition(std::int64_t start, std::int64_t end) noexcept;
    [[nodiscard]] bool stop_audition() noexcept;
    // Any thread, as of the last block: the audition plays (not fading
    // out), and whether that block put it on CUE (else MAIN): SHAPE's
    // "HEARING ON CUE / ON MAIN" line (issue #106).
    [[nodiscard]] bool audition_playing() const noexcept { return audition_playing_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool audition_on_cue() const noexcept { return audition_on_cue_.load(std::memory_order_relaxed); }

    // HEAR (issue #327, ADR 0362; engine_hear.cpp): an extra player that
    // loops one clip with a track's sound, to listen before picking it.
    // Control thread (the calls push commands; false when a queue is full,
    // or start_hear's track or clip does not exist).
    // - start_hear: plays `clip`, looped from its tick 0, with `track`'s
    //   sound: its zone as the track's current snapshot has it (A/B,
    //   keymaps, SHAPE, filter, envelopes, FM, VARI), at the track's Level
    //   and Pan; not its MIDI FX, TRACK FX, COMP or MUTE / SOLO, nor its
    //   modulation. From the grid's next bar line while the transport runs
    //   (armed or counting in too), at once while it is stopped; then on its
    //   own clock (the grid's beats, whatever the transport does next). One
    //   at a time: a start replaces the HEAR playing (its notes end) or
    //   waiting. Asks the track's pitch caches for the clip's keys.
    // - The voices: a pool of their own (EngineConfig::hear_voices, fade
    //   slots and live shifters) reading the track's snapshot and pitch
    //   copies, so the track's voices are never stolen or touched; the
    //   track plays on as it was.
    // - Its notes are not recorded, not posted (no clip_note / clip_step
    //   events: not the track's clip notes, not to MIDI out), not counted in
    //   voice_count, and don't reach the NOTE or ENV modulators.
    // - Where it goes: with CUE live (cue_live), into the CUE bus only, with
    //   the cued tracks (lined up with MAIN, at the CUE level); otherwise
    //   into MAIN after COMP and before LIMIT, as the CLICK on MAIN.
    // - It stops (its notes released within panic_release_ms) at
    //   stop_hear, STOP ALL, PANIC, the track's sound cleared or gone, and
    //   its clip removed; export (set_export) and prepare() cut it.
    [[nodiscard]] bool start_hear(std::size_t track, ClipId clip);
    [[nodiscard]] bool stop_hear() noexcept;
    // Any thread, as of the last block.
    [[nodiscard]] HearStatus hear_status() const noexcept;

    // PREVIEW (issue #449; preview.hpp, engine_preview.cpp): plays audio
    // rendered ahead (render_sound_preview, render_clip_preview): FROM SET's
    // preview of another set's sound or clip. One at a time.
    // Control thread (one), the hand-over lock-free (a SnapshotExchange: the
    // audio is freed on the housekeeping thread, never the audio thread).
    // - start_preview: replaces the preview playing (it fades out over
    //   5 ms) and plays `audio` from its frame 0: while the transport runs
    //   (or is armed, or counts in), from its quantize point on the grid
    //   (the next bar line or beat, as a launch lands; immediate: at once);
    //   while it is stopped, at once, the transport left stopped. A looping
    //   one wraps to loop_start at its end and plays until stopped; else it
    //   ends at its end. False (nothing changes) for no audio, or audio
    //   rendered at another rate than the engine's.
    // - stop_preview: the one playing fades out over 5 ms.
    // - It also fades out at PANIC (and PANIC HOLD); export (set_export) and
    //   prepare() cut it.
    // - Where it goes: as the audition does: into the CUE bus when CUE is
    //   live, else into MAIN at unity after COMP and LIMIT, before the
    //   master fader. No track, voice or clip of the set is touched.
    bool start_preview(std::unique_ptr<const PreviewAudio> audio);
    void stop_preview();
    // Any thread, as of the last block.
    [[nodiscard]] PreviewStatus preview_status() const noexcept;

    // MODULATION (issue #108, ADR 0064, 0135, 0136; mod_params.hpp,
    // mod_matrix.hpp): one global bank of 16 modulators (M1..M16 = 0..15)
    // and up to 256 assignments, summed on the audio thread once per
    // 32-frame sub-block: effective = clamp(base + the sum of each
    // assignment's FROM + v x (TO - FROM), 0, 1) in the target's 0..1 (its
    // spec; ADR 0188), the base being the player's value from the setters.
    // Control thread (one): each call changes the control thread's copy of
    // the bank at once (modulation() reads it; a refusal changes nothing)
    // and sends the change to the audio thread, which applies it at its
    // next block (heard from the sub-block after). Results: ok; invalid (a
    // modulator out of range, a target that is not modulatable, NaN, a
    // modulator's own setting); full (256 assignments: assign refused; a
    // change to an existing one still works); not_found (remove);
    // queue_full (nothing sent, nothing changed).
    // - set_modulator: its type and all its settings (a new type starts at
    //   its settings; MACRO to MACRO glides to a new value over its
    //   smoothing). Its assignments stay.
    // - set_modulator_setting: one setting (by the type's enum, e.g.
    //   MacroSetting::value), clamped to its range.
    // - assign_modulation: adds an assignment, or changes the range (FROM,
    //   TO) of the one with the same modulator, target and SEL flag; a
    //   range of 0 / 0 removes it (ok whether it was there or not).
    // - remove_modulation: removes that one.
    // - clear_modulator: no type, default settings, none of its assignments.
    // Targets: mod_params.hpp (the channel: level, pan; ...).
    [[nodiscard]] ModResult set_modulator(std::size_t modulator, const ModulatorSettings& settings) noexcept;
    [[nodiscard]] ModResult set_modulator_setting(std::size_t modulator, std::size_t setting, float value) noexcept;
    [[nodiscard]] ModResult assign_modulation(const ModAssignment& assignment) noexcept;
    [[nodiscard]] ModResult remove_modulation(std::size_t modulator, const ModAddress& target,
                                              bool follow_selected = false) noexcept;
    [[nodiscard]] ModResult clear_modulator(std::size_t modulator) noexcept;
    // Control thread: the bank as the calls above left it.
    [[nodiscard]] const ModBank& modulation() const noexcept { return mod_bank_; }
    // This engine's parameter addresses (dense indices, validity).
    [[nodiscard]] const ModParamIndex& mod_params() const noexcept { return mod_.index(); }
    // Any thread, as of the last block: a modulator's output (0..1).
    [[nodiscard]] float modulator_output(std::size_t modulator) const noexcept
    {
        return modulator < modulator_count ? mod_outputs_[modulator].load(std::memory_order_relaxed) : 0.0f;
    }
    // Any thread, as of the last block: a STEP modulator's playing step
    // (0..count-1; issue #113, the tap grid of #123), -1 for other types.
    [[nodiscard]] int modulator_step(std::size_t modulator) const noexcept
    {
        return modulator < modulator_count ? mod_steps_[modulator].load(std::memory_order_relaxed) : -1;
    }
    // Readouts (issue #119, ADR 0135, 0147; mod_readout.hpp). One reader
    // thread (the UI, once per frame): the newest snapshot the audio thread
    // published: every modulator's output and, per assignment of the bank
    // playing, its target's base and effective value in 0..1 and the range
    // it can swing it over, all from one block. Published at the end of a
    // block, at most every mod_readout_interval_ms (the first block after
    // prepare() publishes). The reference stays valid and unchanged until
    // the next call; serial says whether it is new. Never waits.
    [[nodiscard]] const ModReadout& mod_readout() noexcept { return mod_readout_.read(); }
    // SCENE modulators (issue #258, ADR 0303; mod_matrix.hpp): one value
    // (0..1) per scene, or unset (the modulator's DEFAULT). Control thread:
    // the table changes here at once and is published to the audio thread
    // as an immutable snapshot (heard from its next block).
    // - set_modulator_scene_value: `scene`'s value in a SCENE modulator,
    //   clamped to 0..1. invalid: a modulator out of range or not of type
    //   SCENE, a scene the engine doesn't have, NaN.
    // - unset_modulator_scene_value: back to DEFAULT. not_found: it was
    //   unset; invalid as above.
    // - modulator_scene_value: the value, or nullopt when unset (or not a
    //   SCENE modulator).
    // - modulator_scene_values: the set values of a modulator, by scene id.
    // The table follows the scenes: a deleted scene's values go (and come
    // back with undo_delete_scene), a duplicated scene's copy takes the
    // original's, a moved or edited scene keeps them. A modulator cleared,
    // or set to another type, loses its values. The set holds them
    // (SetModulators::scene_values).
    [[nodiscard]] ModResult set_modulator_scene_value(std::size_t modulator, SceneId scene, float value);
    [[nodiscard]] ModResult unset_modulator_scene_value(std::size_t modulator, SceneId scene);
    [[nodiscard]] std::optional<float> modulator_scene_value(std::size_t modulator, SceneId scene) const;
    [[nodiscard]] std::span<const ModSceneValue> modulator_scene_values(std::size_t modulator) const noexcept;
    // Any thread, as of the last block: the current scene as SCENE
    // modulators follow it (the last launched scene from its launch frame;
    // no_scene: none, the modulators send DEFAULT). ModReadout::scene has it
    // too, with the outputs it goes with.
    [[nodiscard]] SceneId modulator_scene() const noexcept { return mod_scene_now_.load(std::memory_order_relaxed); }
    // Control thread: the type in the slot of `address` (an EffectType for
    // TRACK FX, a MidiFxType for MIDI FX, the target modulator's ModType for
    // modulator settings, 0 elsewhere), its spec in units (mod_target_spec)
    // and a 0..1 value of it in its units (mod_display_value; NaN when it is
    // not a continuous parameter there). For a SEL assignment pass the
    // resolved address (ModAssignmentReadout::resolved).
    [[nodiscard]] std::uint8_t mod_target_kind(const ModAddress& address) const;
    [[nodiscard]] const ModParamSpec* mod_target_spec(const ModAddress& address) const;
    [[nodiscard]] float mod_display_value(const ModAddress& address, float unit) const;

    // Offline export (ADR 0008) sets this: no click and no count-in.
    void set_export(bool on) noexcept { export_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] bool export_render() const noexcept { return export_.load(std::memory_order_relaxed); }
    // EXPORT stems (issue #158): the tap above, or {} for none. Control
    // thread, not while rendering. With a tap every channel and return is
    // applied in place on its bus (the same samples it adds to MAIN).
    void set_stem_tap(StemTap tap) noexcept { stem_tap_ = tap; }

    // SPECTRUM analysis taps (issue #223, ADR 0249, 0261; analysis_tap.hpp):
    // a point of the mix copied as mono (L + R) / 2 into a ring the UI reads.
    // Control thread, all three (the reader is the thread that adds).
    //   add_analysis_tap: a new tap at `point` (`track` for track_pre /
    //     track_post; ignored for main). Allocates its ring the first time
    //     its slot is used (kept for the engine's life, reused by later taps)
    //     and sends the command that starts it: it reads frames from the
    //     block the audio thread takes it in. None ({}) when 8 taps are
    //     active, the track is out of range or the command queue is full.
    //     Two taps on one point are two taps (each its own ring).
    //   drop_analysis_tap: stops it (the command; its id reads nothing at
    //     once). False for an id that is not active, or a full queue.
    //   read_analysis_tap: the latest min(out.size(), analysis_ring_frames)
    //     frames into the front of `out` (AnalysisRead: how many, the tap's
    //     running frame count, the rate). Never waits.
    // A tap names a track by index; the engine's tracks are fixed
    // (track_count()), so a set loaded, a track cleared or its sound
    // replaced leave the tap on that track, reading what it now plays. The
    // app moves a tap by dropping it and adding another. prepare() restarts
    // every tap (same id, its count running on, only frames at the new rate
    // read). With no tap active the audio thread does nothing for them.
    [[nodiscard]] AnalysisTapId add_analysis_tap(AnalysisPoint point, std::size_t track = 0);
    bool drop_analysis_tap(AnalysisTapId id) noexcept;
    [[nodiscard]] AnalysisRead read_analysis_tap(AnalysisTapId id, std::span<float> out) const noexcept;
    // Control thread: taps added and not dropped.
    [[nodiscard]] std::size_t analysis_taps_active() const noexcept;
    // Tests: frames the audio thread has written into the taps' rings, all
    // taps together (0 while no tap ever ran: no work).
    [[nodiscard]] std::uint64_t analysis_frames_written() const noexcept
    {
        return analysis_frames_written_.load(std::memory_order_relaxed);
    }

    // The click's samples at full level (accent: the bar line's), built in
    // prepare() for its rate; empty before. Control thread, not while
    // rendering (tests compare against them).
    [[nodiscard]] std::span<const float> click_sound(bool accent) const noexcept
    {
        return accent ? std::span<const float>(click_accent_) : std::span<const float>(click_beat_);
    }

    struct TrackStatus {
        TrackSource source;
        bool monitor = false;
        // The buffer the audio thread writes (or is about to): null without
        // a live source or before prepare(). Holding it keeps it alive and
        // readable (ListenBuffer::read) after a source change.
        std::shared_ptr<const ListenBuffer> buffer;
    };
    // Any thread but the audio thread. Empty for a track out of range.
    [[nodiscard]] TrackStatus track_status(std::size_t track) const;
    // Frames of the take limit (listen_seconds, 30 s) at the prepared rate
    // (0 before prepare()). Each live track's buffer holds this plus the
    // take copy margin (ListenBuffer::held()).
    [[nodiscard]] std::size_t listen_frames() const;

    // STOP keeps the take (issue #14; see take.hpp).
    // Any thread but the audio thread (it pushes a command: one producer).
    // False if the command queue is full.
    // `into`: the sound the take goes into: A (STOP), or B (STOP INTO B,
    // issue #17). A second press while armed keeps at once, into the sound
    // of that press.
    [[nodiscard]] bool press_stop(std::size_t track, SoundSlot into = SoundSlot::a) noexcept
    {
        return push_command(
            Command::make_stop_take(static_cast<std::uint32_t>(track), 0, static_cast<std::uint8_t>(into)));
    }
    // Issue #98 (ADR 0121). KEEP N BARS: STOP with its length given (1, 2, 4
    // or 8; one that does not fit falls back as the take length does): arms,
    // and keeps the last `bars` bars at the bar line; a second press while
    // armed keeps at once (that press's length and sound).
    [[nodiscard]] bool press_keep(std::size_t track, std::uint32_t bars, SoundSlot into = SoundSlot::a) noexcept
    {
        return push_command(Command::make_stop_take(static_cast<std::uint32_t>(track), 0,
                                                    static_cast<std::uint8_t>(into),
                                                    static_cast<std::uint8_t>(bars > 255 ? 255 : bars)));
    }
    // REC: the first press starts a take at the frame it is due; the next
    // stops it there and keeps exactly what was played between (free length,
    // into the sound of the first press). It stops by itself at the take
    // limit (30 s) after its start, keeping what it has. Independent of STOP /
    // KEEP: the track keeps listening, and a KEEP while REC runs works. A
    // press due within take_rec_grace_seconds after the limit stopped a take
    // was meant to stop it: it does nothing.
    static constexpr double take_rec_grace_seconds = 0.5;
    // (Not press_rec: that is ● REC into a clip, issue #36.)
    [[nodiscard]] bool press_take_rec(std::size_t track, SoundSlot into = SoundSlot::a) noexcept
    {
        return push_command(
            Command::make_take_rec(static_cast<std::uint32_t>(track), 0, static_cast<std::uint8_t>(into)));
    }
    // Any thread but the audio thread. Chooses the take length (1, 2, 4 or 8
    // bars) at the current tempo. Refused (nothing changed; .fits false, with
    // its reason()) if it does not fit in the take limit, is not a take length,
    // or the track is out of range.
    TakeLengthCheck set_take_length(std::size_t track, std::uint32_t bars);
    // The length chosen (0 for a track out of range), and the one STOP keeps
    // at the current tempo: the longest that fits, up to the chosen one.
    [[nodiscard]] std::uint32_t take_length(std::size_t track) const;
    [[nodiscard]] std::uint32_t effective_take_length(std::size_t track) const;
    // Any thread: whether `bars` fits at the current tempo.
    [[nodiscard]] TakeLengthCheck check_take_length(std::uint32_t bars) const noexcept
    {
        return pun::engine::check_take_length(bars, tempo_bpm(), beats_per_bar(), listen_seconds_);
    }
    [[nodiscard]] double take_limit_seconds() const noexcept { return listen_seconds_; }
    [[nodiscard]] double take_copy_margin_seconds() const noexcept { return take_margin_seconds_; }
    // Any thread. The device's input latency in frames, as the platform
    // reports it; negative: unknown (0 is used, and TakeInfo says so).
    // Takes from input sources are shifted by it (ADR 0009); master takes are not.
    void set_input_latency(std::int64_t frames) noexcept { input_latency_.store(frames, std::memory_order_relaxed); }
    [[nodiscard]] std::int64_t input_latency() const noexcept
    {
        return input_latency_.load(std::memory_order_relaxed);
    }
    // Not the audio thread: the take copier. Copies every marked take whose
    // range has been written, keeps it (or nothing), and posts a take event.
    // The housekeeping thread runs it every period; an offline render that
    // outruns real time calls it between blocks. Returns how many were done.
    std::size_t copy_takes();
    // Issue #456 (set-wide UNDO, ADR 0477 item 5): a take's landing is a
    // step, made where it lands. With `on` the copier copies a kept take and
    // leaves it for the caller (apply_pending_take, on the control thread):
    // the sound and the take event wait until then. pending_take() is the
    // track and sound the next one goes into, while one waits.
    void set_takes_by_caller(bool on) noexcept { takes_by_caller_.store(on, std::memory_order_release); }
    struct PendingTakeLanding {
        std::size_t track = 0;
        SoundSlot into = SoundSlot::a;
    };
    [[nodiscard]] std::optional<PendingTakeLanding> pending_take() const;
    // Not the audio thread: lands the oldest waiting take. False if none.
    bool apply_pending_take();
    // Any thread but the audio thread. The track's last take (TakeInfo::taken
    // false if none yet, or a track out of range).
    [[nodiscard]] TakeInfo last_take(std::size_t track) const;
    // Any thread but the audio thread (issue #15; take_sink.hpp). Where kept
    // takes go; nullptr (the default): nowhere. The sink must stay alive
    // until it is replaced, or the engine is destroyed: once this returns,
    // the old sink is not called again.
    void set_take_sink(TakeSink* sink);
    // Any thread but the audio thread (issue #25, ADR 0045). A kept take
    // read back from disk (RECENT SOUNDS) is about to be published as the
    // zone's source. Returns a new take id (never one the copier gives out).
    // When take.source is next published as a new source (or now, if it
    // already is the zone's source):
    //   - its roots go to the take sink under that id, as for a take just
    //     kept, so the sink can rewrite the take's metadata (tell the sink
    //     about the id first);
    //   - with root_by_hand, note / cents become a root set by hand: they
    //     win over key detection, which still runs and is reported
    //     (KeyStatus::detection), until the source changes.
    // One take waits at a time: a later call replaces it. 0 if take.source
    // is null.
    std::uint64_t expect_reloaded_take(const ReloadedTake& take);

    // Any thread: the transport tempo as last seen by the audio thread (for
    // a duration in bars, which records the tempo when it is set; ADR 0026).
    [[nodiscard]] double tempo_bpm() const noexcept { return tempo_bpm_.load(std::memory_order_relaxed); }
    // The meter (ADR 0323): of the bar in progress, as the audio thread last
    // saw it (it changes when a new meter lands on its bar line).
    [[nodiscard]] std::uint32_t beats_per_bar() const noexcept
    {
        return beats_per_bar_.load(std::memory_order_relaxed);
    }
    // Any thread: the meter from the grid's next bar line on (differs from
    // beats_per_bar() while a change waits for its bar line), and the meter
    // anchor: the grid beat (a bar line) where the current meter started.
    [[nodiscard]] std::uint32_t next_beats_per_bar() const noexcept
    {
        return next_beats_per_bar_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::int64_t meter_beat() const noexcept { return meter_beat_.load(std::memory_order_relaxed); }
    // Control thread: the set's meter as last asked for (a set_beats_per_bar
    // command pushed, or the set opened), before it lands on a bar line: what
    // the set saves, and what a new clip's whole bars are of (ADR 0323;
    // clip_beats_for_bars).
    [[nodiscard]] std::uint32_t set_meter() const noexcept
    {
        return set_beats_per_bar_.load(std::memory_order_relaxed);
    }
    // Any thread: the bar grid's beat position (issue #19) at the first frame
    // of the last block, for a bar.beat readout. Runs whether or not the
    // transport plays; exact boundaries come as beat events.
    [[nodiscard]] double grid_beat_position() const noexcept
    {
        return grid_beat_position_.load(std::memory_order_relaxed);
    }
    // Any thread: the transport (issue #30) at the first frame of the last
    // block: its beat position since the last start (held while stopped),
    // for a bar.beat song-position readout, and whether it plays or waits
    // for the grid's next bar line. Exact changes come as transport events.
    [[nodiscard]] double transport_beat_position() const noexcept
    {
        return transport_beat_position_.load(std::memory_order_relaxed);
    }
    enum TransportMode : std::uint8_t { transport_stopped, transport_armed, transport_playing };
    [[nodiscard]] TransportMode transport_mode() const noexcept
    {
        return static_cast<TransportMode>(transport_mode_.load(std::memory_order_relaxed));
    }

    // MIDI always listening (issue #34; see the top of this file). Any thread
    // but the audio thread; never blocks it. The notes played on the track
    // that sound within grid beats [from_beat, to_beat) (pair_played_notes():
    // ordered by note on, a note still held is marked held), looking back at
    // most played_window_beats() from grid_beat_position(): older notes are
    // dropped. Empty for a track out of range.
    [[nodiscard]] std::vector<PlayedNote> notes_played(std::size_t track, double from_beat, double to_beat) const;
    // The window: EngineConfig::played_notes_bars bars of the grid.
    [[nodiscard]] double played_window_beats() const noexcept
    {
        return static_cast<double>(played_notes_bars_) * static_cast<double>(beats_per_bar());
    }
    // The track's ring (nullptr for a track out of range): every event held,
    // the count written (diagnostics, tests).
    [[nodiscard]] const PlayedNotesBuffer* played_notes(std::size_t track) const noexcept
    {
        return track < played_.size() ? played_[track].get() : nullptr;
    }

    // Clips (issue #32; see the top of this file). Control thread: the
    // project's clips. The engine's housekeeping frees replaced versions.
    [[nodiscard]] ClipStore& clip_store() noexcept { return clip_store_; }
    [[nodiscard]] const ClipStore& clip_store() const noexcept { return clip_store_; }
    // Control thread (it pushes a command: one producer). The track plays
    // `clip` from the next block (no_clip: stops its clip), and its pitch
    // caches are asked for the clip's pitches. False if the queue is full or
    // the track is out of range. A clip id with no clip plays nothing.
    [[nodiscard]] bool play_clip(std::size_t track, ClipId clip);
    [[nodiscard]] bool stop_clip(std::size_t track) { return play_clip(track, no_clip); }
    // Control thread (it pushes a command). Launches `clip` on the track at
    // the next quantize point (see the top of this file): `quantize` project
    // takes the clip's own, else the project's. False if the queue is full or
    // the track is out of range.
    [[nodiscard]] bool launch_clip(std::size_t track, ClipId clip,
                                   LaunchQuantize quantize = LaunchQuantize::project);
    // Stops the track's clip at the next quantize point (the playing clip's,
    // or `quantize`); with nothing playing, cancels a pending launch.
    [[nodiscard]] bool launch_stop(std::size_t track, LaunchQuantize quantize = LaunchQuantize::project)
    {
        return launch_clip(track, no_clip, quantize);
    }
    // Control thread (it pushes a command). Launches `scene` on every track at
    // one quantize point (see the top of this file): `quantize` project takes
    // the scene's own, else the project's. The pitch caches are asked for its
    // clips' pitches. False if there is no such scene or the queue is full.
    [[nodiscard]] bool launch_scene(SceneId scene, LaunchQuantize quantize = LaunchQuantize::project);
    // Control thread (it pushes a command). Launches the clip in slot `track` of
    // `scene` on that track alone, as launch_clip (an empty slot stops the
    // track), and tags the track with the scene like a scene launch does
    // (TrackClip::scene, pending_scene), so an edit from that cell moves the
    // track with the slot (issue #75). It doesn't make the scene the one
    // playing. False if there is no such scene or track, or the queue is full.
    [[nodiscard]] bool launch_cell(SceneId scene, std::size_t track, LaunchQuantize quantize = LaunchQuantize::project);
    // STOP ALL: every track stops at one quantize point (`quantize`, else the
    // project's), and the playing scene with them. With nothing playing it
    // cancels every pending launch. False if the queue is full.
    [[nodiscard]] bool stop_all(LaunchQuantize quantize = LaunchQuantize::project);
    // Any thread: the scene playing and the one waiting, as of the audio
    // thread's last change.
    [[nodiscard]] SceneLaunchState scene_launch_state() const noexcept;
    // Control thread. The project's launch quantize (bar by default; project
    // means bar), used by clips that follow it. Taken when a launch is due.
    // A change bumps set_revision() (issue #138).
    void set_launch_quantize(LaunchQuantize quantize) noexcept
    {
        const auto v = static_cast<std::uint8_t>(quantize == LaunchQuantize::project ? LaunchQuantize::bar : quantize);
        if (launch_quantize_.exchange(v, std::memory_order_relaxed) != v) {
            bump_set_revision(set_change_transport);
        }
    }
    [[nodiscard]] LaunchQuantize launch_quantize() const noexcept
    {
        return static_cast<LaunchQuantize>(launch_quantize_.load(std::memory_order_relaxed));
    }
    // Control thread. + ADD LAST's length for a new clip (ADR 0404, issue
    // #372): 1, 2, 4 or 8 bars (anything else: 2), saved with the set. The
    // caller passes it as AddLastOptions::new_bars. A change bumps
    // set_revision().
    void set_add_last_bars(std::uint32_t bars) noexcept
    {
        const std::uint32_t v = add_last_length_or_default(bars);
        if (add_last_bars_.exchange(v, std::memory_order_relaxed) != v) {
            bump_set_revision(set_change_transport);
        }
    }
    [[nodiscard]] std::uint32_t add_last_bars() const noexcept { return add_last_bars_.load(std::memory_order_relaxed); }

    // Any thread but the audio thread: the track's clip as of the last
    // change the audio thread made (never blocks it; a seqlock it writes).
    [[nodiscard]] TrackClip track_clip(std::size_t track) const noexcept;

    // + ADD LAST (issue #35; add_last.hpp). Control thread: the notes played
    // on the track over the last clip length (to the bar line just passed),
    // quantized to the clip's step length and added to the clip as one new
    // version (an overdub). With no clip (none given and none current, or
    // one that no longer exists) it makes a new clip of options.new_bars /
    // new_step; launching it is the caller's. Nothing played in the window:
    // nothing changes (result.clip is no_clip). The press is
    // grid_beat_position(). Reads at most played_window_beats() back.
    AddLastResult add_last(std::size_t track, const AddLastOptions& options = {});

    // ● REC (issue #36; record.hpp). Control thread. Idle: arms the track
    // with `options` (kept for the pass). The pass records into the track's
    // current clip; with none it first makes a clip of options.new_bars /
    // new_step and launches it at the bar line. With the transport stopped it
    // also starts it (it arms, and starts on the same bar line). Otherwise
    // (options ignored): armed, disarms; recording, stops at the next bar
    // line; stopping, stops at once. False if the queue is full or the track
    // is out of range.
    bool press_rec(std::size_t track, const RecordOptions& options = {});
    // Any thread but the audio thread: the track's REC phase as of the last
    // change the audio thread made (a seqlock it writes; never blocks it).
    [[nodiscard]] RecStatus rec_status(std::size_t track) const noexcept;
    // Control thread, often (the app: its UI timer; at least once a bar).
    // Takes up passes the audio thread started, places what was played in
    // them into their clips and publishes a new clip version where that
    // changed the clip (REPL clears a beat ahead of the playhead); finishes
    // the passes that ended. Returns the passes finished by this call.
    std::vector<RecordResult> update_recording();
    // Control thread: the track's last finished pass (pass 0: none yet).
    [[nodiscard]] RecordResult last_record(std::size_t track) const;

    // Clip editing (issue #37; clip_edit.hpp, clip_history.hpp). Control
    // thread. An edit gesture on the clip, published as one new version
    // (playback takes it at the next block). Each gesture that changes the
    // clip is one undo step; `continues_gesture` (a drag) folds it into the
    // last step if that step made the current version. Refused while a
    // ● REC pass is armed or recording into the clip (the pass would
    // overwrite the edit; ADR 0072). Undo / redo republish the version from
    // before / after the step as a new version. + ADD LAST and a REC pass
    // are one step each (taken from their `previous`).
    //
    // Shared clips (issue #39; see the top of this file): `track` names the
    // use the edit comes from (no_track: the clip itself, every use, as a
    // LINKED clip). When the clip has a use other than `track` and is not
    // LINKED, the edit goes into a copy (result.clip, copied, kept_by) and
    // `track`, if it uses the clip, is repointed to the copy; the original
    // is untouched. Undo of that first step goes back to the original.
    ClipEditResult edit_clip(ClipId clip, const ClipEdit& edit, bool continues_gesture = false,
                             std::size_t track = no_track);
    // Any change to the contents, as one gesture.
    ClipEditResult edit_clip_contents(ClipId clip, ClipContents contents, bool continues_gesture = false,
                                      std::size_t track = no_track);
    ClipEditResult undo_clip(ClipId clip);
    ClipEditResult redo_clip(ClipId clip);
    // PRINT FX (issue #446, ADR 0469). Control thread. `clip` (no_clip: the
    // track's current clip) through the track's printable MIDI FX that are
    // ON (midi_fx_print.hpp: offline, with the set's tempo and meter and the
    // modulation bank), as a new clip named "<name> PRINT" that takes the
    // clip's place on `track` only: as its clip (playing: from the clip's
    // next loop start; else at once) and in its slot of the scene it plays
    // from (else the playing scene), if that slot holds the clip. The
    // printed effects switch OFF where the print lands (GLIDE stays as it
    // is). Every other use keeps the original. One undo step on the print:
    // undo_clip() puts the original back in both places and the effects ON.
    PrintFxResult print_midi_fx(std::size_t track, ClipId clip = no_clip);
    // A REC pass is armed or recording into the clip.
    [[nodiscard]] bool clip_recording(ClipId clip) const;
    [[nodiscard]] const ClipHistory& clip_history() const noexcept { return clip_history_; }

    // Shared clips (issue #39). Control thread. Who uses the clip now: the
    // tracks whose current clip (playing or pending) it is, counting
    // repoints sent but not yet taken by the audio thread.
    [[nodiscard]] ClipUsage clip_usage(ClipId clip) const;
    // LINKED: edits change every use (no copy). False if there is no clip.
    bool set_clip_linked(ClipId clip, bool linked) { return clip_store_.set_linked(clip, linked); }
    [[nodiscard]] bool clip_linked(ClipId clip) const { return clip_store_.linked(clip); }
    // The track's clip as the control thread will see it: track_clip() with
    // the repoints sent but not yet taken applied.
    [[nodiscard]] TrackClip current_track_clip(std::size_t track) const;
    // Removes the copies an undo let go of once the audio thread no longer
    // plays them (also done by update_recording(), edits, undo and redo).
    // Returns how many it removed.
    std::size_t drop_unused_copies();

    // Scenes (issue #58, ADR 0074; scene.hpp, scene_store.hpp). Control
    // thread. Scenes are ordered rows of slots, one per track, each pointing
    // at a clip id or empty; the store publishes them to the audio thread as
    // SceneSet snapshots (acquired at every block start). Launch (#59) uses
    // them, and the SONG CHAIN (#145) will.
    //   - create_scene: a new scene at `at` (past the end: last), its slots
    //     made one per track.
    //   - duplicate_scene: a copy right after its source (SCENE_002B), with
    //     no undo steps of its own.
    //   - delete_scene / undo_delete_scene: a delete can be undone (the last
    //     50, newest first): the scene comes back under its id, at its
    //     position, with its undo steps; slots whose clip has gone since are
    //     emptied.
    //   - move_scene: reorders (not an undo step).
    //   - edit_scene, set_scene_slot (PUT): one undo step per gesture, per
    //     scene (continues_gesture folds a drag); slots must name existing
    //     clips (else no_clip, nothing changed). undo_scene / redo_scene
    //     republish the step's before / after contents as a new version.
    // Slots count as uses of their clips (clip_usage().scenes): an edit
    // from a track (edit_clip with a track, + ADD LAST, ● REC) into a clip
    // a scene slot points at goes into a copy for that track; the slot
    // keeps the original. An edit started from a scene cell
    // (edit_scene_clip) goes into a copy for that slot when the clip has
    // any other use (another slot, or a track): the slot is repointed to
    // the copy (a new scene version, not a scene undo step), every other
    // use keeps the original; undoing the copy step points the slot back.
    // A track playing the clip from that scene's launch (or waiting to) is
    // not another use: it is repointed with the slot, seamlessly, and back
    // on undo (issue #59).
    [[nodiscard]] SceneStore& scene_store() noexcept { return scene_store_; }
    [[nodiscard]] const SceneStore& scene_store() const noexcept { return scene_store_; }
    [[nodiscard]] const SceneHistory& scene_history() const noexcept { return scene_history_; }
    SceneId create_scene(SceneContents contents = {}, std::size_t at = no_index);
    SceneId duplicate_scene(SceneId scene);
    bool delete_scene(SceneId scene);
    // The scene brought back (no_scene: nothing to undo).
    SceneId undo_delete_scene();
    [[nodiscard]] std::size_t deleted_scenes() const noexcept { return deleted_scenes_.size(); }
    bool move_scene(SceneId scene, std::size_t to);
    SceneEditResult edit_scene(SceneId scene, SceneContents contents, bool continues_gesture = false);
    // PUT: the slot points at `clip` (no_clip empties it).
    SceneEditResult set_scene_slot(SceneId scene, std::size_t track, ClipId clip, bool continues_gesture = false);
    SceneEditResult undo_scene(SceneId scene);
    SceneEditResult redo_scene(SceneId scene);
    // The set's UNDO (issue #460, ADR 0477): every scene in order, as
    // immutable versions (pointers), and a restore that makes the store hold
    // exactly `want` (the app works out which scenes a step changed): a scene
    // the store hasn't comes back under its id at its place (that very
    // version, or its contents without the clips gone since), one `want`
    // hasn't is taken out (its SONG CHAIN steps with it), one with other
    // contents gets them as a new version, then the order. Nothing that
    // plays stops or launches (a scene's slots change in place, as an
    // edit); a scene launch still waiting for a scene taken out is
    // cancelled, as by delete_scene. No queue: never refused. The engine's
    // own scene histories are left as they are. True if anything changed.
    [[nodiscard]] ScenesPart capture_scenes() const;
    bool restore_scenes(const ScenesPart& want);
    // The scene's length in beats (ADR 0323; AUTO: its longest clip's; 0:
    // AUTO with no clips, or no such scene).
    [[nodiscard]] std::uint32_t scene_length_beats(SceneId scene) const;
    // The same in whole bars of the meter now (beats_per_bar()), a part bar
    // rounded up (AUTO with no clips: 1; 0: no such scene).
    [[nodiscard]] std::uint32_t scene_length_bars(SceneId scene) const;
    // An edit of the clip in slot `track` of `scene`, started from that
    // cell (see above). Results as edit_clip; kept_by and kept_in name the
    // uses that keep the original.
    ClipEditResult edit_scene_clip(SceneId scene, std::size_t track, const ClipEdit& edit,
                                   bool continues_gesture = false);
    ClipEditResult edit_scene_clip_contents(SceneId scene, std::size_t track, ClipContents contents,
                                            bool continues_gesture = false);

    // The SONG CHAIN (issue #144, ADR 0170; chain.hpp). Control thread. One
    // chain: up to 256 steps (a scene, a length in bars or the scene's own,
    // a repeat x1..x16) and LOOP. The store publishes it to the audio thread
    // as immutable Chain versions (#145 plays it). Steps go by their
    // position (`index`); a step keeps its id (ChainStep::id) through every
    // edit, and a duplicate gets a new one.
    //   - append / insert: a new step (`at` past the end: last). A step
    //     must name an existing scene (else no_scene); a 257th is refused
    //     (full). Length and repeat are clamped (ChainStep).
    //   - move (`to` past the end: last), set scene, set length
    //     (ChainStep::default_length: back to the scene's), set repeat,
    //     duplicate (the copy right after it), delete, set LOOP.
    //   - Each edit that changes something is one undo step in the chain's
    //     own history (ChainHistory: the scene history is one per scene,
    //     the chain's one for the one chain), and bumps set_revision(); an
    //     edit that changes nothing is `unchanged` (no step, no bump).
    //     continues_gesture folds a drag of the length or repeat into the
    //     last step. undo_chain / redo_chain put back the chain before /
    //     after the step, without the steps whose scene has gone since.
    //   - Deleting a scene (delete_scene) removes its steps as part of that
    //     delete: undo_delete_scene puts them back at their places (no
    //     chain undo step either way).
    // Opening a set (restore_set) assigns the set's chain and clears its
    // history.
    [[nodiscard]] ChainStore& chain_store() noexcept { return chain_store_; }
    [[nodiscard]] const ChainStore& chain_store() const noexcept { return chain_store_; }
    [[nodiscard]] const ChainHistory& chain_history() const noexcept { return chain_history_; }
    [[nodiscard]] const ChainContents& chain() const noexcept { return chain_store_.contents(); }
    ChainEditResult append_chain_step(SceneId scene, std::uint32_t length = ChainStep::default_length,
                                      std::uint32_t repeat = 1);
    ChainEditResult insert_chain_step(std::size_t at, SceneId scene, std::uint32_t length = ChainStep::default_length,
                                      std::uint32_t repeat = 1);
    ChainEditResult move_chain_step(std::size_t index, std::size_t to);
    ChainEditResult set_chain_step_scene(std::size_t index, SceneId scene);
    ChainEditResult set_chain_step_length(std::size_t index, std::uint32_t length, bool continues_gesture = false);
    ChainEditResult set_chain_step_repeat(std::size_t index, std::uint32_t repeat, bool continues_gesture = false);
    ChainEditResult duplicate_chain_step(std::size_t index);
    ChainEditResult delete_chain_step(std::size_t index);
    ChainEditResult set_chain_loop(bool loop);
    ChainEditResult undo_chain();
    ChainEditResult redo_chain();
    // The set's UNDO (issue #460): the chain becomes `want` (its steps keep
    // their ids; a step whose scene has gone is left out), as an edit does:
    // a playing step follows its id, nothing stops. Not a step of the
    // chain's own history. True if it changed.
    bool restore_chain_contents(const ChainContents& want);
    // How many steps name the scene (IN CHAIN xN).
    [[nodiscard]] std::size_t chain_steps_of(SceneId scene) const noexcept { return chain_store_.steps_of(scene); }
    // A step's length in bars now, one pass: its own, or its scene's in bars
    // of the meter (scene_length_bars: AUTO is the longest clip, 1 if none). 0: no such
    // step.
    [[nodiscard]] std::uint32_t chain_step_bars(std::size_t index) const;

    // Playing the SONG CHAIN (issue #145, ADR 0170, 0171). Control thread
    // (each pushes a command; false if the queue is full). The audio thread
    // plays the chain through the scene launch path (source chain):
    //   - play_chain(from): transport stopped, it starts (as PLAY, with the
    //     count-in) and the step launches at once, at its start (001.1);
    //     running, the step launches on the next bar line. A step index
    //     past the end (an empty chain) does nothing. Again while playing:
    //     from that step, on the next bar line.
    //   - Each step plays length x repeat bars, counted on the grid's bar
    //     lines (a start off a bar line has an uncounted lead-in), and the
    //     next step's scene launches on the bar line where it ends, whatever
    //     the scene's quantize. Its length is read at each bar line (an
    //     edit counts from the next); an AUTO length is taken when the step
    //     starts. A step is always a launch: the same scene twice in a row
    //     restarts its clips there, and every track takes its slot again.
    //   - Edits while it plays: the playing step is followed by its id; one
    //     deleted ends on the next bar line, and the step now at its index
    //     plays; one shortened below the bars it has played ends on the next
    //     bar line.
    //   - After the last step the transport STOPs on that bar line (as STOP:
    //     clips stop, tails ring); with LOOP, step 1 again.
    //   - chain_jump(step), chain_next(), chain_previous(): on the next bar
    //     line, while the chain plays (else nothing). Next / previous go from
    //     the cued step if one waits, else the playing one; past either end
    //     they wrap with LOOP and do nothing without. A jump while HELD
    //     rejoins there.
    //   - HELD: a hand scene launch (launch_scene) while the chain plays
    //     holds it: it stops counting and advancing, the hand scene loops.
    //     chain_resume() rejoins at the step after the one that was playing,
    //     on the next bar line. A cell or clip launch doesn't hold (the next
    //     step replaces it).
    //   - Transport STOP and STOP ALL stop the chain.
    // Events: chain_position (ChainPositionEvent), and the scene launches'
    // scene_launch with source chain. chain_position() reads the last one.
    [[nodiscard]] bool play_chain(std::size_t from_step = 0);
    [[nodiscard]] bool chain_jump(std::size_t step);
    [[nodiscard]] bool chain_next() { return push_command(Command::make_chain(ChainAction::next)); }
    [[nodiscard]] bool chain_previous() { return push_command(Command::make_chain(ChainAction::previous)); }
    [[nodiscard]] bool chain_resume() { return push_command(Command::make_chain(ChainAction::resume)); }
    // Any thread: the chain's state as of the last chain_position posted
    // (flags 0: not playing).
    [[nodiscard]] ChainPositionEvent chain_position() const noexcept;

    // Control thread. Keys the pitch cache renders after the keys being
    // played (a stand-in for the keys in the track's clips; issue #9). B's
    // cache gets the notes B plays for them (+ the zone's B offset as last
    // published).
    void request_pitch_keys(std::span<const std::uint8_t> notes) { request_pitch_keys(selected_track(), notes); }
    void request_pitch_keys(std::size_t track, std::span<const std::uint8_t> notes);

    // The pitch cache of sound A, or B (issue #17), of the selected track or
    // `track` (issue #29; out of range: the last track's): stats,
    // diagnostics, and render_next() / render_all() when it has no thread
    // (PitchCacheSettings::background). Not from the audio thread.
    [[nodiscard]] PitchCache& pitch_cache(SoundSlot sound = SoundSlot::a) noexcept
    {
        return pitch_cache(selected_track(), sound);
    }
    [[nodiscard]] PitchCache& pitch_cache(std::size_t track, SoundSlot sound) noexcept
    {
        return *instrument(track).caches[index(sound)];
    }
    // The keymap copies' budget every keymap sound plans within
    // (EngineConfig::keymap_cache_bytes; its used(): every plan's bytes).
    [[nodiscard]] const KeymapBudget& keymap_budget() const noexcept { return *keymap_budget_; }

    // Control thread. False when there is no event. Audio-thread events
    // first, then key events (their own queue: not posted by the audio thread).
    [[nodiscard]] bool pop_event(Event& event) noexcept
    {
        return events_.try_pop(event) || key_events_.try_pop(event);
    }

    [[nodiscard]] bool is_prepared() const noexcept { return prepared_; }
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] std::uint32_t max_block_size() const noexcept { return max_block_size_; }

    // Frames rendered since prepare(). Read on the audio thread, or while
    // not rendering.
    [[nodiscard]] std::int64_t sample_time() const noexcept { return sample_time_; }

    // The clock the engine follows, and its own internal clock (the same
    // object unless EngineConfig::clock was set). Use from the audio thread,
    // or while not rendering.
    [[nodiscard]] Clock& clock() noexcept { return *clock_; }
    [[nodiscard]] InternalClock& internal_clock() noexcept { return internal_clock_; }

    // The voice pool, for diagnostics and tests. Read on the audio thread,
    // or while not rendering.
    [[nodiscard]] const VoicePool& voices() const noexcept { return pool_; }

    // Replaced snapshots the engine still holds because a voice started
    // under them is sounding (or the retire queue was full). Read on the
    // audio thread, or while not rendering.
    // Every track's (issue #29).
    [[nodiscard]] std::size_t held_snapshots() const noexcept;
    // The same for replaced PitchSets (both sounds' caches, every track).
    [[nodiscard]] std::size_t held_pitch_sets() const noexcept;
    // Note ons not sounded because their key had no copy (since prepare()).
    [[nodiscard]] std::uint64_t keys_not_cached() const noexcept { return keys_not_cached_; }

    // Diagnostics, readable from any thread.
    // Events lost because the event queue was full.
    [[nodiscard]] std::uint64_t dropped_events() const noexcept
    {
        return dropped_events_.load(std::memory_order_relaxed);
    }
    // Blocks that left commands in the queue because the schedule was full.
    // Nothing is lost: they are taken in a later block, and their offset
    // then counts from that block.
    [[nodiscard]] std::uint64_t schedule_overflows() const noexcept
    {
        return schedule_overflows_.load(std::memory_order_relaxed);
    }

private:
    struct Scheduled {
        std::int64_t due;
        Command command;
    };

    // A KEEP PITCH sound for one of the scenes' tempos (issue #339).
    struct TempoCopyState {
        std::shared_ptr<const Sample> source;
        ShapeReadout shape;
        std::shared_ptr<const Sample> sample;   // nullptr: not rendered yet
        bool failed = false;                    // it can't be
        std::vector<std::uint8_t> asked;        // the keys to have copies of
        std::shared_ptr<PitchCache> keys;       // theirs (not background)
    };
    // Shaping and key note state of one sound of one track; with
    // shape_mutex_ held. Per sound (issue #17), per track (issue #29).
    struct SoundState {
        // Shaping (issue #11).
        ShapeReadout requested;                         // its shape, resolved
        std::shared_ptr<const Sample> rendered_source;  // the last render: from this source,
        ShapeReadout rendered_shape;                    // with this shape,
        std::shared_ptr<const Sample> rendered;         // this sound
        // KEEP PITCH (issue #188): the stretched copy of the request, once it
        // landed; dropped when the request moves on (one per sound).
        std::shared_ptr<const Sample> stretched_source;
        ShapeReadout stretched_shape;
        std::shared_ptr<const Sample> stretched;
        std::vector<TempoCopyState> copies; // issue #339
        std::size_t copy_bytes = 0;         // what they take, planned
        std::shared_ptr<const Sample> playing_source;   // what the voices were last given
        ShapeReadout playing_shape;
        std::shared_ptr<const Sample> playing;
        // Key note (issue #12).
        std::shared_ptr<const Sample> analysed;         // the last sound handed to the analyser
        bool analyzing = false;                         // its result has not landed
        bool detected = false;                          // a result landed for this source
        PitchDetection detection;                       // the last one
        bool by_hand = false;                           // the root was set by hand for this source
        double hand_pitch = 0.0;                        // its pitch (fractional note)
        double hand_semitones = 0.0;                    // the varispeed it was set at
        std::uint8_t published_note = 0;                // the root last published
        double published_fine = 0.0;
        KeyEvent posted_key{};                          // the last key event
        bool key_posted = false;
        // Kept takes to disk (issue #15): the kept take the sound's source is, if it is one.
        std::shared_ptr<const Sample> take_source;
        std::uint64_t take_source_id = 0;
        TakeRoot posted_take_root{};                    // the last root given to the sink for it
        bool take_root_posted = false;
    };

    // One track's instrument (issue #29): its zone's snapshots, the ones
    // its voices still play, its sounds' shapers, analysers and pitch caches.
    struct Instrument {
        Instrument(std::size_t track, std::size_t held_capacity, std::size_t retire_capacity);
        ~Instrument(); // frees the held snapshots and sets
        Instrument(const Instrument&) = delete;
        Instrument& operator=(const Instrument&) = delete;

        std::size_t track;
        SnapshotExchange<ProjectSnapshot> exchange;
        // Audio thread: replaced snapshots / PitchSets still in use by voices
        // (see the top of this file), and this block's.
        std::size_t held_capacity;
        std::unique_ptr<const ProjectSnapshot*[]> held;
        std::size_t held_count = 0;
        std::unique_ptr<const PitchSet*[]> held_sets[2];
        std::size_t held_sets_count[2] = {0, 0};
        const ProjectSnapshot* snapshot = nullptr;
        const PitchSet* pitches[2] = {nullptr, nullptr};
        // Control side, with shape_mutex_ held.
        ProjectSnapshot given;                    // a copy of the last zone published for it (a take keeps its other settings)
        bool given_set = false;                   // a zone has been published for it
        std::atomic<std::uint64_t> given_serial{0}; // + 1 at every publish_zone_locked (issue #82)
        std::array<SoundState, 2> sounds;         // A, B
        // A's and B's (issue #17).
        std::unique_ptr<PitchCache> caches[2];
        std::unique_ptr<KeyAnalyzer> analyzers[2];
        std::unique_ptr<SoundShaper> shapers[2];
        std::unique_ptr<SoundStretcher> stretchers[2]; // issue #188
    };
    [[nodiscard]] Instrument& instrument(std::size_t track) noexcept
    {
        return *instruments_[track < instruments_.size() ? track : instruments_.size() - 1];
    }
    [[nodiscard]] const Instrument& instrument(std::size_t track) const noexcept
    {
        return *instruments_[track < instruments_.size() ? track : instruments_.size() - 1];
    }

    void render_block(const float* const* inputs, std::uint32_t in_channels, float* const* outputs,
                      std::uint32_t channels, std::uint32_t offset, std::uint32_t frames) noexcept;
    void post_input_levels(const float* const* inputs, std::uint32_t in_channels, std::uint32_t offset,
                           std::uint32_t frames) noexcept;
    void drain_commands() noexcept;
    void apply(const Command& command, std::int64_t now) noexcept;
    void note_on(std::uint32_t track, std::uint8_t note, float velocity, std::int64_t now) noexcept;
    // Issue #417: BREATH ahead of clip note `j` on `track`, `ticks` song ticks
    // of `tick_frames` frames from `now` (VoicePool::breathe_before).
    void breathe_ahead(std::uint32_t track, const Clip& clip, std::size_t j, std::int64_t ticks, double tick_frames,
                       std::int64_t now, std::int64_t lead_ticks = 0) noexcept;
    // Issue #416 (EARLY): how many song ticks of `tick_frames` frames before
    // clip note `j` on `track` its voice starts (VoicePool::speech_lead); 0
    // while the track has MIDI FX running.
    [[nodiscard]] std::int64_t early_ticks(std::uint32_t track, const Clip& clip, std::size_t j,
                                           double tick_frames) const noexcept;
    // Issue #415: the clip note about to start on `track` lasts `ticks` more
    // song ticks of `tick_frames` frames (VoicePool::note_length); not known
    // while the track has MIDI FX running (an ARP, GLIDE: as a live note).
    void clip_note_length(std::uint32_t track, std::int64_t ticks, double tick_frames) noexcept;
    // GLIDE (ADR 0205): `note` legato from `from` (its voice kept, its pitch
    // slid over `glide_frames`); a plain note_on when no voice can be taken.
    void legato_on(std::uint32_t track, std::uint8_t from, std::uint8_t note, float velocity,
                   std::uint32_t glide_frames, std::int64_t now) noexcept;
    const ProjectSnapshot* acquire_snapshot(Instrument& in) noexcept;
    const PitchSet* acquire_pitch_set(Instrument& in, std::size_t cache) noexcept;
    void retire_unused_snapshots(Instrument& in) noexcept;
    void post_voice_count(std::int64_t now) noexcept;
    void post_voice_positions() noexcept;
    void post(const Event& event) noexcept;
    void post_transport(std::int64_t now) noexcept;
    // Advances the clock over [pos, end) of the block, split at each grid
    // beat boundary, which is posted as a beat event at its frame.
    void advance_clock(std::uint32_t pos, std::uint32_t end) noexcept;
    void add_fx_beats(std::uint32_t frame, double beat, std::uint32_t past) noexcept; // issue #337
    // Issue #339: `scene` lands at block frame `pos`, the clock there.
    // `resumed`: again, with the transport, after STOP.
    void land_scene_tempo(const Scene& scene, bool resumed, std::uint32_t pos, std::int64_t now) noexcept;
    // What follows the grid inside a block reads the new tempo from `pos` on.
    void tempo_moved(std::uint32_t pos, bool inside_beat) noexcept;
    void hold_tempo_ramp(std::int64_t now) noexcept; // STOP
    void take_start_ramp() noexcept;
    // The tempo for a note on of the zone in `pool`.
    void take_note_tempo(VoicePool& pool, const SamplerZone& zone) const noexcept;

    // Clips (issue #32). Audio thread. A clip note sounding on a track.
    struct ClipVoice {
        std::int64_t end = 0;       // song tick of its note off
        std::int64_t loop_base = 0; // song tick of clip tick 0 in the loop it started in
        ClipTick start = 0;         // its note's start in the clip (found again after an edit)
        std::uint8_t pitch = 0;
        std::uint8_t velocity = 0;
    };
    // What a track plays. Never a Clip pointer: the id, looked up each block.
    struct ClipPlayer {
        ClipId clip = no_clip;
        bool started = false;       // playing (else idle: waits for the transport)
        std::uint64_t version = 0;  // the clip version the sounding notes were checked against
        std::int64_t origin = 0;    // song tick of the clip's tick 0 (0: phase from the transport's start)
        std::int64_t next_tick = 0; // song tick of the first note on not played yet
        std::int64_t step = -1;     // the last step posted (-1: none)
        std::uint32_t sounding_count = 0;
        std::array<ClipVoice, 128> sounding{}; // one per pitch at most
        // A launch (or stop: no_clip) waiting for its quantize point (issue #33).
        bool pending = false;
        bool pending_phase = false; // play_clip / the transport's start: join at the transport's phase
        LaunchQuantize pending_quantize = LaunchQuantize::bar;
        ClipId pending_clip = no_clip;
        double origin_beat = 0.0;   // grid beat of the clip's tick 0 (issue #35), set when it joins
        // Issue #424: the grid's beat less the song's (whole beats: the
        // transport starts on a grid bar line), set when it joins.
        double grid_offset = 0.0;
        // A repoint (issue #39) waiting for its clip to reach the snapshot.
        ClipId repoint_from = no_clip;
        ClipId repoint_to = no_clip;
        std::uint32_t repoint_count = 0; // commands folded into it (0: none waiting)
        std::uint32_t repoints_done = 0; // repoint commands resolved (published)
        // PRINT FX (issue #446): a print waiting for its clip's next loop start.
        ClipId print_from = no_clip;
        ClipId print_to = no_clip;
        std::uint32_t print_slots = 0;
        bool print_waiting = false;
        // Scene launch (issue #59).
        SceneId scene = no_scene; // the scene whose launch started `clip` (no_scene: a clip launch)
        bool follows = false;     // the pending launch is the pending scene launch's: due at its point
        SceneId pending_cell = no_scene; // the pending launch is a scene cell's (issue #75): `scene` once it starts
        // Issue #417: the song tick of the last next note BREATH was weighed for.
        std::int64_t breath_tick = std::numeric_limits<std::int64_t>::min();
        // Issue #416 (EARLY): the song tick of the next note weighed, and the
        // tick its notes start at (early_tick == early_on: at the note), and
        // whether they have.
        std::int64_t early_on = std::numeric_limits<std::int64_t>::min();
        std::int64_t early_tick = std::numeric_limits<std::int64_t>::min();
        bool early_fired = false;
    };
    // A track's current clip for other threads (issue #35): a seqlock the
    // audio thread writes (odd seq: being written).
    struct SharedTrackClip {
        std::atomic<std::uint32_t> seq{0};
        std::atomic<std::uint32_t> playing{no_clip};
        std::atomic<std::uint32_t> pending{no_clip};
        std::atomic<double> origin_beat{0.0};
        std::atomic<std::uint32_t> repoints{0}; // issue #39
        std::atomic<std::uint32_t> scene{no_scene};         // issue #59
        std::atomic<std::uint32_t> pending_scene{no_scene};
    };
    // Audio thread (and prepare()): publishes players_[track]'s current clip.
    void publish_track_clip(std::size_t track) noexcept;
    // Shared clips (issue #39). Audio thread: a repoint command, and a
    // waiting repoint tried again (applied once its clip is in the snapshot;
    // resolved at once if the track no longer holds `from`).
    void repoint_command(const RepointClipCommand& r, std::int64_t now) noexcept;
    void try_repoint(std::size_t track, bool force = false) noexcept;
    // PRINT FX (issue #446). Audio thread: the command; a waiting print
    // landing (`swap`: the clip becomes its print, the MIDI FX switch OFF)
    // or let go (an undo before it landed), counted as a repoint.
    void print_command(const PrintClipCommand& c, std::int64_t now) noexcept;
    void land_print(std::size_t track, bool swap, std::int64_t now) noexcept;
    // Plays every track's clip at block frame `pos` (after its commands);
    // returns the frame (<= end) of the next clip event, where the render
    // must split.
    [[nodiscard]] std::uint32_t play_clips(std::uint32_t pos, std::uint32_t end) noexcept;
    // Every sounding note of the player off at `now`; it idles.
    void stop_player(std::size_t track, ClipPlayer& p, ClipId clip, std::int64_t now) noexcept;
    // Launching (issue #33). Audio thread.
    // `follow`: a scene launch's (due at the pending scene's point).
    // `cell`: a scene cell's launch (issue #75), the scene the track is tagged with.
    void launch(std::size_t track, ClipId clip, LaunchQuantize quantize, bool phase, std::int64_t now,
                bool follow = false, SceneId cell = no_scene) noexcept;
    // The playing clip stops (transport stopped) and waits to start with it
    // again (with the scene it came from, if that is pending: issue #59).
    void park_player(std::size_t track, ClipPlayer& p, std::int64_t now) noexcept;
    // Scene launch (issue #59). Audio thread. The command; resolving it
    // (making every track a follower) once the scene is in the snapshot; the
    // transport stopping (the playing scene becomes pending again).
    void launch_scene_command(const LaunchSceneCommand& c, std::int64_t now) noexcept;
    void resolve_scene_launch(std::int64_t now) noexcept;
    void park_scene(std::int64_t now) noexcept;
    void post_scene(SceneId scene, SceneLaunchKind kind, LaunchQuantize quantize, std::int64_t now,
                    SceneLaunchSource source = SceneLaunchSource::hand) noexcept;
    void publish_scene_state() noexcept;
    // The playing scene's bars (issue #60, ADR 0170). Audio thread. A bar
    // line of the playing scene (not the one it started on, nor one a launch
    // lands on): counts it (scene_run_) and posts its position. The SONG
    // CHAIN counts its steps before it (chain_bar_line).
    void scene_bar_line(std::int64_t now) noexcept;
    void post_scene_position(const Scene& scene, std::uint32_t bars, std::int64_t now) noexcept;
    // Playing the SONG CHAIN (issue #145; engine_chain_play.cpp). Audio thread.
    void chain_command(const ChainCommand& c, std::int64_t now) noexcept;
    // DUPLICATE (issue #232; engine_duplicate.cpp). Audio thread: the copy
    // joins what the original plays (command.hpp: JoinTrackCommand).
    void join_track_command(const JoinTrackCommand& c, std::int64_t now) noexcept;
    void join_playing(std::size_t src, std::size_t dst, ClipId to, std::int64_t now) noexcept;
    // Launches step `index` of this block's chain (quantize bar or immediate).
    void chain_launch(std::size_t index, LaunchQuantize quantize, std::int64_t now) noexcept;
    // A launch on the next bar line (immediate while the transport stops).
    void chain_cue(std::size_t index, std::int64_t now, bool at_start = false) noexcept;
    // The chain's launch landed (play_clips): the step starts here.
    void chain_landed(bool at_bar, std::int64_t now) noexcept;
    // A grid bar line while the chain plays, before the scene's. True if the
    // chain ended there and stopped the transport.
    bool chain_bar_line(std::int64_t now) noexcept;
    // Where the chain goes from `index` (a step ended before it, or was
    // deleted from there): the step at `index`, step 1 with LOOP, else the
    // end. True if it ended (the transport stopped).
    bool chain_go(std::size_t index, std::int64_t now) noexcept;
    // After the last step: the transport STOPs here, as STOP does.
    void chain_end(std::int64_t now) noexcept;
    // A hand scene launch (or STOP ALL) while the chain plays.
    void chain_hand_launch(bool stop_all, std::int64_t now) noexcept;
    void stop_chain(std::int64_t now) noexcept;
    void publish_chain_position(const ChainPositionEvent& e) noexcept;
    // PLAY (a transport start command, or play_chain): true if it changed anything.
    bool start_transport(bool count_in) noexcept;
    // Control thread: the pitch caches are asked for the chain's clips' keys.
    void request_chain_keys();
    // An effective length, one pass (the playing step: its AUTO length as taken).
    [[nodiscard]] std::uint32_t chain_bars_of(const ChainStep& step) const noexcept;
    void post_chain_position(std::int64_t now) noexcept;
    void post_launch(std::size_t track, ClipId clip, ClipLaunchKind kind, LaunchQuantize quantize,
                     std::int64_t now) noexcept;
    void count_players() noexcept;
    void clip_note_off(std::size_t track, ClipPlayer& p, std::uint32_t index, std::int64_t now) noexcept;
    void post_clip_step(std::size_t track, const ClipPlayer& p, std::uint32_t step, std::uint32_t steps,
                        std::int64_t now) noexcept;

    // STOP (issue #14). A take's range, marked by the audio thread for the copier.
    using TakeMark = detail::TakeMark;
    struct TakeArm {
        bool armed = false;
        std::uint32_t beats_left = 0;
        std::uint8_t into = 0; // the sound of the last press
        std::uint32_t bars = 0; // KEEP N BARS (issue #98): the last press's N; 0: the track's take length
        // REC (issue #98): a take from rec_start, on the buffer it started on.
        bool recording = false;
        std::uint8_t rec_into = 0;
        std::int64_t rec_start = 0;
        const ListenBuffer* rec_buffer = nullptr; // compared, never dereferenced
        // Where the take limit last stopped a REC take: a press just after it
        // was meant to stop that take, and does nothing (take_rec_grace_seconds).
        std::int64_t rec_capped_at = INT64_MIN / 2;
    };
    // Audio thread.
    void stop_pressed(std::uint32_t track, std::uint8_t into, std::uint8_t bars, std::int64_t now) noexcept;
    void take_rec_pressed(std::uint32_t track, std::uint8_t into, std::int64_t now) noexcept;
    void end_take_rec(std::size_t track, std::int64_t end, bool capped) noexcept;
    void take_rec_cap(std::int64_t block_end) noexcept;
    [[nodiscard]] const ListenBuffer* listen_buffer_now(std::size_t track) const noexcept;
    void keep_take(std::size_t track, std::int64_t end, const GridState& grid, bool at_press) noexcept;
    void take_beat(const GridState& grid, std::int64_t at) noexcept;
    [[nodiscard]] std::int64_t bar_span(std::uint32_t bars, double frames_per_bar) const noexcept;
    [[nodiscard]] std::uint32_t take_bars_now(std::size_t track, double frames_per_bar,
                                              std::int64_t* span) const noexcept;
    // ● REC (issue #36). Audio thread: a track's phase.
    struct RecArm {
        RecPhase phase = RecPhase::idle;
        std::uint32_t beats_left = 0;
        std::uint32_t pass = 0;  // passes armed so far
        double start_beat = 0.0; // the pass's bar line
    };
    // For other threads: a seqlock the audio thread writes (odd seq: being
    // written). The last pass that ended is kept beside the current one, so
    // update_recording() never misses an end.
    struct SharedRec {
        std::atomic<std::uint32_t> seq{0};
        std::atomic<std::uint8_t> phase{0};
        std::atomic<std::uint32_t> pass{0};
        std::atomic<double> start_beat{0.0};
        std::atomic<std::uint32_t> ended_pass{0};
        std::atomic<double> ended_start{0.0};
        std::atomic<double> ended_stop{0.0};
        std::atomic<bool> ended_started{false};
    };
    struct RecShot {
        RecStatus status;
        std::uint32_t ended_pass = 0;
        double ended_start = 0.0;
        double ended_stop = 0.0;
        bool ended_started = false;
    };
    // Control thread: a pass being collected, per track.
    struct RecPass {
        bool active = false;
        std::uint32_t pass = 0; // the last pass taken up
        RecordOptions options;
        ClipId clip = no_clip;
        bool created = false;
        std::shared_ptr<const Clip> base; // the version before the pass
        std::shared_ptr<const Clip> copied_from; // `clip` is a copy of this shared clip (issue #39)
        double start_beat = 0.0;
        double origin_beat = 0.0;         // grid beat of the clip's tick 0
        // Notes placed for good (their note off was in), with their note on's
        // sample time: kept even once the played-notes buffer forgets them.
        std::vector<std::pair<std::int64_t, ClipNote>> fixed;
        std::vector<std::pair<std::int64_t, std::uint8_t>> fixed_keys; // (on time, pitch), sorted
        ClipContents published; // the last version this pass published (normalised)
        bool any_published = false;
        std::size_t cleared = 0;
    };
    struct RecControl {
        RecordOptions next;          // the press that armed
        ClipId next_clip = no_clip;  // the clip it records into
        bool next_created = false;
        std::shared_ptr<const Clip> next_copied_from; // next_clip is a copy of this shared clip (issue #39)
        RecPass pass;
        RecordResult last;
    };
    // Audio thread.
    void rec_pressed(std::uint32_t track, std::int64_t now) noexcept;
    void rec_beat(const GridState& grid, std::int64_t at) noexcept;
    void rec_end(std::size_t track, std::int64_t at, double stop_beat) noexcept; // the pass stops
    void rec_disarm(std::size_t track, std::int64_t at) noexcept;                // armed, cancelled
    void rec_transport_stopped(std::int64_t now) noexcept;
    void post_rec(EventType type, std::size_t track, std::int64_t at, bool stopping = false) noexcept;
    void publish_rec(std::size_t track) noexcept;
    void publish_rec_ended(std::size_t track, double stop_beat, bool started) noexcept;
    [[nodiscard]] RecShot read_rec(std::size_t track) const noexcept;
    // Control thread.
    void rec_begin(std::size_t track, RecControl& c, std::uint32_t pass, double start_beat);
    void rec_collect(std::size_t track, RecControl& c, double end_beat, bool final, bool started);
    // Shared clips (issue #39). Control thread.
    // The tracks using the clip (current_track_clip()).
    [[nodiscard]] std::vector<std::uint32_t> clip_tracks(ClipId clip) const;
    // Sends a repoint of the track from `from` to `to` (and records it as in
    // flight). False if the queue is full or an id is too large.
    bool repoint(std::size_t track, ClipId from, ClipId to);
    // Copy on edit: `contents` into a copy of `original` for `track`
    // (repointed if it holds the original); with `step`, one copy step.
    // no_clip if the repoint could not be sent (nothing changed).
    ClipId copy_for(std::size_t track, const std::shared_ptr<const Clip>& original, ClipContents contents,
                    bool step);
    // Goes back from `copy` to `original` on the track (if it holds the
    // copy) and drops the copy once unused. False if the repoint could not
    // be sent.
    bool back_to_original(std::size_t track, ClipId copy, ClipId original);
    void prune_repoints();
    // Scenes (issue #58). The scene slots pointing at the clip.
    [[nodiscard]] std::vector<SceneSlot> clip_scene_slots(ClipId clip) const;
    // Points slot `track` of `scene` from `from` to `to` (a new scene
    // version, no undo step). False if the slot doesn't hold `from`.
    bool repoint_slot(SceneId scene, std::size_t track, ClipId from, ClipId to);
    // Scene launch (issue #59): the track plays `clip` from `scene`'s launch, or
    // waits to (with repoints in flight).
    [[nodiscard]] bool plays_from_scene(std::size_t track, SceneId scene, ClipId clip) const;
    // Slots naming clips that no longer exist are emptied.
    [[nodiscard]] SceneContents scene_contents_for_store(SceneContents contents) const;

    // Copier side; with take_mutex_ held.
    struct PendingTake {
        TakeMark mark;
        std::shared_ptr<const ListenBuffer> buffer;
        SourceKind kind = SourceKind::none;
    };
    bool try_copy_locked(const PendingTake& take); // true when done (kept, nothing, or lost)
    void post_take_locked(const TakeInfo& info, std::uint32_t track);
    // Issue #456: a kept take copied, waiting for the caller to land it.
    struct LandingTake {
        TakeInfo info;
        std::uint32_t track = 0;
        SamplerSound sound;
    };
    // The take becomes its sound, and its event goes out.
    void land_take_locked(const TakeInfo& info, std::uint32_t track, SamplerSound kept);

    // Tracks; with tracks_mutex_ held.
    [[nodiscard]] std::shared_ptr<ListenBuffer> make_listen_buffer_locked(const TrackSource& source) const;
    void publish_tracks_locked();
    // Audio thread: monitored inputs into their tracks' buses (issue #41).
    void monitor(const ListenSet* set, const float* const* inputs, std::uint32_t in_channels,
                 std::uint32_t in_offset, std::uint32_t frames) noexcept;
    // Audio thread: every used bus through its channel into MAIN (left /
    // right, zeroed by the caller), the master gain (issue #41).
    void mix_tracks(float* left, float* right, float gain, std::uint32_t frames) noexcept;
    // Audio thread (issue #223): an analysis tap command; every live tap at
    // `point` written from the track buses (PRE, POST) or MAIN.
    void analysis_tap_command(const AnalysisTapCommand& c) noexcept;
    void write_analysis_taps(AnalysisPoint point, const float* main_left, const float* main_right,
                             std::uint32_t frames) noexcept;
    // Audio thread: MAIN through COMP ▸ LIMIT ▸ fader, CLIP, the meters (issue #51).
    void master(float* left, float* right, std::uint32_t frames) noexcept;
    // Audio thread (issue #52): the CUE output into cue_left_ / cue_right_
    // from the cued tracks there and MAIN after the limiter.
    void cue(const float* main_left, const float* main_right, std::uint32_t frames) noexcept;
    // Audio thread (issue #53): PANIC at `now` (the note offs), and HOLD's
    // request; the HOLD fade on the used track buses for one block, and
    // its steps at the block's end.
    void panic_now(bool hold, std::int64_t now) noexcept;
    void clear_track_now(std::size_t track, std::int64_t now) noexcept; // issue #92
    void hush_buses(std::uint32_t frames) noexcept;
    void hush_step(std::uint32_t frames) noexcept;
    // MIDI FX (issue #54): each track's chain drops its held notes and
    // pending events, and its effects their latch.
    void midi_fx_panic(std::int64_t now) noexcept;
    // Transport STOP and STOP ALL (ADR 0205): each chain lets go of what a
    // latch (GLIDE's HOLD) holds with no key down.
    void midi_fx_release_holds(std::int64_t now) noexcept;
    void post_meters() noexcept;
    // Audio thread: listen buffers, track levels.
    void listen(const ListenSet* set, const float* const* inputs, std::uint32_t in_channels,
                std::uint32_t in_offset, float* left, float* right, std::uint32_t frames) noexcept;

    // Shaping; with shape_mutex_ held. Per sound (issue #17) of a track.
    [[nodiscard]] static std::size_t index(SoundSlot sound) noexcept { return static_cast<std::size_t>(sound); }
    // The sound's source in the last zone published for the track (nullptr: none).
    [[nodiscard]] static const std::shared_ptr<const Sample>& given_source(const Instrument& in,
                                                                            SoundSlot sound) noexcept
    {
        return sound == SoundSlot::b ? in.given.zone.b.source : in.given.zone.source;
    }
    // The sound has a source in what was last published for the track.
    [[nodiscard]] static bool keyed_locked(const Instrument& in, SoundSlot sound) noexcept
    {
        return in.given_set && given_source(in, sound) != nullptr;
    }
    // The zone of `in` is now `zone` (publish(), and a kept take). Bumps the
    // set revision if what a set holds of the track changed (issue #136).
    void publish_zone_locked(Instrument& in, const SamplerZone& zone);
    // SETS (issue #136; engine_set.cpp): the track's set state as given (its
    // zone and roots by hand), bumping the revision when it moved from
    // `before`, and restoring it.
    [[nodiscard]] SetTrack track_set_locked(const Instrument& in) const;
    void note_track_change_locked(const Instrument& in, const SetTrack& before);
    void restore_track_locked(Instrument& in, const SetTrack& track);
    void update_sound_locked(Instrument& in, SoundSlot sound, const std::shared_ptr<const Sample>& old_source);
    void set_playing_locked(Instrument& in, SoundSlot sound, std::shared_ptr<const Sample> playing,
                            const ShapeReadout& shape);
    // Publishes in.given with each sound as it plays, once every sound with a
    // source plays a render of it; false if one waits for its render.
    bool publish_current_locked(Instrument& in);
    void shape_rendered(Instrument& in, SoundSlot sound, const SoundShaper::Job& job,
                        std::shared_ptr<const Sample> rendered);
    void stretch_rendered(Instrument& in, SoundSlot sound, const SoundStretcher::Job& job,
                          std::shared_ptr<const Sample> rendered);
    // KEEP PITCH (issue #188): a BARS sound with it takes the song's tempo
    // (the tempo asked for); true if one changed.
    bool follow_tempo_locked(SamplerZone& zone) const noexcept;
    // Issue #339 (engine_tempo.cpp). Control thread, without the lock: the
    // scenes' tempos and their clips' keys changed, perhaps.
    void plan_scene_tempos();
    // The copies the sound needs now; true if they changed.
    bool plan_tempo_copies_locked(Instrument& in, SoundSlot sound);
    // The ones ready, for a snapshot (nullptr: none).
    std::shared_ptr<const TempoCopies> tempo_copies_locked(Instrument& in, SoundSlot sound);

    // Key note; with shape_mutex_ held unless noted.
    struct Root {
        std::uint8_t note;
        double cents; // the sound's pitch above `note`
        RootOrigin origin;
    };
    [[nodiscard]] Root root_locked(const Instrument& in, SoundSlot sound) const noexcept;
    // Of the sound rendered `semitones` off its source.
    [[nodiscard]] Root root_at_locked(const Instrument& in, SoundSlot sound, double semitones) const noexcept;
    void reset_key_locked(Instrument& in, SoundSlot sound);
    bool set_root_locked(Instrument& in, SoundSlot sound, double pitch);
    void republish_root_locked(Instrument& in, SoundSlot sound);
    void post_key_locked(Instrument& in, SoundSlot sound) noexcept;
    // To the take sink, if it plays a kept take.
    void post_take_root_locked(Instrument& in, SoundSlot sound, const Root& root) noexcept;
    void take_up_reloaded_locked(Instrument& in, SoundSlot sound); // the sound's new source is reloaded_.source
    // Takes the lock.
    void key_analysed(Instrument& in, SoundSlot sound, const KeyAnalyzer::Job& job, const PitchDetection& result);

    AudioThreadGuard guard_;
    InternalClock internal_clock_;
    Clock* clock_;

    CommandQueue commands_;
    EventQueue events_;

    // Commands waiting for their sample, sorted latest-first, so the next
    // due one is at the back. Fixed capacity, allocated at construction.
    std::unique_ptr<Scheduled[]> schedule_;
    std::size_t schedule_capacity_;
    std::size_t schedule_count_ = 0;

    // Tracks (issue #13): the control side, under tracks_mutex_ (never the
    // audio thread), published to the audio thread as ListenSets.
    std::size_t track_count_;
    double listen_seconds_;
    SnapshotExchange<ListenSet> listen_exchange_;
    mutable Mutex tracks_mutex_;
    std::vector<TrackListen> tracks_;   // the latest state (what was last published)
    double listen_rate_ = 0.0;          // the prepared rate (0: not prepared, no buffers)
    std::uint32_t listen_block_ = 0;    // the prepared max block size
    // STOP (issue #14). Audio thread: arm state per track, the last bar
    // lines seen (engine sample time; a ring), the ListenSet of this block.
    double take_margin_seconds_;
    float take_silence_;
    bool take_copier_background_;
    std::vector<TakeArm> take_arms_;    // one per track, sized at construction
    std::uint32_t armed_count_ = 0;
    std::uint32_t take_recording_ = 0;  // tracks with a REC take running (issue #98)
    static constexpr std::size_t bar_history = take_lengths.back() + 1;
    std::array<std::int64_t, bar_history> bar_lines_{};
    std::uint64_t bar_line_count_ = 0;  // bar lines recorded since prepare()
    std::int64_t take_limit_frames_ = 0;
    const ListenSet* listen_now_ = nullptr;
    SpscQueue<TakeMark> take_marks_;    // audio -> copier
    std::atomic<std::int64_t> input_latency_{-1};
    // Copier side.
    mutable Mutex take_mutex_;
    std::vector<PendingTake> pending_takes_;
    std::vector<LandingTake> landing_takes_; // issue #456: copied, for the caller to land, oldest first
    std::atomic<bool> takes_by_caller_{false};
    std::vector<TakeInfo> last_takes_;  // one per track
    std::uint64_t next_take_id_ = 1;    // KeptTake::id
    TakeSink* take_sink_ = nullptr;     // written with take_mutex_ and shape_mutex_ held, read with either

    VoicePool pool_; // every track's voices (issue #29: one zone per track)
    VoicePool hear_pool_; // HEAR's voices (issue #327): one zone, the heard track's sound
    // One per track (issue #29), made at construction. Destroyed after the
    // worker pools (declared below) have stopped.
    std::vector<std::unique_ptr<Instrument>> instruments_;
    std::atomic<std::size_t> selected_track_{0};
    // Audio thread: the selected track as this block started (issue #118):
    // live notes, pressure and bend, SEL targets and SEL note tracks all
    // hear the same one within a block.
    std::size_t block_selected_ = 0;
    std::atomic<float> master_gain_{1.0f};
    // Audio thread: the track each live note (sent to the selected track)
    // went to, so its note off follows it (issue #29).
    std::array<std::uint8_t, 128> note_track_{};
    // MIDI always listening (issue #34): one ring per track, made at construction.
    std::vector<std::unique_ptr<PlayedNotesBuffer>> played_;
    std::uint32_t played_notes_bars_ = 8;
    void record_played(std::size_t track, std::uint8_t note, float velocity, bool on, std::int64_t now) noexcept;
    // MIDI FX (issue #54): one chain per track, made at construction, and
    // the sink each chain's output goes through to its track's instrument.
    struct TrackNoteSink final : MidiNoteSink {
        Engine* engine = nullptr;
        std::uint32_t track = 0;
        void midi_fx_out(const MidiNote& note, std::int64_t now) noexcept override;
        void midi_fx_step(std::size_t slot, const MidiFxStep& step, std::int64_t now) noexcept override; // issue #55
    };
    std::vector<std::unique_ptr<MidiFxChain>> midi_fx_;
    std::vector<TrackNoteSink> midi_sinks_;
    std::size_t midi_fx_running_ = 0; // audio thread: tracks whose chain runs an effect
    std::size_t midi_fx_following_ = 0; // ... and those where one follows a modulator (issue #303)
    // Audio thread. A note of the track (live or clip) into its chain.
    void track_note(std::uint32_t track, std::uint8_t note, float velocity, bool on, std::int64_t now) noexcept;
    // The chain's output into the instrument.
    void instrument_note(std::uint32_t track, const MidiNote& note, std::int64_t now) noexcept;
    // `now` as a frame of the block being rendered (issue #109).
    [[nodiscard]] std::uint32_t block_frame(std::int64_t now) const noexcept
    {
        return now > sample_time_ ? static_cast<std::uint32_t>(now - sample_time_) : 0u;
    }
    [[nodiscard]] MidiFxTime midi_fx_time(std::int64_t now) const noexcept;
    // Every running chain's events due at block frame `pos`; returns the
    // frame (<= end) of the next one. The chains with an effect that follows
    // a modulator (issue #303, ADR 0348: the ARP's rate MOD) come last, after
    // the sub-block at `pos` is evaluated, so a rise is heard on that
    // sub-block's first frame; their own notes reach the modulators from the
    // next sub-block on. While one has notes to play, the stretch ends at the
    // next sub-block at the latest.
    [[nodiscard]] std::uint32_t midi_fx_advance(std::uint32_t pos, std::uint32_t end) noexcept;
    std::uint64_t keys_not_cached_ = 0;
    std::uint32_t posted_voice_count_ = 0;
    double voice_position_hz_ = 0.0;
    std::int64_t voice_position_interval_ = 0; // frames between rounds (0: off)
    std::int64_t next_voice_positions_ = 0;    // engine sample time the next round falls due
    std::uint32_t posted_positions_ = 0;       // voices in the last round

    // Clips (issue #32).
    ClipStore clip_store_;
    ClipHistory clip_history_; // control thread (issue #37)
    // Scenes (issue #58).
    SceneStore scene_store_;
    SceneHistory scene_history_; // control thread
    struct DeletedScene {
        std::shared_ptr<const Scene> scene;
        std::size_t index = 0;
        SceneHistory::Steps steps;
        // Its chain steps (issue #144), with their places, first first.
        std::vector<std::pair<std::size_t, ChainStep>> chain_steps;
        // Its SCENE modulators' values (issue #258): modulator, value.
        std::vector<std::pair<std::uint8_t, float>> mod_values;
    };
    std::vector<DeletedScene> deleted_scenes_; // control thread, the newest last
    const SceneSet* scenes_now_ = nullptr;     // this block's (audio thread)
    // The SONG CHAIN (issue #144).
    ChainStore chain_store_;
    ChainHistory chain_history_; // control thread
    // Shared clips (issue #39), control thread: per track, the repoints sent
    // (numbered from 1) that the audio thread may not have resolved yet.
    struct RepointSent {
        std::uint32_t seq = 0;
        ClipId from = no_clip;
        ClipId to = no_clip;
    };
    struct RepointControl {
        std::uint32_t sent = 0;
        std::vector<RepointSent> in_flight; // oldest first
    };
    std::vector<RepointControl> repoint_controls_;
    std::vector<ClipId> dropping_; // copies an undo let go of, removed once unused
    std::vector<ClipPlayer> players_; // one per track, made at construction (audio thread)
    // SPEECH (issue #350; audio thread): what the last note that went into the
    // track's MIDI FX says. The notes they make of it say it too.
    struct TrackWords {
        SpeechNote words;
        // Live notes: counting since the clip started, PLAY, PANIC or another text.
        bool live = false;
        std::uint64_t live_text = 0;
        std::uint32_t live_syllable = 0;
        std::int64_t live_at = 0; // the last syllable's first note
        // ARP steps (issue #410): `words` came from a live note; a note went
        // in since the last step (the next step says its syllable); the last
        // step's number (MidiNote::step).
        bool from_live = false;
        bool fresh = false;
        std::uint32_t step = 0;
        // Issue #424: a clip's steps counted on (a chain whose steps can't be
        // counted ahead): the pass (song tick of its clip tick 0) and the
        // count in it.
        std::int64_t pass = std::numeric_limits<std::int64_t>::min();
        std::uint32_t pass_steps = 0;
    };
    std::vector<TrackWords> track_words_;
    // Live notes this close after a chord's first one sing with it.
    static constexpr double live_chord_seconds = 0.03;
    std::int64_t chord_frames_ = 1440;
    void live_words(std::size_t track, std::int64_t now) noexcept;
    void restart_live_words() noexcept;
    // An ARP's step `step` (MidiNote::step, nonzero) reaches the instrument.
    void step_words(std::size_t track, std::uint32_t step) noexcept;
    // Issue #424 (ADR 0449): the syllable of an ARP's step over the track's
    // clip, from the clip's position. False: no clip playing.
    bool clip_step_words(std::size_t track) noexcept;
    // Control side, with shape_mutex_: the zone just given takes the renders
    // its SPEECH sounds lack from those it replaces and the other tracks'.
    void share_speech_locked(Instrument& in, const std::shared_ptr<const SpeechSound> (&old)[2]);
    // True if the track holds what the set does (it may hold more renders).
    [[nodiscard]] bool holds_track_locked(const Instrument& in, const SetTrack& want) const;
    // The renders no text of the sound or of a clip asks for, out.
    void drop_unused_speech(std::vector<SetTrack>& tracks) const;
    std::unique_ptr<SharedTrackClip[]> track_clips_; // one per track (issue #35)
    const ClipSet* clips_now_ = nullptr; // this block's
    std::uint32_t players_with_clip_ = 0; // tracks with a clip playing or a launch pending (issue #33)
    std::atomic<std::uint8_t> launch_quantize_{static_cast<std::uint8_t>(LaunchQuantize::bar)};
    std::atomic<std::uint32_t> add_last_bars_{add_last_default_bars}; // issue #372
    // Scene launch (issue #59), audio thread: the one pending scene launch.
    struct ScenePending {
        bool active = false;   // a launch (or STOP ALL) waits
        bool resolved = false; // its tracks follow it (else: waiting for the scene to reach the snapshot)
        SceneId scene = no_scene; // no_scene: STOP ALL
        std::uint32_t generation = 0; // the store's, when sent (24 bits)
        LaunchQuantize quantize = LaunchQuantize::project; // asked for; resolved: the point's
        SceneLaunchSource source = SceneLaunchSource::hand; // the SONG CHAIN (#145) adds chain
        bool resumed = false; // the scene that played, again with the transport (issue #339)
    };
    ScenePending scene_pending_;
    SceneId scene_playing_ = no_scene; // audio thread
    // The playing scene's run (issue #60, ADR 0170), audio thread.
    struct SceneRun {
        std::uint32_t bar = 0; // bar lines counted since it started, within its length (0 again after its last bar)
        bool lead_in = false;  // started off a bar line: its first bar line isn't counted
        SceneLaunchSource source = SceneLaunchSource::hand; // the launch that started it
    };
    SceneRun scene_run_;
    // Playing the SONG CHAIN (issue #145), audio thread.
    const Chain* chain_now_ = nullptr; // this block's (acquired before scenes_now_)
    struct ChainRun {
        bool active = false;  // the chain plays
        bool held = false;    // a hand scene launch holds it
        ChainStepId step = no_chain_step; // the playing step (none: its first launch hasn't landed)
        std::size_t index = 0;            // its index at the last look
        std::uint32_t played = 0;         // bar lines counted in the step, across its passes
        bool lead_in = false;             // started off a bar line: its first bar line isn't counted
        SceneId auto_scene = no_scene;    // an AUTO step's scene, and its length when the step started
        std::uint32_t auto_bars = 0;
        // A launch of the chain's waits in scene_pending_ (cued: a jump or a
        // start, for the next bar line).
        bool launching = false;
        bool ending = false; // RESUME past the last step: the end on the next bar line
        ChainStepId launch_step = no_chain_step;
        std::size_t launch_index = 0;
    };
    ChainRun chain_;
    // For other threads: the last chain_position posted, under a seqlock.
    std::atomic<std::uint32_t> chain_seq_{0};
    std::atomic<std::uint64_t> chain_words_[2] = {};
    // For other threads: playing (low 32 bits), pending (high 32; stop_all_pending: STOP ALL).
    static constexpr std::uint32_t stop_all_pending = 0xFFFFFFFFu;
    std::atomic<std::uint64_t> scene_state_{0};

    // ● REC (issue #36).
    std::vector<RecArm> rec_arms_;              // audio thread, one per track
    std::unique_ptr<SharedRec[]> shared_recs_;  // one per track
    std::uint32_t rec_counting_ = 0;            // tracks armed or stopping (audio thread)
    std::uint32_t rec_active_ = 0;              // tracks not idle (audio thread)
    std::vector<RecControl> rec_controls_;      // control thread, one per track

    std::vector<float> mix_left_;  // one block of stereo mix (MAIN), sized in prepare()
    std::vector<float> mix_right_;

    // Track channels (issue #41). One per track, made at construction; the
    // buses (planar: track t's left at 2t, right at 2t + 1, max_block_size
    // frames each) sized in prepare().
    std::unique_ptr<TrackChannel[]> channels_;
    struct TrackVari { // issue #296
        std::atomic<float> set{1.0f};
        std::atomic<float> now{1.0f};
    };
    std::unique_ptr<TrackVari[]> varis_;
    std::vector<float> buses_;
    std::vector<float*> bus_chunk_;          // audio thread: lefts then rights, at the chunk's frame (VoicePool::render)
    std::vector<std::uint8_t> bus_used_;     // audio thread: the bus holds this block's sound (cleared at the next)
    double channel_smoothing_ms_ = 20.0;
    // TRACK FX (issue #42): one chain per track, made at construction; the
    // work buffers they share, sized in prepare().
    std::vector<std::unique_ptr<FxChain>> fx_;
    // Track compressors (issue #47): one per track, made at construction.
    std::unique_ptr<TrackCompressor[]> comps_;
    FxScratch fx_scratch_;
    // COMP's KEY from another track (issue #256, ADR 0300). The keyable
    // tracks' (T1..T16) audio after their TRACK FX chains, planar as the
    // buses, and a silent block: sized in prepare(), so turning a KEY on
    // allocates nothing. Audio thread: per keyable track the buffer its key
    // reads now (its own, or the silent block), the frames its buffer holds,
    // and per track the tracks its COMPs key from; the order the chains run
    // in (key tracks first); the tracks keyed from this block; the tracks
    // whose buffer holds the last block's key (a KEY cycle reads it).
    std::vector<float> key_buffers_;
    std::vector<float> key_silence_;
    std::vector<const float*> key_lefts_;
    std::vector<const float*> key_rights_;
    std::vector<std::uint32_t> key_filled_;
    std::vector<std::uint32_t> fx_key_sources_;
    std::vector<std::uint8_t> fx_order_;
    std::uint32_t key_wanted_ = 0;
    std::uint32_t key_written_ = 0;
    FxKeys fx_keys_;
    double fx_fade_ms_ = 20.0;
    double meter_hz_ = 30.0;
    std::int64_t meter_interval_ = 0;        // frames per meter window (0: no meters)
    std::int64_t meter_next_ = 0;            // engine sample time the next window ends
    // MASTER (issue #51): COMP ▸ boost ▸ LIMIT ▸ fader (its meter is MAIN's) ▸ CLIP.
    TrackCompressor master_comp_;
    MasterLimiter limiter_;
    TrackChannel master_fader_; // holds the master level; applies its cut (<= 0 dB)
    // The master level's boost (above 0 dB, ADR 0376): a ramped gain before
    // the LIMIT, over the fader's smoothing time.
    GainRamp master_boost_{1.0f, 1.0f, 0.0f, 0};
    std::uint32_t master_ramp_ = 1;
    std::atomic<bool> clip_{false};
    bool clip_post_ = false; // audio thread: latched in this meter window
    // CUE (issue #52).
    std::atomic<std::uint32_t> cue_first_{cue_output_none};
    std::atomic<bool> cue_live_{false};
    std::atomic<float> cue_mix_{0.3f};
    std::unique_ptr<std::atomic<bool>[]> cue_on_; // per track
    std::atomic<std::uint32_t> solo_count_{0};    // SOLO (issue #176): soloed tracks, kept by set_track_solo
    std::unique_ptr<CueRoute[]> cue_routes_;      // audio thread, per track
    TrackChannel cue_fader_;                      // the CUE level (pan and mute unused) and the CUE meter
    std::vector<float> cue_left_;                 // one block: the cued tracks' sum, then the CUE output
    std::vector<float> cue_right_;
    std::vector<float> cue_line_;                 // the delay that lines CUE up with MAIN: left then right
    std::uint32_t cue_line_frames_ = 0;           // per side
    std::uint32_t cue_line_w_ = 0;                // audio thread: write position
    std::uint32_t cue_line_latency_ = 0;          // audio thread: the delay last used
    float cue_mix_seen_ = 0.3f;                   // audio thread: the mix the last block ended at
    bool cue_now_ = false;                        // audio thread: the pair is live in this block
    bool cue_rose_ = false;                       // audio thread: ... and was not in the last (issue #73)
    // PANIC HOLD (issue #53), audio thread: the track buses' gain, 1 .. 0 .. 1.
    enum class Hush : std::uint8_t { none, out, silent, in };
    Hush hush_ = Hush::none;
    bool hold_asked_ = false;   // a HOLD came in this block
    GainRamp hush_gain_{1.0f, 1.0f, 0.0f, 0};
    std::uint32_t hush_frames_ = 480;
    std::uint32_t panic_release_frames_ = 2400; // panic_release_ms in frames (issue #74)
    std::atomic<bool> panic_holding_{false};
    bool cue_used_ = false;                       // audio thread: cue_left_ / cue_right_ hold this block's sum

    // CLICK (issue #78). Settings, any thread.
    std::atomic<bool> click_on_{false};
    std::atomic<float> click_level_db_{-6.0f};
    std::atomic<ClickRoute> click_route_{ClickRoute::cue};
    std::atomic<bool> click_on_cue_{false};
    std::atomic<std::uint32_t> count_in_bars_{0};
    std::atomic<std::uint32_t> count_in_left_{0};
    std::atomic<std::uint64_t> click_bars_{0}; // set_click_bars: from (high 32 bits), to (0: none)
    std::atomic<bool> export_{false};
    StemTap stem_tap_{}; // EXPORT stems (issue #158); set before rendering
    // SPECTRUM taps (issue #223). Control side: each slot's tap (id 0: free)
    // and its ring (allocated at the slot's first tap, then kept; the audio
    // side holds a plain pointer to it).
    struct AnalysisSlot {
        std::uint32_t id = 0;
        AnalysisPoint point = AnalysisPoint::main;
        std::uint8_t track = 0;
    };
    std::array<AnalysisSlot, analysis_tap_capacity> analysis_slots_{};
    std::array<std::unique_ptr<AnalysisRing>, analysis_tap_capacity> analysis_rings_{};
    std::uint32_t analysis_next_id_ = 1;
    // Audio side: the live taps (ring nullptr: none) and how many per point.
    struct LiveAnalysisTap {
        AnalysisRing* ring = nullptr;
        AnalysisPoint point = AnalysisPoint::main;
        std::uint8_t track = 0;
        std::uint32_t id = 0;
    };
    std::array<LiveAnalysisTap, analysis_tap_capacity> analysis_live_{};
    std::uint32_t analysis_pre_ = 0;
    std::uint32_t analysis_post_ = 0;
    std::uint32_t analysis_main_ = 0;
    bool bus_in_place_ = false; // this block: each channel applied in place on its bus (stems, POST taps)
    std::atomic<std::uint64_t> analysis_frames_written_{0};
    // The sounds, built in prepare().
    std::vector<float> click_beat_;
    std::vector<float> click_accent_;
    // Audio thread: one block of click (mono, at the beats' frames) and the
    // click sounding.
    std::vector<float> click_buf_;
    std::uint32_t click_fill_ = 0;     // frames of click_buf_ written in this block
    bool click_used_ = false;          // click_buf_ holds sound in this block
    const float* click_table_ = nullptr;
    std::uint32_t click_read_ = 0;     // into click_table_
    std::uint32_t click_left_ = 0;     // frames of it still to play (0: silent)
    float click_gain_ = 0.0f;
    // Audio thread: the count-in.
    enum class CountIn : std::uint8_t { none, waiting, counting };
    CountIn count_in_ = CountIn::none;
    std::uint32_t count_in_bars_now_ = 0; // taken at PLAY
    std::uint32_t count_in_beats_ = 0;    // clicks left while counting
    // Audio thread: the click into click_buf_ up to frame `to` of the block;
    // a new click at frame `at`.
    void click_render(std::uint32_t to) noexcept;
    void click_start(std::uint32_t at, bool accent) noexcept;
    // Audio thread: the grid beat boundary `g` at frame `at` of the block;
    // `playing`: the transport plays from it. The count-in's state, and
    // the click.
    void click_beat(const GridState& g, std::uint32_t at, bool playing) noexcept;
    // Control thread, from prepare().
    void prepare_click(double sample_rate);
    [[nodiscard]] bool click_to_cue() const noexcept
    {
        return cue_now_ && click_route_.load(std::memory_order_relaxed) == ClickRoute::cue;
    }

    // AUDITION (issue #105; engine_audition.cpp). The requests behind the
    // audition commands (control thread -> audio thread, paired by serial).
    using AuditionOp = detail::AuditionOp;
    using AuditionRequest = detail::AuditionRequest;
    static constexpr std::size_t audition_queue_capacity = 64;
    SpscQueue<AuditionRequest> audition_requests_{audition_queue_capacity};
    std::uint32_t audition_serial_ = 0; // control thread
    bool push_audition(const AuditionRequest& request) noexcept;
    // Audio thread: the voice playing and one fading out, each with the
    // snapshot its sound belongs to (held while it sounds); one block of
    // audition (stereo) and how far it is written.
    AuditionVoice audition_[2];
    const ProjectSnapshot* audition_owner_[2] = {nullptr, nullptr};
    std::vector<float> audition_left_;
    std::vector<float> audition_right_;
    std::uint32_t audition_fill_ = 0;
    bool audition_used_ = false; // audition_left_ / _right_ hold sound in this block
    std::atomic<bool> audition_playing_{false};
    std::atomic<bool> audition_on_cue_{false};
    void prepare_audition(double sample_rate);
    void audition_command(std::uint32_t serial, std::int64_t now) noexcept;
    void audition_apply(const AuditionRequest& request) noexcept;
    void audition_fade() noexcept; // the playing one fades out (stop, PANIC, a newer start)
    void audition_render(std::uint32_t to) noexcept;
    void audition_end_block() noexcept;
    [[nodiscard]] bool audition_uses(const ProjectSnapshot* snapshot) const noexcept
    {
        return (audition_[0].active() && audition_owner_[0] == snapshot) ||
               (audition_[1].active() && audition_owner_[1] == snapshot);
    }
    // HEAR (issue #327; engine_hear.cpp). Audio thread: the player (its
    // clip looked up by id each time, as a track's), its sounding notes in
    // its own ticks (tick 0: the clip's tick 0 where it started, counted on
    // without wrapping), one block of its output, and the status for
    // hear_status() (clip | track << 32 | state << 40 | on_cue << 48).
    struct HearNote {
        std::int64_t end = 0;       // HEAR tick of its note off
        std::int64_t loop_base = 0; // HEAR tick of clip tick 0 in the loop it started in
        ClipTick start = 0;         // its note's start in the clip (found again after an edit)
        std::uint8_t pitch = 0;
    };
    struct HearPlayer {
        ClipId clip = no_clip;
        std::uint32_t track = 0;
        HearState state = HearState::off;
        double origin_beat = 0.0;   // grid beat of HEAR tick 0
        std::int64_t next_tick = 0; // HEAR tick of the first note on not played yet
        std::uint64_t version = 0;  // the clip version the sounding notes were checked against
        std::uint32_t sounding_count = 0;
        std::array<HearNote, 128> sounding{}; // one per pitch at most
    };
    HearPlayer hear_;
    TrackChannel hear_channel_; // the heard track's Level and Pan (its mute and meter unused)
    std::vector<float> hear_left_;
    std::vector<float> hear_right_;
    std::uint32_t hear_frames_ = 0;  // this block's frames
    std::uint32_t hear_ramp_ = 1;    // the channels' smoothing, in frames
    bool hear_used_ = false;         // hear_left_ / _right_ hold this block's HEAR (rendered and mixed)
    bool hear_sounding_ = false;     // the pool may still sound (notes, releases, filter tails)
    std::uint32_t hear_zone_ = 0xFFFFFFFFu; // the track whose zone settings the pool follows (none yet)
    std::atomic<std::uint64_t> hear_status_{0};
    void prepare_hear(double sample_rate, std::uint32_t ramp_frames);
    void hear_command(const HearCommand& c, std::int64_t now) noexcept;
    void hear_begin_block(std::uint32_t frames) noexcept;
    // Plays HEAR's notes due at block frame `pos`; returns the frame (<= end)
    // of its next event, where the render must split.
    [[nodiscard]] std::uint32_t hear_play(std::uint32_t pos, std::uint32_t end) noexcept;
    void hear_render(std::uint32_t pos, std::uint32_t end, std::int64_t now) noexcept;
    void hear_end_block(std::uint32_t frames) noexcept;
    void hear_note_on(std::uint8_t pitch, float velocity, const SpeechNote& words, std::int64_t now) noexcept;
    void hear_notes_off(std::int64_t now) noexcept;
    // Stops it: its notes released within panic_release_ms from `now`.
    void hear_stop(std::int64_t now) noexcept;
    void hear_cut() noexcept; // at once (export)
    void hear_publish() noexcept;
    void hear_mix(float* left, float* right, std::uint32_t frames) const noexcept;

    // PREVIEW (issue #449; engine_preview.cpp). The audio handed over by
    // start_preview / stop_preview (control thread -> audio thread); the
    // player (slot 0) and one fading out (slot 1); the audio replaced in the
    // exchange, held until no slot reads it, then retired to the collector.
    static constexpr std::size_t preview_held_capacity = 4;
    SnapshotExchange<PreviewAudio> preview_exchange_{16};
    struct PreviewPlayer {
        const PreviewAudio* audio = nullptr;
        PreviewState state = PreviewState::off;
        std::int64_t position = 0;    // the next frame read
        std::uint32_t fade_left = 0;  // slot 1: frames of its fade left
    };
    PreviewPlayer preview_[2];
    std::array<const PreviewAudio*, preview_held_capacity> preview_held_{};
    std::size_t preview_held_count_ = 0;
    std::uint32_t preview_start_ = 0;      // slot 0: the frame of this block it started at
    std::uint32_t preview_fade_frames_ = 240;
    std::vector<float> preview_left_;
    std::vector<float> preview_right_;
    bool preview_used_ = false; // preview_left_ / _right_ hold sound in this block
    std::atomic<std::uint64_t> preview_status_{0}; // id | state << 32 | on_cue << 40
    std::atomic<std::int64_t> preview_position_{0};
    void prepare_preview(double sample_rate);
    void preview_begin_block() noexcept;
    // Slot 0 waits for its quantize point: the frame (<= end) to come back
    // at, or `end` once it started (preview_start_).
    [[nodiscard]] std::uint32_t preview_wait(std::uint32_t pos, std::uint32_t end) noexcept;
    void preview_render(std::uint32_t frames) noexcept;
    void preview_fade() noexcept; // slot 0 fades out (stop, PANIC)
    void preview_publish() noexcept;
    // MODULATION (issue #108; engine_mod.cpp). The control thread's bank and
    // the requests behind the modulation commands (paired by serial); the
    // audio thread's matrix. A request at or below mod_synced_serial_ was in
    // the bank prepare() copied to the matrix: skipped.
    // Room for a whole set's restore (issue #139: 16 modulators, a truncate
    // and 256 assignments) on top of what the controls send.
    static constexpr std::size_t mod_queue_capacity = 512;
    ModBank mod_bank_;
    SpscQueue<ModRequest> mod_requests_{mod_queue_capacity};
    std::uint32_t mod_serial_ = 0;        // control thread
    std::uint32_t mod_synced_serial_ = 0; // set by prepare()
    ModMatrix mod_;
    std::array<std::atomic<float>, modulator_count> mod_outputs_{};
    std::array<std::atomic<int>, modulator_count> mod_steps_{};
    // SCENE (issue #258, ADR 0303; engine_mod.cpp): the per-scene values
    // (control thread, each list by scene id), published whole to the audio
    // thread on each change; the current scene (audio thread) and its copy
    // for other threads.
    std::array<std::vector<ModSceneValue>, modulator_count> mod_scene_values_{};
    SnapshotExchange<ModSceneTable> mod_scene_exchange_;
    SceneId mod_scene_ = no_scene;
    std::atomic<SceneId> mod_scene_now_{no_scene};
    void publish_mod_scene_values();
    // Drops modulator m's values (published, the set's revision bumped);
    // false: it had none.
    bool clear_mod_scene_values(std::size_t m) noexcept;
    // Audio thread: the current scene from `now` (scene launches, STOP ALL,
    // the transport stopping, every clip stopped).
    void set_mod_scene(SceneId scene, std::int64_t now) noexcept;
    [[nodiscard]] ModResult push_mod(const ModRequest& request) noexcept;
    void prepare_modulation(double sample_rate, std::uint32_t max_block_size);
    void mod_command(std::uint32_t serial) noexcept;
    void mod_end_block(std::uint32_t frames) noexcept;
    // Readouts (issue #119, ADR 0147; engine_mod.cpp): published at the end of
    // a block, at most every mod_readout_interval_ms.
    ModReadoutBuffer mod_readout_;
    std::uint64_t mod_readout_serial_ = 0;
    std::uint32_t mod_readout_due_ = 0;      // frames until the next publish
    std::uint32_t mod_readout_interval_ = 0; // frames (prepare)
    struct ModTargetBase {
        float base = 0.0f;
        std::uint8_t kind = 0;
        bool active = false;
        bool known = false; // worked out in this publish
    };
    std::array<ModTargetBase, mod_assignment_capacity> mod_target_base_{}; // by the matrix's target slot
    // The base (0..1) of a resolved address as its processor reads it, and
    // the type in its slot; false when it is not a continuous parameter now.
    bool mod_base(const ModAddress& address, float& unit, std::uint8_t& kind) const noexcept;
    void mod_publish_readout(std::uint32_t frames) noexcept;
    // Sound targets (issue #114; engine_mod.cpp): each modulated track's
    // effective envelope, filter, balance and B offset per sub-block, worked
    // out once per track (not per voice) as the sub-blocks are evaluated,
    // and handed to its zone in the voice pool (VoicePool::set_modulation).
    struct SoundModTrack {
        float unit[sound_param_count]{}; // the zone's values in 0..1, this block
        AmpEnvelopeTimes envelope;       // the zone's own, this block
        FilterTargets filter;
        BalanceGains balance;
        int b_offset = 0;
        FmTargets fm; // issue #170
        PitchEnvTargets pitch_env; // issue #333
        float vari = 1.0f;         // issue #296: the track's, at this block
        double vari_octaves = 0.0; // and its log2
        std::uint32_t done = 0; // sub-blocks worked out in this block
        bool on = false;        // the pool has this track's frames
        const ProjectSnapshot* base_of = nullptr; // issue #119: the snapshot the values above are of
    };
    std::vector<SoundModTrack> sound_mod_;
    std::vector<ZoneModFrame> sound_mod_frames_; // track_count_ x sound_mod_stride_
    std::size_t sound_mod_stride_ = 0;
    bool sound_mod_any_ = false; // a track is on
    void sound_mod_begin_block() noexcept;
    // After each mod_.advance(): the newly evaluated sub-blocks to the pool.
    void sound_mod_update() noexcept;
    // TRACK FX and MIDI FX targets (issue #115, ADR 0143; engine_mod.cpp).
    // A track whose TRACK FX sums move in this block runs its chain once per
    // sub-block with that sub-block's sums (false: not modulated, or every
    // sum 0: the block goes as one; `alive` as FxChain::process). The
    // COMPs' keys (fx_keys_, issue #256) at each sub-block's frame.
    bool fx_process_modulated(std::size_t t, std::uint32_t frames, const EffectTime& time, bool& alive) noexcept;
    // Audio thread, before the TRACK FX (issue #256, ADR 0300): the tracks'
    // KEY graph (FxChain::key_sources) into fx_order_, key tracks before the
    // tracks they key (in a cycle, the lowest track on it first: it reads
    // the others' last block), and each key's buffer for the block.
    void plan_fx_order(std::uint32_t frames) noexcept;
    // Audio thread, right after track t's TRACK FX: its bus into its key
    // buffer (a silent bus: the silent block), if a COMP keys from it.
    void write_key(std::size_t t, std::uint32_t frames) noexcept;
    // At each stretch's first frame, before its notes, and at the block's
    // end: each MIDI FX chain gets the sums of the last sub-block evaluated
    // (the stretch's own, or the one before; at a block's start, the last of
    // the block before).
    void midi_fx_mod_update() noexcept;
    void midi_fx_mod_begin_block() noexcept;
    // Issue #304 (ADR 0348): before the chain's advance() at block frame
    // `pos`, the Velocity of track t's ARPs as it is at that frame.
    void arp_velocity_update(std::size_t t, std::uint32_t pos) noexcept;
    std::vector<std::int32_t> midi_mod_sub_; // per track: the sub-block its chain has, this block (-1: none)
    bool midi_mod_any_ = false;              // a chain is modulated
    // The track compressor and the master (issue #116, ADR 0144;
    // engine_mod.cpp). Each runs its processor once per 32-frame sub-block
    // with that sub-block's sums when one of its sums moves in this block
    // (false: not modulated, or every sum 0: the caller runs the block as
    // one, bit-identical).
    // A compressor (a track's, `first` = index.track_comp(t, 0); the
    // master's, index.master(master_comp_slot, 0)).
    bool comp_modulated(TrackCompressor& comp, std::size_t first, float* left, float* right, std::uint32_t frames,
                        bool has_input) noexcept;
    bool limiter_modulated(float* left, float* right, std::uint32_t frames) noexcept;
    bool master_fader_modulated(float* left, float* right, std::uint32_t frames) noexcept;
    bool master_boost_modulated(float* left, float* right, std::uint32_t frames) noexcept;
    // Audio thread: MAIN x the boost of master level `db` (its part above
    // 0 dB), ramped to it from where the boost is now.
    void apply_master_boost(float* left, float* right, std::uint32_t frames, float db) noexcept;
    // Audio thread, in mix_tracks: track t's channel under modulation,
    // sub-block by sub-block (false: not modulated, the block goes as one).
    bool mix_track_modulated(std::size_t t, float* left, float* right, std::uint32_t frames, bool to_cue) noexcept;
    // One stretch [offset, offset + n) of track t's channel and CUE route
    // (their begin_block done).
    void mix_track(std::size_t t, float* left, float* right, std::uint32_t offset, std::uint32_t n,
                   std::uint32_t frames) noexcept;
    [[nodiscard]] float* bus(std::size_t track, std::size_t side) noexcept
    {
        return buses_.data() + (track * 2 + side) * max_block_size_;
    }

    double sample_rate_ = 0.0;
    std::uint32_t max_block_size_ = 0;
    std::int64_t sample_time_ = 0;
    bool prepared_ = false;

    std::atomic<std::uint64_t> dropped_events_{0};
    std::atomic<std::uint64_t> schedule_overflows_{0};
    std::atomic<double> tempo_bpm_{120.0};
    std::atomic<std::uint32_t> beats_per_bar_{4};
    std::atomic<std::uint32_t> next_beats_per_bar_{4};
    std::atomic<std::int64_t> meter_beat_{0};
    // Issue #337 (audio thread): this block's beats for the TRACK FX, and the
    // grid beat the transport last started on.
    std::vector<BeatSegment> fx_beats_;
    std::size_t fx_beat_count_ = 0;
    double fx_play_beat_ = 0.0;
    void store_meter() noexcept; // audio thread: the three readouts above, from the clock's grid
    // SETS (issue #135): the set as asked for on the control thread, and its
    // revision (read from any thread).
    void note_set_command(const Command& command) noexcept;
    // `part`: the set_change_* bit of what changed (issue #451).
    void bump_set_revision(std::uint32_t part) noexcept
    {
        set_changes_.fetch_or(part, std::memory_order_acq_rel);
        set_revision_.fetch_add(1, std::memory_order_acq_rel);
    }
    // The mixer and FX (issue #137): their setters compare the part they
    // change before and after (what the controls set, read on the control
    // side: atomics, or the chains' status under their control lock) and
    // bump on a change. Out of range: defaults.
    template <typename T>
    void note_set_change(const T& before, const T& after, std::uint32_t part) noexcept
    {
        if (!(before == after)) {
            bump_set_revision(part);
        }
    }
    [[nodiscard]] static SetCompressor comp_set(const TrackCompressor& comp) noexcept;
    [[nodiscard]] SetFxChain fx_set(std::size_t track) const;
    [[nodiscard]] SetMidiFxChain midi_fx_set(std::size_t track) const;
    [[nodiscard]] SetChannel channel_set(std::size_t track) const;
    [[nodiscard]] SetMaster master_set() const noexcept;
    // A change to a track's chain (false: refused), bumping on a difference.
    template <typename Change>
    bool change_track_fx(std::size_t track, Change&& change);
    template <typename Change>
    bool change_track_midi_fx(std::size_t track, Change&& change);
    void restore_channel(std::size_t track, const SetChannel& want);
    // Clips and scenes (issue #138).
    void capture_clips_and_scenes(SetState& state) const;
    bool restore_clips_and_scenes(const SetState& state);
    // The SONG CHAIN (issue #144).
    void capture_chain(SetState& state) const;
    void restore_chain(const SetState& state);
    // The chain without the steps naming scenes the store doesn't hold.
    [[nodiscard]] ChainContents chain_contents_for_store(ChainContents contents) const;
    // An edit: `after` becomes the chain, one undo step (or folded into the
    // last), `index` the step the result names.
    ChainEditResult edit_chain(ChainContents after, std::size_t index, bool continues_gesture = false);
    // The modulators (issue #139): from the control thread's bank, and back
    // through the side queue.
    [[nodiscard]] SetModulators modulators_set() const;
    bool restore_modulators(const SetModulators& want);
    // The tempo asked for (control side; read by follow_tempo() on the
    // housekeeping thread too). followed_tempo_bpm_: the one KEEP PITCH
    // last followed (with shape_mutex_ held to change it).
    std::atomic<double> set_tempo_bpm_{120.0};
    std::atomic<std::uint32_t> set_beats_per_bar_{4}; // the meter asked for (ADR 0323), control side
    std::atomic<double> followed_tempo_bpm_{120.0};
    // Issue #339. The TEMPO of the last scene to land since a set_tempo was
    // taken (0: none), written by the audio thread; and how many set_tempo
    // commands were sent and taken, so one on its way wins.
    std::atomic<double> scene_tempo_bpm_{0.0};
    std::atomic<std::uint32_t> tempos_sent_{0};
    std::atomic<std::uint32_t> tempos_taken_{0};
    // Audio thread: the tempo a scene's ramp is going to (0: none runs), and
    // whether a set_tempo came after the last scene's.
    double scene_ramp_to_ = 0.0;
    bool tempo_by_hand_ = false;
    double start_ramp_bpm_ = 0.0; // set_start_ramp()
    double start_ramp_beats_ = 0.0;
    // KEEP PITCH ahead: limits; with shape_mutex_: the scenes' tempos and,
    // per track, their clips' keys. copy_plan_: + 1 when the copies change.
    std::size_t tempo_copies_max_ = 8;
    std::size_t tempo_copy_bytes_ = 0;
    StretchSettings stretch_settings_;
    std::vector<double> copy_tempos_;
    std::vector<std::bitset<128>> copy_keys_;
    std::atomic<std::uint64_t> copy_plan_{0};
    std::atomic<std::uint64_t> set_revision_{0};
    // Issue #451: the parts bumped since take_set_changes(), and the stores'
    // counts it last saw (control thread).
    std::atomic<std::uint32_t> set_changes_{0};
    std::uint64_t seen_clip_changes_ = 0;
    std::uint64_t seen_scene_changes_ = 0;
    std::uint64_t seen_chain_changes_ = 0;
    std::atomic<double> grid_beat_position_{0.0};
    std::atomic<double> transport_beat_position_{0.0};
    std::atomic<std::uint8_t> transport_mode_{transport_stopped};

    // Shaping (issue #11). Writer side of the snapshot exchanges: publish()
    // and the shapers' done callbacks, one at a time.
    mutable Mutex shape_mutex_;
    // Key note (issue #12).
    EventQueue key_events_;                        // key events; pushed with shape_mutex_ held
    ReloadedTake reloaded_{};                      // a take read back from disk, waiting to be published (issue #25)
    std::uint64_t reloaded_id_ = 0;
    std::atomic<bool> set_root_armed_{false};
    std::atomic<std::uint8_t> set_root_sound_{0};  // the sound SET ROOT sets (issue #17)
    std::atomic<int> pending_root_note_{-1};       // taken by SET ROOT, not applied yet
    std::atomic<std::uint8_t> pending_root_sound_{0};
    std::atomic<std::uint32_t> pending_root_track_{0}; // the track the note went to (issue #29)
    std::atomic<bool> root_by_caller_{false};          // issue #455: housekeeping leaves a taken note
    std::atomic<bool> closing_{false};
    std::array<bool, 128> swallowed_{};            // audio thread: SET ROOT notes whose note off is dropped

    // Background threads shared by every track (issue #29): the pitch caches
    // on one pool, the shapers and analysers on another. Stopped first.
    std::unique_ptr<WorkerPool> pitch_workers_;
    // Issue #196, #251: EngineConfig::keymap_cache_bytes, shared by every
    // cache (they hold it, so it outlives them).
    std::shared_ptr<KeymapBudget> keymap_budget_;
    std::unique_ptr<WorkerPool> sound_workers_;
    std::unique_ptr<WorkerPool> stretch_workers_; // issue #188
    // Destroyed before the instruments: its last collect() sees them alive.
    std::unique_ptr<HousekeepingThread> housekeeping_;
};

static_assert(std::atomic<double>::is_always_lock_free, "the audio thread stores the tempo");
static_assert(std::atomic<float>::is_always_lock_free, "the audio thread loads the master gain");
static_assert(std::atomic<std::size_t>::is_always_lock_free, "the audio thread loads the selected track");

} // namespace pun::engine
