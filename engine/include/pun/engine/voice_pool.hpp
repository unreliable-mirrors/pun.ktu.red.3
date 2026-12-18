// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The sampler's voice pool (ADR 0003, 0006; issue #4).
//
// A fixed number of voices and live shifters, allocated when the pool is
// constructed (the shifters configured in prepare()); playing notes never
// allocates.
//
// Keys (ADR 0024, 0027, issue #9). A note's shift is
//   shift = note - root + fine_tune_cents / 100 semitones,
// and note_on() picks where the note's sound comes from (KeySource):
// - root: shift 0 (the root key, no fine tune). The zone's sample read
//   through a resampler (resampler.hpp) at
//     rate = sample rate of the sample / engine sample rate
//   and shaped by an amp envelope (amp_envelope.hpp), exactly as issue #4
//   built it.
// - cached: the pitch cache (pitch_cache.hpp) has a copy of this sound
//   for the key: the copy plays through the same plain path as the root
//   (same rate, envelope, declick), from the note on, with no added delay.
// - live: no copy yet, and the zone may play un-cached keys (the selected
//   track): one of a small fixed pool of live shifters (pitch_shifter.hpp)
//   shifts the zone's sample as it plays. The pitch changes, the duration
//   does not; the sound starts shifter_latency() frames after the note on
//   and lasts as long as the root's. Shifters run in fixed chunks of
//   shifter_chunk frames counted from the note on, so the output does not
//   depend on how a render is split. A live note stays live to its end; the
//   next note on the key uses the copy once there is one.
// - stale: no copy of this sound, and no live shifter (the zone may not play
//   un-cached keys, or every live shifter is busy), but the cache still has
//   a copy of an older sound for the key (a sound change keeps the old
//   copies playable until replaced): that copy plays, like a cached one.
// - not_cached: none of the above: the note is not sounded (the engine
//   reports it, and the cache renders the key next).
//
// Direction (issue #16, ADR 0010). A zone set to reverse starts its notes at
// the sound's last frame and reads towards the first (the rate's sign flips,
// its size does not), for every source: the root and cached / stale copies
// are the same copies read backwards (no second cache: ADR 0042), a live
// shifter is fed the sample backwards. set_direction() turns every sounding
// voice around where it is: the voice reads on from its position in the new
// direction while the old direction's read fades out over turn_frames()
// (~5 ms, a smoothstep crossfade of two reads that start at the same frame, so
// level and slope are continuous); a change during a crossfade waits for it
// to end. A live voice turns its shifter's input at its next chunk
// (shifter_chunk) the same way; the turn is heard when that input comes out
// of the shifter (turn_lead() frames later, ~27 ms at 48 kHz), and its
// position follows.
//
// Loop (issue #22, loop.hpp, ADR 0046). Each voice reads the zone's loop
// resolved onto its sound's frames (the same frames for the root, cached
// copies and a live shifter's input, which all have the shaped sound's
// length and rate). FWD and REV loops wrap at the loop's points, with the
// X-Fade's seam crossfade (a function of the read position only); P-P turns
// at the points with the turnaround above, timed so the old direction's
// read fades out as it reaches the point. A live voice loops its shifter's
// input; the shifter's output is continuous, so the seam is heard
// turn_lead() frames later, and its position follows. A voice loops through
// its release; a looped voice ends only by its envelope.
// set_loop() moves the loop of every voice playing the zone's current sound
// (voices on an older sound keep theirs): each voice takes the new points
// when it is next rendered (a live one at its next chunk) outside a turn's
// crossfade and outside the seam's crossfade zone of the old and the new
// loop, so a crossfade's gains and reads never jump. A voice that the new
// points leave behind (past the end, heading forward; before the start,
// heading back) crossfades back into the loop over turn_frames(), like a
// turn that keeps its direction; in P-P it turns.
//
// Tape length (issue #23, TapeLength, ADR 0047). Each key (note) has its
// tape: it runs while the key is down (from the note on to the note off,
// engine frames) and rewinds while it is up. A note on takes the tape its key
// has left as the note's tape: the voice stops when it has played that many
// frames, whatever it is doing, with the stolen voice's ~1 ms fade ending
// exactly there. A key with no tape left does not sound. With the tape off a
// note has no limit and its key's tape is whole again.
// Per sound (issue #443, ADR 0466 item 9): each layer has its own tape, the
// zone's sound's (SamplerZone::tape for A, tape_b for B), so each key has a
// tape per layer, run, rewound and spent on its own: A's can run out (its
// layer stops, as above) while B plays on; the note ends when both layers
// have. A note on sounds unless every layer that would sound is out of tape.
// Each layer's RESUME path follows its own tape's time and mode.
//
// Tape mode RESUME (issue #26, ADR 0050, 0051). The key's tape is also its
// read position: tape time t (frames of tape used) maps to a position in
// each layer's sound through the path the key's voices took, kept per key
// and per layer (KeyPath) as a few segments, not frames: a segment starts
// at a note on, a direction turn, a jump back into the loop, a moved loop
// or a change between FWD / REV and P-P, and is followed analytically from
// there: straight, folded into a FWD / REV loop (its wraps), or bouncing
// between a P-P loop's turn points (its turns, by the voice's own rule). A
// strike at tape time t starts each layer at its path's position at t (in
// P-P, heading its way), drops the path past t and records on from there,
// with a ~1 ms linear fade-in when t > 0. A layer whose position at t is
// outside its sound (an unlooped one that ran out) does not sound. A live
// voice's path is its shifter's input, timed so the position at t is what a
// strike at t hears from shifter_latency() on (its fade-in starts there).
// Only the held voice records: a released or stolen one stops. RESTART and
// the tape off clear the key's path and render as ADR 0047 built.
//
// A/B dual sample (issue #17, ADR 0006, 0025, 0028, 0029). A voice is a pair
// of layers in one slot: layer A plays the zone's sound A at the key, layer
// B its sound B at the key + the zone's B offset, each from its own root,
// pitch cache (its own PitchSet), copy or live shifter, and loop. Each layer
// is decided (KeySource) and started like a single-sound voice; one of them
// may not sound (no sound, no copy, or B's note off the keyboard) while the
// other does. The pair shares everything per note: the key (note_off
// releases both), velocity, the envelope settings (one amp envelope per zone,
// issue #18; each layer runs its own copy of it, started, released and
// retimed at the same frames, so they differ only where a layer's own fade
// cuts in: its sound's end, a stolen pair), a direction turn (each layer to
// its own sound's, issue #442), the note-on order and the
// slot: stealing takes the whole pair (to one fade slot, both layers
// fading), a slot is free when both layers are, and active_voices() counts
// pairs. A layer whose sound ends first (a shorter sound, other S/E) frees
// itself; the pair ends with the last. Each layer is scaled by its share of
// the zone's A/B balance (balance_gains), set per block (set_balance) and
// glided to per frame (~5 ms one-pole, so a moved or modulated balance does
// not zipper); a note starts at the balance as it is. A zone with no B is
// exactly the single-sound voice (B's gain 0, A's exactly 1).
//
// Amp envelope (issue #18, ADR 0055, amp_envelope.hpp): the zone's ADSR,
// read every block (set_envelope); sounding notes follow a change from
// their next block (the sustain glides, a running stage keeps its phase).
// Turns, loop seams, the tape's end and steals keep their own fades,
// independent of the envelope.
//
// Filter (issue #24, ADR 0057, voice_filter.hpp): one filter per slot, on the
// sum of its A and B layers (after the balance), driven by the note's filter
// envelope (ADR 0174): one per slot, an AmpEnvelope at the zone's
// filter.envelope, started at the note on, released at the note off (PANIC:
// within its cap, as the layers), retimed as the amp envelope is; its level
// is scaled by the VEL scale the note took at its start. The note still ends
// with its layers' amp envelopes. While the slot's filter is not active the
// envelope is not run frame by frame: it counts the frames it is behind and
// catches up (AmpEnvelope::skip) when it is next needed (the filter wakes, a
// note off, a retime). The zone's settings are read
// every block (set_filter); sounding notes glide to them. A slot renders its
// layers into a scratch buffer in the filter's chunks (VoiceFilter::chunk
// frames, counted from the note on), filters them and adds them to the
// output. With the filter off (the default) a slot renders exactly as
// without one. A note whose layers are all mono is filtered once and the
// result sent to both channels. A stolen note's filter moves with it to its
// fade slot. When a note ends, its filter's own ringing fades out over ~1 ms
// (declick_frames()) instead of being cut; a note on takes a slot that is not
// ringing out if there is one.
//
// Sound modulation (issue #114, ADR 0135, 0142): a zone may be given its
// effective values for each 32-frame sub-block of the engine block
// (set_modulation, ZoneModFrame: the envelope's times, the filter's targets,
// the A/B balance, B's offset), worked out by the engine once per track, not
// per voice. A slot of a modulated zone renders sub-block by sub-block, with
// the zone's values set to that sub-block's first: the envelopes retime
// (A, D and R read live: a stage in progress keeps its phase and level and
// runs the rest at the new time, never cut to under 1 ms; the sustain
// glides), the filter reads them at each of its chunks and glides as it
// does, and the balance glides per frame. A note that starts in a modulated
// zone takes its sub-block's values at its first frame (its envelope and
// filter start again from silence there, its balance without a glide). B's
// offset is read at the note on, from the last sub-block worked out (the
// note's own one, or the one before when the note starts a sub-block). A
// zone that is not modulated renders exactly as before.
//
// Oscillator sounds (issue #168, ADR 0191, oscillator.hpp): a layer whose
// sound is an oscillator (SoundView::osc) plays KeySource::osc: no sample,
// cache or live shifter. It sounds at the layer's note (B: key + offset)
// plus its zone's OCT and cents (set_osc, or the sub-block's
// ZoneModFrame::osc_semitones), read at each render; from phase 0, or FREE
// (oscillator.hpp). It is mono. Its amp envelope, the slot's filter and
// filter envelope, the balance, the tape (RESTART: an oscillator has no
// RESUME path) and stealing are a sample layer's; direction and the loop
// don't apply. NOISE is seeded from the zone, layer, key and note-on time.
//
// FM (issue #170, ADR 0192, fm.hpp): one operator per slot, a sine at the
// zone's RATIO x the note's frequency (the key, plus A's OCT and cents when A
// is an oscillator), with feedback, scaled by AMOUNT x the slot's FM envelope
// (an AmpEnvelope at the zone's fm.envelope, started at the note on, released
// at the note off, retimed and moved with a steal as the filter envelope) x
// the VEL scale the note took at its start. AMOUNT and FEEDBACK glide to the
// zone's over ~5 ms. Both layers take the same operator output m (radians):
// an oscillator's phase moves by m (SINE exactly; SAW, SQUARE and TRIANGLE
// through their band-limited steps, the modulation heard with their 8-sample
// delay; NOISE ignores it); a root, cached or stale voice reads at its
// position + m x (one period of its note in frames of its sample) / 2 pi,
// folded into a FWD / REV loop it is inside of and held within the sound; a
// live voice reads its shifter's output (kept in a ring) at the frame heard
// + m x (one period in output frames) / 2 pi. While its slot has FM, a live
// voice's shifter runs ahead of what is heard by up to fm_lookahead frames
// (one extra chunk per chunk until then), and a read's offset is limited to
// what the ring holds either side (fm_lookahead ahead): very low live notes
// at a high AMOUNT are bounded there. Turns, loops and direction changes on
// a live voice then reach its input that much later. A slot whose AMOUNT
// (and its glide) is 0 does not run its operator: its envelope and phase
// count the frames they are behind and catch up when FM is next needed, and
// its layers render exactly as without FM. A slot with FM renders in pieces
// of fm_chunk frames (the operator's output for a piece first).
//
// Slices (issue #183, ADR 0209, SoundSlices in project_snapshot.hpp): a
// sample sound in SLICES plays slice key - slice_base_key on its key (B too:
// from the key, not key + offset), nothing on the others. A slice layer is a
// root voice (KeySource::root: its sample at its own rate, the root key and
// fine tune ignored; no pitch cache, no live shifter) whose read is held to
// the slice's frames of the shaped sound, [from, to) (the markers mapped as
// the loop's points are): forward from `from` to `to`, reverse from to - 1
// back to `from`, with the ~1 ms fade of a sound's end at the slice's end.
// The loop is off and the tape is ignored (no tape end, no RESUME path; a
// key out of tape still plays its slice layers). A ONE-SHOT layer ignores its
// key's note off (release_all still releases it). CHOKE: a note on that
// starts a slice of the sound first fades every playing slice layer of that
// sound in the zone over declick_frames() (the slot's other layer plays on).
// A legato (GLIDE) in a zone with a sound in SLICES plays a fresh note. Per
// frame, a slice layer costs what a root voice does.
//
// Keymaps (issue #196, ADR 0223, keymap.hpp): a note on a zone whose sound A
// or B is a KEYMAP looks up the zones of each keymap sound that hold the
// note (B's at the key + its offset) at its MIDI velocity
// (Keymap::cell), round robin picking one per group (a counter per zone,
// sound and group, reset_round_robin()), and each picked zone is a layer
// decided like a sample sound (root, cached from its zone's set in the
// sound's PitchSet, live, not_cached), at the zone's own root, read on the
// zone's trimmed sample with the zone's own loop (never moved by set_loop)
// and scaled by its gains (VoiceInfo::out_left / out_right; a panned layer
// makes its slot's filter stereo). The note takes one slot per layer index:
// slot i pairs A's i-th layer with B's i-th (a sample or oscillator sound is
// its sound's only layer), each slot a note of its own for stealing, the
// filter and FM (one filter and operator per slot), all released by the
// key's note_off. note_on returns A's aggregate: not_cached if any of A's
// zones wasn't sounded for want of a copy, else live if any plays live,
// else the first layer's source (last_b_source(): B's). The tape is off and
// RESUME records no path in such a zone; legato() refuses (a fresh note),
// unless every held layer of the note is VARISPEED or an oscillator.
//
// VARISPEED keymap zones (issue #261, ADR 0307): such a zone's layer is a
// root voice (KeySource::root) whatever the key: its zone's sample read
// through the zone's resampler (sinc or linear) at
//   rate = sample's rate / engine rate x 2^(shift / 12),
//   shift = key - root + fine tune / 100,
// with no pitch-cache copy and no live shifter (never not_cached). Its loop
// and X-Fade are in the sample's frames, so they scale with the rate; FM
// moves the read by periods of the sample's own pitch. GLIDE (legato) slides
// the rate, linear in semitones, set every varispeed_glide_step frames from
// the slide's start; the voice stays on its zone and sample (as tape would)
// even past the zone's key range.
//
// CHANNELS (issue #294, ADR 0337, SoundShape::channels): a sample layer
// takes its sound's CHANNELS at its note on (SoundView::channels). On a
// stereo sample anything but STEREO reads one signal and plays it on both
// sides, as a mono sample does: L the left channel, R the right, MONO
// (L + R) / 2. Every read follows it: the root and cached / stale copies
// (the same copies, stereo as rendered), a live shifter's feed (a mono
// shifter), GLIDE's move onto a shifter and a landing's plain read. A
// slot whose layers all read one signal filters in mono. Keymap zones and
// oscillators have no CHANNELS (STEREO).
//
// VARI (issue #296, ADR 0340, 0341): a zone's live, tape-style speed, x0.25
// to x4 (set_vari, or ZoneModFrame::vari_octaves while modulated). Every
// voice of the zone reads at its usual rate x VARI (unit_rate x vari), the
// notes already playing included: pitch and time move together. An
// oscillator's and the FM operator's frequencies are multiplied by it.
// Envelopes, fades and the tape's length are not affected. VARI is worked
// out per zone in steps of vari_step frames of engine time, as the mean of
// its target, in octaves, over the last 20 ms: a turned knob is a 20 ms
// ramp, linear in pitch, that lands exactly. A rate changes between frames,
// never the position, so nothing jumps. A live voice's shifter input takes
// it at its next chunk: it is heard turn_lead() frames later, and the heard
// position follows. RESUME's path gets a segment at VARI's rate at most
// every 1/64 of the tape while VARI moves. At x1 a voice renders bit for bit
// as without VARI.
//
// The pitch envelope (issue #333, ADR 0367, pitch_env.hpp): a note started
// with its zone's AMOUNT not 0 has its layers' VARI multiplied by the
// envelope's ratio, 2^(AMOUNT x 100^(-t / DECAY) / 12), t the time since the
// note on, so it reaches every way a voice plays as VARI does: the root, a
// cached or stale copy (KEEP PITCH's stretched copy too), a keymap zone
// (VARISPEED included), GLIDE, RESUME's path, an oscillator and the slot's FM
// operator. The ratio is held for each vari_step piece of engine time
// (taken at the piece's middle; the note's first piece from the note on),
// following the zone's AMOUNT and DECAY (modulated per sub-block). A live
// voice's shifter input takes it as it takes VARI (its first start_frames()
// at the note on's ratio). Once the offset is below pitch_env_floor x AMOUNT
// the envelope is over and the voice plays at VARI alone; with AMOUNT 0 at the
// note on it never starts, and the voice renders bit for bit as without it.
//
// SPEECH (issue #350, ADR 0374, speech_voice.hpp): a layer whose sound is
// SPEECH plays KeySource::speech: the render of the text its SpeechNote names
// (none yet: nothing sounds), by a SpeechReader, at its own speed whatever the
// note, mono. The note off goes to the reader first: it
// may say the syllable's last consonants before the voice ends. The amp and
// filter envelopes, the balance, FM and stealing are a sample layer's. No
// loop or S/E; the tape is ignored (as by a slice). DIRECTION (issue #408):
// REV, taken at the note on, reads the speech's reversed(); FWD and P-P read
// it forward. A carrier keeps its own way (a sample's the zone's, a saw none).
// MODE TUNE (issue #351): SpeechReader::next_tuned(); the pitch sung is
//   key + the zone's OCT and cents (set_osc) + the slide,  x VARI x the pitch
//   envelope,
// plus what CORRECT (set_speech) leaves of the voice's intonation. A legato is
// a fresh note with its own syllable that slides from the pitch of the one it
// follows (GLIDE); the slide waits at that pitch until the syllable is first
// voiced (issue #411: over an onset like "t" or "s" it would go unheard), in
// ROBOT too, its carrier with it. FM moves the grains' reads, one period of
// the note sung (and BLEND's plain read with them). BLEND (issue #422) brings
// in the speech as it is said, at the same place; VIBRATO's loudness wobble
// goes with the sung share.
// MODE ROBOT (issue #352, vocoder.hpp): the speech in a carrier. If the note's
// other layer sounds and isn't SPEECH, it is the carrier: rendered first, mono,
// with no amp envelope, velocity or balance of its own (the speech's layer has
// them; the balance is off, as with one sound), held until the speech's layer
// ends, and not heard itself. It plays as it would alone: its OCT and cents,
// loop, direction, tape, FM, VARI and the pitch envelope; once it has ended,
// only the hisses and BLEND are left. A keymap gives its first layer. Else the
// carrier is a saw at TUNE's pitch, CORRECT apart, its phase moved by FM. An
// oscillator and the saw slide with GLIDE, another carrier starts on its note.
//
// Voice stealing, when note_on finds no free voice:
//   1. if any voice is released (in its release ramp), the quietest of them
//      (envelope level x velocity; ties go to the oldest);
//   2. otherwise the oldest voice (the one started first).
// The stolen voice does not stop dead: its state moves to one of a few
// extra "fade slots", where it fades to silence over ~1 ms while the new
// note starts on time in its old voice. Fade slots do not count as active
// voices. If every fade slot is busy (more than `fade_slots` steals within
// a millisecond), the quietest fading voice is cut to make room.
//
// Per-frame processing is independent of how a render is split: voices
// advance position and envelope once per frame and are summed in slot
// order, so the same notes at the same sample times give bit-identical
// output for any block sizes.
//
// Each voice remembers the `owner` it was started with so the engine can
// keep what it reads alive until the voice is done: the ProjectSnapshot the
// zone came from (root and live keys), or the PitchSet the copy came from
// (cached and stale keys).
//
// A stolen live voice keeps its shifter while it fades; the shifter is free
// again when the fade ends.
//
// Zones (issue #29, ADR 0058): one pool for every track. Each track's
// instrument is a zone of the pool (an index, 0 .. zones - 1): everything
// above that is "the zone's" (direction, loops, balance, envelope, filter,
// each key's tape and RESUME path) is kept per zone, and every voice
// remembers the zone it was started in, so it follows only that zone's
// settings and note_off(zone, note) releases only that zone's voices. The
// voices themselves, the fade slots, the live shifters and voice stealing are
// shared: a note on any zone may steal the quietest released (else the
// oldest) voice of any zone, so CPU stays bounded by the voice count however
// many tracks play. A zone costs a few kB; its RESUME paths (1.8 MB) are
// allocated by reserve_zone() (zone 0's at construction), off the audio
// thread; a zone without them plays RESUME as RESTART. The calls without a
// zone act on zone 0 (single-zone use: tests, offline renders).
//
// Threads: construct / prepare / read diagnostics on the control thread
// while not rendering; reserve_zone() from any thread but the audio thread;
// everything else on the audio thread. Real-time safe.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/fm.hpp>
#include <pun/engine/pitch_env.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/speech_voice.hpp>
#include <pun/engine/speech_world.hpp>
#include <pun/engine/vocoder.hpp>
#include <pun/engine/voice_filter.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

struct PitchSet;

// A zone's effective sound values in one sub-block (issue #114).
struct ZoneModFrame {
    AmpEnvelopeTimes envelope;
    FilterTargets filter;
    BalanceGains balance;
    int b_offset = 0; // semitones, -24..+24
    // Issue #168: each sound's oscillator pitch offset (OCT x 12 + cents /
    // 100), A and B; ignored for a sample.
    double osc_semitones[2] = {0.0, 0.0};
    FmTargets fm; // issue #170
    double vari_octaves = 0.0; // issue #296: VARI's target, log2 (-2..+2)
    PitchEnvTargets pitch_env; // issue #333
    // Issue #423 (ADR 0434): the sums on a SPEECH sound's WORDS and
    // DIRECTION (0..1 space), applied to each sound's own setting at a note
    // on (speech_words_moved, speech_reverse_moved); 0: the setting.
    float speech_words = 0.0f;
    float speech_direction = 0.0f;
};

// Where a note's sound comes from (see the top of this file).
enum class KeySource : std::uint8_t {
    none,       // nothing to play: no sample, velocity 0 (a note off), or note > 127
    root,       // the zone's sample as is
    cached,     // the pitch cache's copy of this sound
    stale,      // the pitch cache's copy of an older sound
    live,       // a live shifter
    not_cached, // no copy and no live shifter: not sounded
    osc,        // issue #168: an oscillator (no sample, no cache)
    speech,     // issue #350: SPEECH (no cache)
};

[[nodiscard]] constexpr bool sounds(KeySource s) noexcept
{
    return s == KeySource::root || s == KeySource::cached || s == KeySource::stale || s == KeySource::live ||
           s == KeySource::osc || s == KeySource::speech;
}

// A read-only view of one voice slot, for tests and diagnostics.
struct VoiceInfo {
    AmpEnvelope::Stage stage = AmpEnvelope::Stage::idle; // idle: the slot is free
    std::uint8_t note = 0;
    float velocity = 0.0f;
    float envelope_level = 0.0f;
    std::int64_t start_time = 0;    // engine sample time of the note on
    std::int64_t frames_played = 0; // output frames rendered so far (tape length, ADR 0010)
    std::int64_t tape_left = -1;    // frames of tape left (issue #23); -1: no tape
    // Fractional frame in the sample read at the voice's next output frame.
    // A live voice: the frame being heard (outside [0, frames) before its
    // sound begins, shifter_latency() frames after the note on).
    double position = 0.0;
    double rate = 0.0; // frames of sample per output frame; < 0: reverse (a live voice: as heard)
    bool turning = false; // a turn's crossfade (a direction turn, a P-P turn, a jump back into the loop) is in progress
    LoopPoints loop;      // the loop the voice reads (frames of its sound); off: none
    KeySource source = KeySource::none;
    double shift_semitones = 0.0;
    const Sample* sample = nullptr; // what the voice reads: the zone's sample, or a copy
    const void* owner = nullptr;
    SoundSlot sound = SoundSlot::a; // the layer (issue #17): A, or B
    float mix = 1.0f;               // the layer's balance gain now (issue #17)
    double filter_cutoff_hz = 0.0;  // the slot's filter cutoff now, envelope included (issue #24); 0: not filtering
    float filter_envelope_level = 0.0f; // the slot's filter envelope now, 0-1, before VEL (ADR 0174)
    float fm_envelope_level = 0.0f;     // the slot's FM envelope now, 0-1, before VEL (ADR 0192)
    double fm_index = 0.0;              // the slot's FM index now: AMOUNT x its envelope x VEL scale
    std::uint8_t zone = 0;          // the zone (track) the note was started in (issue #29)
    // GLIDE (ADR 0205): semitones from the note's pitch the layer is at now
    // (0: on it), and frames of its slide left (0: none).
    double glide_semitones = 0.0;
    std::int64_t glide_left = 0;
    // A landing slide (issue #293, ADR 0334): the live layer will leave its
    // shifter for the plain playback of its note once the slide lands
    // (will_land), or is crossfading between the two now (landing).
    bool will_land = false;
    bool landing = false;
    // Slices (issue #183): the layer plays a slice, frames [slice_from,
    // slice_to) of its sample; ONE-SHOT.
    bool slice = false;
    bool one_shot = false;
    double slice_from = 0.0;
    double slice_to = 0.0;
    // Keymaps (issue #196): the zone of its sound's keymap the layer plays
    // (-1: not a keymap), and its gains (the zone's gain and pan; 1 / 1
    // otherwise).
    int keymap_zone = -1;
    float out_left = 1.0f;
    float out_right = 1.0f;
    // VARISPEED (issue #261): the layer reads its keymap zone's sample at the
    // pitch ratio (rate above includes it).
    bool varispeed = false;
    // CHANNELS (issue #294): what the layer reads of a stereo sample, taken
    // at its note on (a keymap zone's or an oscillator's: STEREO).
    SoundChannels channels = SoundChannels::stereo;
    // SPEECH (issue #350): the syllable said (-1: the whole text, or not
    // SPEECH), its vowel held now, and its end being said after the note off.
    int syllable = -1;
    bool vowel_held = false;
    bool speech_leaving = false;
    // Issue #423: the WORDS and DIRECTION the note took at its note on
    // (modulated or not): PHRASE LOOP, and REV.
    bool speech_loops = false;
    bool speech_reversed = false;
    // MODE WORLD (issue #420): the layer is sung by a WORLD voice.
    bool speech_world = false;
    // MODE ROBOT (issue #352): the layer is the other's carrier, not heard itself.
    bool carrier = false;
};

class VoicePool {
public:
    static constexpr std::size_t default_voices = 64;
    static constexpr std::size_t default_fade_slots = 8;
    // Live shifters (ADR 0027, issue #9): sized by the render benchmark's
    // gate alongside 64 cached voices (ADR 0030).
    static constexpr std::size_t default_live_shifters = 8;

    // Frames a live shifter is run for at a time (see the top of this file).
    static constexpr std::uint32_t shifter_chunk = 32;
    // VARISPEED keymap zones (issue #261): a slide (GLIDE) sets the read's
    // rate this often, in frames from the slide's start.
    static constexpr std::uint32_t varispeed_glide_step = 16;

    // Allocates every slot. `voices` >= 1 playable voices plus `fade_slots`
    // slots where stolen voices fade out (0 allowed: stolen voices are cut),
    // and `live_shifters` live shifters (0 allowed: un-cached keys never
    // play live). `shifter`: their settings, applied in prepare().
    // `zones` >= 1 (issue #29): one per track.
    explicit VoicePool(std::size_t voices = default_voices, std::size_t fade_slots = default_fade_slots,
                       std::size_t live_shifters = default_live_shifters, const PitchShifterSettings& shifter = {},
                       std::size_t zones = 1);
    ~VoicePool();

    VoicePool(const VoicePool&) = delete;
    VoicePool& operator=(const VoicePool&) = delete;

    [[nodiscard]] std::size_t zone_count() const noexcept { return zone_count_; }
    // Any thread but the audio thread, also while rendering: allocates the
    // zone's RESUME key paths if it has none yet (once; kept until the pool
    // goes). Zone 0's exist from construction.
    void reserve_zone(std::size_t zone);
    [[nodiscard]] bool zone_reserved(std::size_t zone) const noexcept
    {
        return zone < zone_count_ && zones_[zone].paths.load(std::memory_order_acquire) != nullptr;
    }

    // Control thread, not while rendering. Silences every voice. Configures
    // a mono and a stereo shifter per live shifter for `sample_rate`
    // (allocates; skipped when the rate has not changed).
    void prepare(double sample_rate);
    void reset() noexcept;

    // Audio thread. Starts `note` with `zone` at engine sample time `now`,
    // stealing a voice if none is free. `owner`: what the zone came from;
    // `pitches`: the pitch cache's published set (nullptr: none). Velocity
    // is clamped to 0-1; a velocity of 0 acts as note_off (MIDI
    // convention). Returns where the sound comes from; for none and
    // not_cached nothing plays and no voice is taken.
    KeySource note_on(const SamplerZone& zone, const void* owner, const PitchSet* pitches, std::uint8_t note,
                      float velocity, std::int64_t now) noexcept
    {
        return note_on(zone, owner, pitches, nullptr, note, velocity, now);
    }
    // A/B (issue #17): `pitches_b` is B's pitch cache's set. Returns A's
    // source; B's is last_b_source(). Nothing plays (and no voice is taken)
    // unless one of them sounds.
    KeySource note_on(const SamplerZone& zone, const void* owner, const PitchSet* pitches,
                      const PitchSet* pitches_b, std::uint8_t note, float velocity, std::int64_t now) noexcept
    {
        return note_on(0, zone, zone.may_play_uncached, owner, pitches, pitches_b, note, velocity, now);
    }
    // Zones (issue #29): the note in zone `z` (< zone_count(); others are
    // not sounded), which may play un-cached keys live only if
    // `may_play_uncached` (the selected track, ADR 0027).
    KeySource note_on(std::size_t z, const SamplerZone& zone, bool may_play_uncached, const void* owner,
                      const PitchSet* pitches, const PitchSet* pitches_b, std::uint8_t note, float velocity,
                      std::int64_t now) noexcept
    {
        return note_on(z, zone, may_play_uncached, owner, pitches, pitches_b, note, velocity, now, SpeechNote{});
    }
    // Issue #350: `words`: what the note says on a SPEECH sound (the others ignore it).
    KeySource note_on(std::size_t z, const SamplerZone& zone, bool may_play_uncached, const void* owner,
                      const PitchSet* pitches, const PitchSet* pitches_b, std::uint8_t note, float velocity,
                      std::int64_t now, const SpeechNote& words) noexcept;
    // Issue #415 (ADR 0433 decision 5): the next note on's length in frames,
    // from its note on to its note off, when it is known (a clip's note, no
    // MIDI FX running): a TUNE syllable then ends its closing consonants with
    // it (SpeechReader::end_with()). 0: not known (a live note). Set right
    // before the note on and back to 0 after it. Audio thread.
    void note_length(double frames) noexcept { note_frames_ = frames; }
    // Where the last note on's B came from (none: no B, or B's note is off
    // the keyboard), and the note B played (key + offset).
    [[nodiscard]] KeySource last_b_source() const noexcept { return last_b_source_; }
    [[nodiscard]] std::uint8_t last_b_note() const noexcept { return last_b_note_; }

    // Audio thread. Releases every held voice of zone `z` playing `note`, at
    // engine sample time `now` (the key's tape starts rewinding there).
    void note_off(std::uint8_t note, std::int64_t now) noexcept { note_off(0, note, now); }
    void note_off(std::size_t z, std::uint8_t note, std::int64_t now) noexcept;

    // BREATH (issue #417, ADR 0433 decision 7; speech_colour.hpp): a breath
    // before a phrase, on a zone whose sound (A or B) is SPEECH in TUNE with
    // BREATH above 0; its level the loudest such layer's.
    //   live      note_on draws one from the note on, at_note_seconds long,
    //             when no key of the zone was down for rest_seconds (none
    //             held: a held SPEECH voice saying its end counts as up)
    //             and no breath of the zone sounds, is due or ended within
    //             rest_seconds (one drawn ahead for this note).
    // Audio thread. Ahead of a note known in advance (a clip's, `words` its
    // words, at engine time `note_at`) after a rest of `rest_frames`: a
    // breath ending before_seconds before it, as long as the rest leaves
    // room for (at most longest_seconds, room_seconds of the rest kept
    // free); begun late if `now` is past its start, none if what is left is
    // shorter than shortest_seconds. Replaces one of the zone not finished.
    void breathe_before(std::size_t z, const SamplerZone& zone, const SpeechNote& words, float velocity,
                        std::int64_t note_at, double rest_frames, std::int64_t now) noexcept;
    // EARLY (issue #416, ADR 0433 decision 6): how many frames before a note
    // known in advance (a clip's, `words` its words) its voice should start,
    // so that the syllable's onset consonant comes before the note and its
    // first voiced point on it: EARLY x the onset (SpeechReader::
    // unvoiced_lead, as note_on would start it now: WORDS, DIRECTION, their
    // modulation in zone `z`), the onset
    // at most SpeechControls::max_early_seconds; the larger of A's and B's.
    // 0 unless every sound the zone plays is SPEECH in TUNE (another sound,
    // ROBOT or a keymap would be started early with it). Audio thread.
    [[nodiscard]] double speech_lead(std::size_t z, const SamplerZone& zone, const SpeechNote& words) const noexcept;
    // Audio thread: zone `z`'s breath not begun at `now` doesn't come.
    void cancel_breath(std::size_t z, std::int64_t now) noexcept
    {
        if (z < zone_count_) {
            zones_[z].breath.cancel_pending(now);
        }
    }

    // Audio thread (GLIDE, ADR 0205): `note` legato from `from` in zone `z`.
    // The newest held voice of `from` becomes `note`'s (note_off(note) ends
    // it), and every layer slides from the pitch it is at now to its pitch
    // for `note` (B: + the offset) over `glide_frames` frames, linear in
    // semitones (0: at once). The envelopes, the filter and FM envelopes,
    // the velocity and the read position go on as they are. An oscillator
    // slides exactly, frame by frame; a live voice through its shifter (a
    // new shift each shifter_chunk); a root or cached voice moves onto a
    // free live shifter, aligned with what it plays (no gap, the same
    // timing: it ends where the sample does; what it played crossfades into
    // the shifter over the shifter's first spectra, ADR 0243) and stays on
    // it while it slides. False
    // (nothing changed: play `note` fresh) when no held voice plays `from`,
    // a layer can't slide (a stale copy, a sound changed since the note
    // started, B's pitch off the keyboard) or too few live shifters are
    // free. The key's RESUME path stops at the glide; the tape keeps the
    // first key's. A zone with a keymap sound (issue #261): every held slot
    // of `from` slides, each VARISPEED layer by its rate (on its own zone and
    // sample, from that zone's root), set every varispeed_glide_step frames;
    // false if any of their layers is neither VARISPEED nor an oscillator.
    //
    // Landing (issue #293, ADR 0334): `pitches` / `pitches_b` are A's and
    // B's pitch-cache sets. A layer on a shifter whose slide lands (its
    // shift is at its note's and no new slide started) leaves the shifter
    // for what a key press of its note plays: the root, or the current
    // copy in `pitches` (picked at the legato). The shifter's last shift
    // is heard turn_lead() frames after the chunk that set it; from there
    // the layer crossfades over land_frames() (~10 ms, equal power) from
    // the shifter's output to that plain read at the position heard, then
    // frees its shifter and plays on plain (envelopes, filter, FM and
    // velocity unchanged). A legato during the crossfade turns it back to
    // the shifter. Not while a P-P turn is waiting to be heard (it lands
    // after it). With no copy (or a stale one) the layer stays on its
    // shifter: legato_uncached() names the key to render.
    bool legato(std::size_t z, const SamplerZone& zone, const void* owner, const PitchSet* pitches,
                const PitchSet* pitches_b, std::uint8_t from, std::uint8_t note, std::uint32_t glide_frames,
                std::int64_t now) noexcept;
    bool legato(std::size_t z, const SamplerZone& zone, const void* owner, std::uint8_t from, std::uint8_t note,
                std::uint32_t glide_frames, std::int64_t now) noexcept
    {
        return legato(z, zone, owner, nullptr, nullptr, from, note, glide_frames, now);
    }
    // After legato(): the note layer `layer` (0: A, 1: B) lands on with no
    // current copy in its cache (it stays on its shifter), or -1.
    [[nodiscard]] int legato_uncached(std::size_t layer) const noexcept { return legato_uncached_[layer & 1]; }
    // Frames of a landing's crossfade (~10 ms; ADR 0334).
    [[nodiscard]] std::uint32_t land_frames() const noexcept { return land_frames_; }

    // Audio thread (PANIC, issue #53): note_off for every held voice of
    // every zone, in one pass: each goes into its release; every key's tape
    // starts rewinding at `now`. Issue #74: every voice, held, releasing or
    // fading, ends within `max_release_frames` (AmpEnvelope::release_within;
    // a shorter release runs as it is).
    void release_all(std::int64_t now, std::uint32_t max_release_frames = UINT32_MAX) noexcept;
    // Audio thread (issue #92, a cleared track): release_all for zone `z`
    // only (< zone_count(); others: nothing).
    void release_zone(std::size_t z, std::int64_t now, std::uint32_t max_release_frames = UINT32_MAX) noexcept;
    // Audio thread (REMOVE B, issue #436, ADR 0458): zone `z`'s sound B was
    // taken away. Every sounding layer B of the zone fades out over
    // declick_frames() (the steal fade, as CHOKE's); its layers A play on.
    void fade_b(std::size_t z) noexcept;
    // Audio thread (PANIC HOLD, issue #53): every voice, fading or not, and
    // every filter tail stop at once, as after reset(), keeping the keys'
    // tapes. A hard cut: the engine calls it only while the tracks are
    // silenced.
    void cut_all() noexcept;

    // Frames of tape `note`'s key has in `layer` (its sound's tape, issue
    // #443) at engine sample time `now` with the tape settings of the zone's
    // last note on (issue #23); -1: the tape is off.
    [[nodiscard]] std::int64_t key_tape_left(std::uint8_t note, std::int64_t now,
                                             SoundSlot layer = SoundSlot::a) const noexcept
    {
        return key_tape_left(0, note, now, layer);
    }
    [[nodiscard]] std::int64_t key_tape_left(std::size_t z, std::uint8_t note, std::int64_t now,
                                             SoundSlot layer = SoundSlot::a) const noexcept;
    // RESUME (issue #26): where `note`'s key's path in `layer` is at engine
    // sample time `now` (the frame a strike then would start from, in frames
    // of that layer's sound); NaN: the key has no path.
    [[nodiscard]] double key_position(std::uint8_t note, std::int64_t now, SoundSlot layer = SoundSlot::a) const noexcept
    {
        return key_position(0, note, now, layer);
    }
    [[nodiscard]] double key_position(std::size_t z, std::uint8_t note, std::int64_t now, SoundSlot layer) const noexcept;
    // Notes stopped by their tape running out, since prepare().
    [[nodiscard]] std::uint64_t tape_ends() const noexcept { return tape_ends_; }

    // Audio thread (issue #196): every keymap's round-robin counters back to
    // the first zone of each group (the transport's start; prepare() too).
    void reset_round_robin() noexcept;

    // Audio thread. Sets the direction every sounding voice of the zone
    // turns to, where it is (see the top of this file), when it is next
    // rendered; a note on sets it to its zone's too. The engine calls it
    // once per block with the zone's directions. Each layer turns to its
    // own sound's (issue #442): A to zone.direction, B to zone.b_direction;
    // the forms with one direction set both.
    void set_direction(PlayDirection direction) noexcept { set_direction(0, direction); }
    void set_direction(std::size_t z, PlayDirection direction) noexcept { set_direction(z, direction, direction); }
    void set_direction(std::size_t z, PlayDirection a, PlayDirection b) noexcept;
    void set_direction(std::size_t z, const SamplerZone& zone) noexcept
    {
        set_direction(z, zone.direction, zone.b_direction);
    }

    // Audio thread. Sets the loop (zone.loop resolved onto zone.sample) that
    // the zone's voices playing zone.sample take when they are next rendered
    // (see the top of this file); a note on sets it to its zone's too. The
    // engine calls it once per block.
    // Sets both sounds' loops (A's and B's, each onto its own sound).
    void set_loop(const SamplerZone& zone) noexcept { set_loop(0, zone); }
    void set_loop(std::size_t z, const SamplerZone& zone) noexcept;
    // Audio thread (issue #339): the song's tempo at the next note on: a zone
    // with TempoCopies plays the one made for the nearest tempo.
    void set_song_tempo(double bpm) noexcept { song_tempo_ = bpm; }
    // The loop as last set, in frames of loop_sound() (A's, or B's).
    [[nodiscard]] const LoopPoints& loop(SoundSlot sound = SoundSlot::a) const noexcept { return loop(0, sound); }
    [[nodiscard]] const LoopPoints& loop(std::size_t z, SoundSlot sound) const noexcept
    {
        return zones_[z].loops[static_cast<std::size_t>(sound)];
    }
    [[nodiscard]] const Sample* loop_sound(SoundSlot sound = SoundSlot::a) const noexcept { return loop_sound(0, sound); }
    [[nodiscard]] const Sample* loop_sound(std::size_t z, SoundSlot sound) const noexcept
    {
        return zones_[z].loop_sounds[static_cast<std::size_t>(sound)];
    }

    // Audio thread (issue #17). Sets the A/B balance every voice of the zone
    // glides to (balance_gains(zone)); a note on sets it to its zone's too.
    // The engine calls it once per block.
    void set_balance(const SamplerZone& zone) noexcept { set_balance(0, balance_gains(zone)); }
    void set_balance(BalanceGains gains) noexcept { set_balance(0, gains); }
    void set_balance(std::size_t z, const SamplerZone& zone) noexcept { set_balance(z, balance_gains(zone)); }
    void set_balance(std::size_t z, BalanceGains gains) noexcept
    {
        Zone& zone = zones_[z];
        zone.base_mix[0] = gains.a;
        zone.base_mix[1] = gains.b;
        if (zone.mod == nullptr) {
            zone.mix_target[0] = gains.a;
            zone.mix_target[1] = gains.b;
        }
    }
    // The balance as last set (not modulated).
    [[nodiscard]] BalanceGains balance(std::size_t z = 0) const noexcept
    {
        return {zones_[z].base_mix[0], zones_[z].base_mix[1]};
    }

    // Audio thread (issue #18). Sets the amp envelope (zone.amp) every
    // sounding voice of the zone follows from its next render
    // (AmpEnvelope::retime: the sustain glides, a running stage keeps its
    // phase); a note on sets it to its zone's too. The engine calls it once
    // per block.
    void set_envelope(const SamplerZone& zone) noexcept { set_envelope(0, zone.amp); }
    void set_envelope(const AmpEnvelopeSettings& amp) noexcept { set_envelope(0, amp); }
    void set_envelope(std::size_t z, const SamplerZone& zone) noexcept { set_envelope(z, zone.amp); }
    void set_envelope(std::size_t z, const AmpEnvelopeSettings& amp) noexcept;
    [[nodiscard]] const AmpEnvelopeTimes& envelope(std::size_t z = 0) const noexcept { return zones_[z].envelope_times; }

    // Audio thread (issue #24). Sets the filter (zone.filter) every sounding
    // note of the zone glides to from its next chunk; a note on sets it to
    // its zone's too. The engine calls it once per block.
    void set_filter(const SamplerZone& zone) noexcept { set_filter(0, zone.filter); }
    void set_filter(const FilterSettings& filter) noexcept { set_filter(0, filter); }
    void set_filter(std::size_t z, const SamplerZone& zone) noexcept { set_filter(z, zone.filter); }
    void set_filter(std::size_t z, const FilterSettings& filter) noexcept;
    [[nodiscard]] const FilterTargets& filter(std::size_t z = 0) const noexcept { return zones_[z].filter_targets; }

    // Audio thread (issue #168). Sets the oscillator pitch offsets (OCT and
    // cents of A and B) the zone's oscillator voices play at from their next
    // render; a note on sets it to its zone's too. The engine calls it once
    // per block.
    void set_osc(const SamplerZone& zone) noexcept { set_osc(0, zone); }
    void set_osc(std::size_t z, const SamplerZone& zone) noexcept
    {
        Zone& zn = zones_[z];
        zn.base_osc[0] = osc_semitones(zone.osc);
        zn.base_osc[1] = osc_semitones(zone.b.osc);
        if (zn.mod == nullptr) {
            zn.osc_semitones[0] = zn.base_osc[0];
            zn.osc_semitones[1] = zn.base_osc[1];
        }
    }
    // Audio thread (issue #351, #352). Sets the speech_controls of A and B that
    // the zone's SPEECH voices follow at once; a note on sets it to its
    // zone's too. The engine calls it once per block.
    void set_speech(const SamplerZone& zone) noexcept { set_speech(0, zone); }
    void set_speech(std::size_t z, const SamplerZone& zone) noexcept;
    [[nodiscard]] double osc_offset(std::size_t z, SoundSlot sound) const noexcept
    {
        return zones_[z].osc_semitones[static_cast<std::size_t>(sound)];
    }

    // Audio thread (issue #170). Sets the FM (zone.fm) every sounding note
    // of the zone follows from its next render (AMOUNT and FEEDBACK glide
    // over ~5 ms, the envelope retimes as the amp's); a note on sets it to
    // its zone's too. The engine calls it once per block.
    void set_fm(const SamplerZone& zone) noexcept { set_fm(0, zone.fm); }
    void set_fm(std::size_t z, const SamplerZone& zone) noexcept { set_fm(z, zone.fm); }
    void set_fm(std::size_t z, const FmSettings& fm) noexcept;
    [[nodiscard]] const FmTargets& fm(std::size_t z = 0) const noexcept { return zones_[z].fm_targets; }
    // Frames a live voice's shifter runs ahead of what is heard while FM
    // reads its output (see the top of this file).
    static constexpr std::uint32_t fm_lookahead = 1024;

    // Audio thread (issue #296). Sets zone z's VARI, clamped to x0.25..x4 (NaN:
    // ignored); its voices follow over 20 ms. The first call after reset()
    // sets it at once. The engine calls it once per block.
    static constexpr double min_vari = 0.25;
    static constexpr double max_vari = 4.0;
    static constexpr std::uint32_t vari_step = 16; // frames
    void set_vari(double vari) noexcept { set_vari(0, vari); }
    void set_vari(std::size_t z, double vari) noexcept;
    // The zone's VARI as last rendered (smoothed, modulation included).
    [[nodiscard]] double vari(std::size_t z = 0) const noexcept { return zones_[z].vari.now; }

    // Audio thread (issue #333, ADR 0367). Sets the pitch envelope
    // (zone.pitch_env) of the zone's notes: a note takes it if AMOUNT is not 0
    // at its note on, and its envelope follows the zone's AMOUNT and DECAY
    // (modulation included) from its next piece. A note on sets it to its
    // zone's too. The engine calls it once per block.
    void set_pitch_env(const SamplerZone& zone) noexcept { set_pitch_env(0, zone.pitch_env); }
    void set_pitch_env(std::size_t z, const SamplerZone& zone) noexcept { set_pitch_env(z, zone.pitch_env); }
    void set_pitch_env(std::size_t z, const PitchEnvSettings& pitch_env) noexcept;
    [[nodiscard]] const PitchEnvTargets& pitch_env(std::size_t z = 0) const noexcept { return zones_[z].pitch_env; }

    // Audio thread (issue #114, see the top of this file): zone z's values
    // for this block, frames[k] for the sub-block of `sub_block` frames that
    // starts at engine sample time block_start + k * sub_block, k < count
    // (count >= 1; a render past them reads the last). The engine calls it
    // before each render with the sub-blocks worked out so far; the frames
    // must stay valid until the next call. `b_offset`: B's offset is
    // modulated (else a note on takes the zone's). nullptr: not modulated,
    // back to the zone's own values.
    void set_modulation(std::size_t z, const ZoneModFrame* frames, std::uint32_t count, std::int64_t block_start,
                        std::uint32_t sub_block, bool b_offset) noexcept;
    [[nodiscard]] bool modulated(std::size_t z) const noexcept { return zones_[z].mod != nullptr; }

    // Audio thread. Adds `frames` frames of every sounding voice into
    // left[0..frames) and right[0..frames); `start` is the engine sample
    // time of left[0]. Afterwards finished() lists when voices ended.
    void render(float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept;
    // Audio thread (issue #41): the same, but every slot adds into its
    // zone's buffers, lefts[z] / rights[z] (z < zone_count(); the track
    // buses). A filter ringing out after its note goes to the slot's last
    // zone. Each zone a slot wrote to (or rang out into) is marked in
    // touched() until clear_touched().
    void render(float* const* lefts, float* const* rights, std::uint32_t frames, std::int64_t start) noexcept;
    [[nodiscard]] bool touched(std::size_t z) const noexcept { return zone_touched_[z]; }
    void clear_touched() noexcept { std::fill_n(zone_touched_.get(), zone_count_, false); }

    // Engine sample times (ascending) at which playable voices became free
    // during the last render() call: the first frame they no longer sound.
    [[nodiscard]] std::span<const std::int64_t> finished() const noexcept
    {
        return {finished_.get(), finished_count_};
    }

    // Playable voices that are sounding (held or releasing). Voices fading
    // out in a fade slot after being stolen are not counted.
    [[nodiscard]] std::uint32_t active_voices() const noexcept { return active_; }

    // True if any slot, fading ones included, still plays a note started
    // with `owner`.
    [[nodiscard]] bool uses(const void* owner) const noexcept;

    [[nodiscard]] std::size_t voice_count() const noexcept { return voices_; }
    [[nodiscard]] std::size_t fade_slot_count() const noexcept { return slots_ - voices_; }
    // Slots [0, voice_count()) are the voices, then the fade slots.
    // A slot's layer A, or its layer B when A is not sounding (so stage is
    // idle only for a free slot).
    [[nodiscard]] VoiceInfo info(std::size_t slot) const noexcept;
    // One layer of a slot (issue #17).
    [[nodiscard]] VoiceInfo info(std::size_t slot, SoundSlot layer) const noexcept;

    // MODE WORLD (issue #420, ADR 0436): at most world_voices WORLD voices
    // sound at once in the pool (every zone's). A WORLD note past them takes
    // the place of the oldest: that one fades out over declick_frames() on a
    // WORLD voice of world_reserve kept for it, while the new note starts on
    // time. With the reserve busy too (more steals than that within the
    // fade), the new note sings as TUNE.
    static constexpr std::size_t world_voices = 32;
    static constexpr std::size_t world_reserve = 8;
    // WORLD voices sounding now (not those fading out for a newer note).
    [[nodiscard]] std::size_t world_sounding() const noexcept { return world_used_ - world_fading_; }
    // Since prepare(): WORLD voices that faded out for a newer note, and WORLD
    // notes sung as TUNE with no WORLD voice left.
    [[nodiscard]] std::uint64_t world_steals() const noexcept { return world_steals_; }
    [[nodiscard]] std::uint64_t world_fallbacks() const noexcept { return world_fallbacks_; }

    // Notes that stole a voice since prepare().
    [[nodiscard]] std::uint64_t steals() const noexcept { return steals_; }
    // Fading voices cut because every fade slot was busy, since prepare().
    [[nodiscard]] std::uint64_t fade_cuts() const noexcept { return fade_cuts_; }
    // Frames over which a stolen voice fades out, and over which a voice
    // fades as it reaches the end of its sample (~1 ms).
    [[nodiscard]] std::uint32_t declick_frames() const noexcept { return declick_frames_; }
    // Frames over which a direction turn crossfades (~5 ms).
    [[nodiscard]] std::uint32_t turn_frames() const noexcept { return turn_frames_; }

    [[nodiscard]] std::size_t live_shifter_count() const noexcept { return live_shifters_; }
    // Live shifters playing a note (fading stolen ones included).
    [[nodiscard]] std::size_t live_shifters_in_use() const noexcept { return live_shifters_ - free_count_; }

    // Frames from a live note's note on to its sound (0 with pre-roll),
    // the same for mono and stereo samples; valid after prepare().
    [[nodiscard]] std::uint32_t shifter_latency() const noexcept { return shifter_latency_; }
    // Frames from feeding a live shifter a frame of input to hearing it
    // (its start_frames() plus shifter_latency()): how much later a live
    // voice's turn is heard than it is fed (plus up to one shifter_chunk).
    [[nodiscard]] std::uint32_t turn_lead() const noexcept { return shifter_lead_; }
    // The first live shifter for `channels` (1 or 2), for its settings and
    // latencies; valid after prepare() (with 0 live shifters: a spare one,
    // configured but never played).
    [[nodiscard]] const PitchShifter& shifter(std::uint32_t channels) const noexcept
    {
        return channels == 2 ? shifter_states_[0].stereo : shifter_states_[0].mono;
    }
    [[nodiscard]] const PitchShifterSettings& shifter_settings() const noexcept { return shifter_settings_; }

    // The sinc resampler's table, for offline renders that want to share it
    // (resample()); immutable, lives as long as the pool.
    [[nodiscard]] const SincTable& sinc_table() const noexcept { return *sinc_table_; }

private:
    // A live shifter and its shifted output, kept in a ring (issue #170:
    // FM reads it around the frame being heard).
    struct ShifterState {
        static constexpr std::uint32_t ring = 4096; // frames; a power of two, a multiple of shifter_chunk
        static constexpr std::uint32_t ring_mask = ring - 1;
        static constexpr std::uint32_t mirror = 64; // the ring's first frames again after its end, so any 64 frames are contiguous
        PitchShifter mono;
        PitchShifter stereo;
        float out[2][ring + mirror] = {};
        std::int64_t made = 0; // the voice's output frames made so far (frames_played units); output frame n is at n & ring_mask
        // Turns, loop wraps and jumps fed to the shifter but not heard yet,
        // oldest first (a ring): at the voice's frames_played `at`, the heard
        // rate flips (a turn) or the heard position moves to `position`.
        // Issue #296: or the heard speed becomes `position` frames per
        // frame (`speed`: VARI moved the input's).
        struct Pending {
            std::int64_t at = 0;
            double position = 0.0;
            bool flip = false;
            bool speed = false;
        };
        static constexpr std::uint32_t max_turns = 256; // VARI moving: one a chunk, ~75 at once with FM
        Pending turn_at[max_turns] = {};
        std::uint32_t turn_head = 0;
        std::uint32_t turn_count = 0;
        std::uint32_t moves = 0; // pending entries that move the position (not flips or speeds)
        std::uint32_t speeds = 0; // pending entries that change the speed (issue #296)
        double fed_speed = 0.0;   // |feed_rate| of the last input fed
        std::int64_t first = 0;  // the first output frame made for this voice (GLIDE: a voice moved onto it)
        double applied = 0.0;    // the shift set on the shifter (GLIDE, ADR 0205)
    };

    // Tape mode RESUME (issue #26): a stretch of a key's path in one layer,
    // from tape time t0 (frames of tape used), where the read was at
    // `position` heading at `rate`, followed by `mode` until the next.
    enum class PathMode : std::uint8_t {
        straight, // no loop
        fold,     // a FWD / REV loop over [loop_start, loop_end): wraps
        bounce,   // a P-P loop: turns at its turn points
    };
    struct PathSegment {
        double t0 = 0.0;
        double position = 0.0;
        double rate = 0.0;
        double loop_start = 0.0;
        double loop_end = 0.0;
        std::uint32_t quiet = 0; // bounce: frames before a turn may come (a turn's crossfade)
        PathMode mode = PathMode::straight;
    };
    // A key's path in one layer: a ring of its latest segments, in t0 order
    // (a rewind past the oldest starts from it), for the sound it was
    // recorded on.
    struct KeyPath {
        static constexpr std::uint32_t capacity = 128;
        PathSegment segments[capacity];
        std::uint32_t head = 0;
        std::uint32_t count = 0;
        const Sample* sound = nullptr;
    };

    // MODE WORLD (issue #420): the pool's WORLD voices (voice_pool_world.cpp).
    struct WorldVoices;
    static constexpr std::uint8_t no_world = 255;
    struct Voice {
        AmpEnvelope envelope;
        const Sample* sample = nullptr;
        const void* owner = nullptr;
        double position = 0.0;
        double rate = 0.0; // sample frames per output frame
        double inv_abs_rate = 0.0;
        double feed_position = 0.0; // live: next sample frame to feed the shifter
        double feed_rate = 0.0;     // live: the feed's rate (rate is as heard)
        // A direction turn's crossfade: the old direction's read, fading out
        // over turn_left more frames (0: none). Plain voices: the output;
        // live voices: the shifter's input.
        double turn_position = 0.0;
        double turn_rate = 0.0;
        std::uint32_t turn_left = 0;
        bool turn_looped = false; // the old read is the looped signal (a direction turn in a FWD / REV loop)
        // The loop the voice reads (issue #22), and the zone sound it was
        // resolved for (nullptr: a stale copy, which keeps its loop).
        LoopPoints loop;
        const Sample* loop_sound = nullptr;
        double shift = 0.0;         // semitones
        float mix = 1.0f;           // the layer's balance gain now (issue #17), gliding to its zone's mix_target[layer]
        std::uint8_t layer = 0;     // 0: A, 1: B
        std::uint8_t zone = 0;      // the zone (track) it was started in (issue #29)
        ShifterState* shifter = nullptr; // live voices only
        KeySource source = KeySource::none;
        float velocity = 0.0f;
        std::uint8_t note = 0;
        ResamplerKind resampler = ResamplerKind::linear;
        LinearResampler linear; // per-voice resampler state (stateless for linear); the sinc
                                // resampler is stateless (the pool's sinc_)
        std::uint64_t serial = 0; // note-on order, for "oldest"
        std::int64_t start_time = 0;
        std::int64_t frames_played = 0;
        // Tape length (issue #23): the voice is silent from frames_played ==
        // tape_end (-1: no tape); its fade starts tape_fade frames earlier
        // (0: no fade to come, or it has begun).
        std::int64_t tape_end = -1;
        std::uint32_t tape_fade = 0;
        // Tape mode RESUME (issue #26): the key path this voice records into
        // (nullptr: none, or no longer: released, stolen), and the tape time
        // of its frames_played 0 (a live voice: of its feed's); its last
        // segment's mode. A resumed start fades in over fade_in_left frames
        // from frames_played == fade_in_from.
        KeyPath* path = nullptr;
        double path_offset = 0.0;
        PathMode path_mode = PathMode::straight;
        std::uint32_t fade_in_left = 0;
        std::int64_t fade_in_from = 0;
        bool fresh = false; // layer A: the slot's note was started and not rendered yet (issue #114)
        // An oscillator layer (issue #168, source osc): its wave, the note it
        // plays (its zone's offset is added at each render), its state.
        OscWave wave = OscWave::none;
        double osc_note = 60.0;
        double osc_step = 0.0; // the phase step now (frequency / sample rate)
        OscState osc;
        // FM (issue #170): what one radian of the slot's operator output moves
        // this layer by (an oscillator: cycles of phase; a sample: frames of
        // what it reads, one period of its note / 2 pi), and the modulation
        // last applied (an oscillator's phase offset, radians).
        double fm_scale = 0.0;
        float fm_last = 0.0f;
        // GLIDE (ADR 0205): the layer's pitch is glide_from semitones off its
        // note's at frames_played == glide_at, back to it linearly over
        // glide_len frames (0: no slide).
        double glide_from = 0.0;
        std::int64_t glide_at = 0;
        std::uint32_t glide_len = 0;
        // A root or cached voice waiting to move onto its live shifter (taken
        // already): what it will play there (GLIDE, see legato()).
        bool live_pending = false;
        const Sample* live_sample = nullptr;
        const void* live_owner = nullptr;
        double live_fm_scale = 0.0;
        // Slices (issue #183): a slice layer reads (read_lo, read_end) only
        // (a slice's first frame - 1 and its end); else (-1, its sample's
        // frames), as every voice does.
        bool slice = false;
        bool one_shot = false;
        double read_lo = -1.0;
        double read_end = 0.0;
        // Keymaps (issue #196): the gains on its output (the zone's gain and
        // pan; 1 / 1 for every other layer), and the keymap zone (-1: none).
        float out_l = 1.0f;
        float out_r = 1.0f;
        std::int16_t keymap_zone = -1;
        // VARISPEED (issue #261, ADR 0307): a keymap zone read at the pitch
        // ratio; base_rate is |rate| at its note (the glide's 0), and a
        // glide sets |rate| = base_rate x 2^(glide offset / 12) every
        // varispeed_glide_step frames.
        bool varispeed = false;
        double base_rate = 0.0;
        // VARI (issue #296): |rate| at x1, and the VARI its reads are at (a
        // live voice: its feed). RESUME: the VARI of the path's last segment,
        // and the frames_played from which it may get one for another.
        // The pitch envelope (issue #333, ADR 0367) is folded into `vari`:
        // the zone's VARI x the envelope's ratio (see render_voice).
        double unit_rate = 0.0;
        double vari = 1.0;
        double path_vari = 1.0;
        std::int64_t path_next = 0;
        // The pitch envelope (issue #333): on from a note on with AMOUNT not
        // 0, off for good once it has fallen below pitch_env_floor.
        bool pitch_env = false;
        // CHANNELS (issue #294, ADR 0337): what it reads of a stereo sample
        // (its root, a copy, a live shifter's feed, a landing's plain read);
        // anything but STEREO reads one signal for both sides (a mono read,
        // a mono shifter).
        SoundChannels channels = SoundChannels::stereo;
        // A landing slide (issue #293, ADR 0334): what the live layer plays
        // once its slide lands (land_*; land_source none: nothing ready), and
        // the read the crossfade is with (xf_*, taken from land_* as it
        // starts), xf frames into it (0 .. land_frames_). The crossfade
        // starts no earlier than land_min + shifter_lead_ (the chunks made
        // ahead at the legato keep their old shift).
        enum class Landing : std::uint8_t { none, waiting, fading_in, fading_out };
        Landing landing = Landing::none;
        KeySource land_source = KeySource::none;
        const Sample* land_sample = nullptr;
        const void* land_owner = nullptr;
        double land_fm_scale = 0.0;
        std::int64_t land_min = 0;
        KeySource xf_source = KeySource::none;
        const Sample* xf_sample = nullptr;
        const void* xf_owner = nullptr;
        double xf_fm_scale = 0.0;
        std::uint32_t xf = 0;
        SpeechReader speech; // issue #350 (source speech)
        bool tuned = false;  // issue #351: MODE TUNE, its grains in speech_grains_
        // Issue #415: at this many frames played, the closing consonants
        // (SpeechReader::close()); < 0: none due.
        std::int64_t close_at = -1;
        // MODE WORLD (issue #420): its WORLD voice in world_ (no_world: none).
        std::uint8_t world = no_world;
        // MODE ROBOT (issue #352), its Vocoder in vocoders_: the other layer is
        // its carrier (also once that has ended), and the balance doesn't apply.
        bool carried = false;
        bool unbalanced = false;
        bool carrier = false; // the other layer's
    };
    using Landing = Voice::Landing;
    // The layer's slide at its frames_played `played`, in semitones.
    [[nodiscard]] static double glide_offset(const Voice& v, std::int64_t played) noexcept
    {
        if (v.glide_len == 0) {
            return 0.0;
        }
        const double t = static_cast<double>(played - v.glide_at) / static_cast<double>(v.glide_len);
        return t >= 1.0 ? 0.0 : v.glide_from * (1.0 - std::max(t, 0.0));
    }
    // Starts v's slide of `semitones` (from its note's pitch) at its frame now.
    static void start_glide(Voice& v, double semitones, std::uint32_t frames) noexcept
    {
        const bool slides = frames > 0 && semitones != 0.0;
        v.glide_from = slides ? semitones : 0.0;
        v.glide_at = v.frames_played;
        v.glide_len = slides ? frames : 0u;
    }
    // GLIDE on SPEECH (issue #411): the slide just started waits `frames`
    // frames at its first pitch, for the new syllable's voice: a slide over
    // its onset consonants would be over before anything sung is heard.
    static void wait_for_voice(Voice& v, std::uint32_t frames) noexcept
    {
        if (v.glide_len > 0) {
            v.glide_at += frames;
        }
    }
    // A root or cached voice onto the live shifter it holds, at the shift
    // `semitones`, aligned with what it plays now (GLIDE).
    void to_live(Voice& v, const Sample* sample, const void* owner, double semitones) noexcept;
    // GLIDE: moves a pending voice onto its shifter at engine time `now` if
    // the window's allowance has room; true if it moved.
    bool try_to_live(Voice& v, std::int64_t now) noexcept;
    // Landing (issue #293, ADR 0334). legato(): where layer v (at `shift`
    // for `note`, of sound s) lands, and its landing's state.
    void aim_landing(Voice& v, const SoundView& s, const void* owner, const PitchSet* pitches, std::uint8_t note,
                     double shift) noexcept;
    // The voice's frames_played from which a waiting landing may crossfade.
    [[nodiscard]] std::int64_t land_from(const Voice& v) const noexcept;
    // A live voice with a landing: on its shifter up to the crossfade, the
    // crossfade, then plain (or back on the shifter for good).
    std::uint32_t render_landing(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // A live voice through its shifter; `xf`: in its landing's crossfade
    // (frames <= what is left of it).
    std::uint32_t render_live(Voice& v, float* left, float* right, std::uint32_t frames, bool xf) noexcept;
    // The crossfade done: v plays its plain read, its shifter freed.
    void land(Voice& v) noexcept;
    std::uint32_t land_frames_ = 480;
    double inv_land_ = 1.0 / 480.0;
    int legato_uncached_[2] = {-1, -1};
    // render() for `frames` frames from engine time `start`, into the buffers
    // from `offset` on, with VARI worked out for them.
    void render_span(float* const* lefts, float* const* rights, std::uint32_t offset, std::uint32_t frames,
                     std::int64_t start) noexcept;
    // Every voice's render for `frames` frames from engine time `start`, into
    // the buffers from `offset` on (render() in pieces while voices wait).
    void render_part(float* const* lefts, float* const* rights, std::uint32_t offset, std::uint32_t frames,
                     std::int64_t start) noexcept;
    // Moves onto a live shifter: at most live_moves of them per live_window
    // frames of engine time, the others wait for the next window (counted
    // from engine time 0, so it doesn't depend on how a render is split).
    // A move computes no spectra (issue #213), but feeds and reads a few
    // thousand frames.
    static constexpr std::uint32_t live_moves = 2;
    static constexpr std::int64_t live_window = 128;
    std::uint32_t live_pending_ = 0;
    std::int64_t live_window_at_ = -1;
    std::uint32_t live_moves_left_ = 0;

    // A key's tape (issue #23): `used` frames off the reel at engine time
    // `since`, running out while `down`, rewinding while up.
    struct KeyTape {
        double used = 0.0;
        std::int64_t since = 0;
        bool down = false;
    };
    // One sound's tape in a zone (issue #443): its keys' tapes and its
    // settings as of the zone's last note on.
    struct LayerTape {
        KeyTape keys[128] = {};
        double length = 0.0;           // frames; 0: the tape is off
        double rewind_per_frame = 0.0; // tape frames rewound per frame with the key up; 0: at once
        void clear() noexcept
        {
            for (KeyTape& k : keys) {
                k = KeyTape{};
            }
            length = 0.0;
            rewind_per_frame = 0.0;
        }
    };
    // A zone's VARI (issue #296), in octaves unless said. Piece p is the
    // engine frames [p, p + 1) x vari_step.
    struct Vari {
        static constexpr std::uint32_t max_window = 256;
        static constexpr std::uint32_t max_pieces = 513; // of one render span
        double setting = 1.0; // the last set_vari(), as given
        double base = 0.0;    // and its octaves
        bool fresh = true;    // no set_vari() since reset()
        double window[max_window] = {}; // the last vari_window_ targets (a ring)
        std::uint32_t next = 0;         // the oldest
        std::uint32_t steady = max_window; // pieces the target has been `target` for (saturates)
        double target = 0.0;
        double octaves = 0.0; // the mean of the window
        double now = 1.0;     // 2^octaves: the VARI of piece `piece`
        std::int64_t piece = INT64_MIN; // the last one worked out
        // The render's span: while `moving`, each piece's VARI, from `first`.
        bool moving = false;
        std::int64_t first = 0;
        std::uint32_t count = 0;
        double curve[max_pieces] = {};
    };
    std::uint32_t vari_window_ = 60; // pieces in 20 ms
    // Works out every zone's VARI from `start` for the frames it returns
    // (<= frames; fewer only for a longer span than the curve holds).
    std::uint32_t prepare_vari(std::int64_t start, std::uint32_t frames) noexcept;
    // True if the zone's VARI can't change before the next set_vari().
    [[nodiscard]] bool vari_settled(const Vari& s) const noexcept
    {
        return s.steady >= vari_window_ && s.target == s.base;
    }
    [[nodiscard]] static double vari_at(const Vari& s, std::int64_t time) noexcept;
    // Issue #333: the pitch envelope's ratio, with the zone's targets `t`, of
    // a note started at engine time `start`, in the piece (of vari_step
    // frames of engine time) holding engine time `time`, at the piece's
    // middle (its part from the note on); 0 once the envelope is over.
    [[nodiscard]] static double pitch_env_at(const PitchEnvTargets& t, std::int64_t start, std::int64_t time) noexcept;    // Sets the voice's reads (a live one: its feed) to unit_rate x vari.
    static void apply_vari(Voice& v, double vari) noexcept;
    // RESUME: VARI differs from the path's last segment's.
    [[nodiscard]] static bool path_behind(const Voice& v) noexcept { return v.path != nullptr && v.vari != v.path_vari; }
    // A heard move of v's live shifter: `rate` and `position` are the heard ones.
    static void hear_pending(Voice& v, const ShifterState::Pending& p, double& position, double& rate) noexcept;
    static constexpr std::int64_t no_key = std::numeric_limits<std::int64_t>::min(); // issue #417
    // A zone's state (issue #29): everything set per zone, and its keys.
    struct Zone {
        PlayDirection directions[2] = {PlayDirection::forward, PlayDirection::forward}; // the last set_direction(): A, B (issue #442)
        LoopPoints loops[2];                              // the last set_loop(), A and B, in frames of loop_sounds
        const Sample* loop_sounds[2] = {nullptr, nullptr};
        float mix_target[2] = {1.0f, 0.0f};               // the last set_balance(): A, B (issue #17)
        AmpEnvelopeSettings envelope_settings;            // the last set_envelope() (issue #18)
        AmpEnvelopeTimes envelope_times = AmpEnvelope::times(AmpEnvelopeSettings{}, 48000.0);
        FilterSettings filter_settings;                   // the last set_filter() (issue #24)
        FilterTargets filter_targets = VoiceFilter::targets(FilterSettings{}, 48000.0);
        // Sound modulation (issue #114): mix_target, envelope_times and
        // filter_targets above are what the voices read: the zone's own
        // values, or, while `mod` is set, the sub-block's being rendered.
        float base_mix[2] = {1.0f, 0.0f}; // the last set_balance()
        const ZoneModFrame* mod = nullptr;
        std::uint32_t mod_count = 0;
        std::uint32_t mod_sub_block = 32;
        std::int64_t mod_start = 0;
        bool mod_b_offset = false;
        // Issue #168: the oscillator pitch offsets the voices read (A, B),
        // and the last set_osc() (osc_semitones while not modulated).
        double osc_semitones[2] = {0.0, 0.0};
        double base_osc[2] = {0.0, 0.0};
        // Issue #351: the last set_speech()'s CORRECT, and what it takes off
        // the voice's intonation every SpeechGrains::control_frames frames.
        double correct_ms[2] = {0.0, 0.0};
        double correct[2] = {1.0, 1.0};
        SpeechControls speech[2]; // issue #352: the last set_speech(), in range: ROBOT's
        // Issue #413: the shift of the last TUNE note started (A, B), SCOOP's
        // start for the next; NaN: none yet.
        double last_sung[2] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
        // Issue #170: the FM the voices read (fm_settings' targets, or the
        // sub-block's while modulated), and the last set_fm().
        FmSettings fm_settings;
        FmTargets fm_targets = pun::engine::fm_targets(FmSettings{}, 48000.0);
        // Issue #333: the pitch envelope the voices read (pitch_env_settings'
        // targets, or the sub-block's while modulated), and the last set_pitch_env().
        PitchEnvSettings pitch_env_settings;
        PitchEnvTargets pitch_env;
        Vari vari; // issue #296
        // Issue #417: BREATH, and the last key down or up (no_key: none yet).
        SpeechBreath breath;
        std::int64_t last_key = no_key;
        // Issue #443: a tape per sound (layer 0: A, 1: B), each with its keys.
        LayerTape tapes[2];
        std::atomic<KeyPath*> paths{nullptr}; // RESUME (issue #26): 128 keys x 2 layers; owned
        // Keymaps (issue #196): each sound's round-robin counters, by the
        // keymap's dense group index, for the keymap they count for.
        std::uint32_t rr[2][Keymap::max_zones + 1] = {};
        const Keymap* rr_keymap[2] = {nullptr, nullptr};
    };
    [[nodiscard]] static double tape_used(const LayerTape& t, const KeyTape& k, std::int64_t now) noexcept;
    // Issue #333: at a layer's start at engine time `now` (v.vari the zone's
    // VARI), its pitch envelope on if the zone's AMOUNT is not 0, and v.vari
    // times its ratio.
    static void start_pitch_env(Voice& v, const Zone& z, std::int64_t now) noexcept;
    // Issue #114: zone z's modulated values at engine sample time `at` into
    // its mix_target, envelope_times and filter_targets; returns the frames
    // from `at` to the end of that sub-block, and of the sub-blocks after it
    // that change nothing the voice hears (issue #119: the same envelope and
    // balance, and the same filter when `filter_heard`: the filter is on or
    // still active), so that they render as one stretch.
    std::uint32_t apply_modulation(Zone& z, std::int64_t at, bool filter_heard) noexcept;
    // Renders slot s for `frames` frames with its zone's values as they are
    // (the envelopes retimed, the filter woken): false when it ended (at `ended`).
    bool render_slot(std::size_t s, const Zone& z, float* left, float* right, std::uint32_t frames,
                     bool& tape_counted, std::uint32_t& ended) noexcept;
    // render_slot's layers, through the filter if it is active (issue #170:
    // once per FM piece).
    bool render_body(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                     std::uint32_t& ended) noexcept;
    // A note just started in a modulated zone: its layers and filter start
    // again at the zone's values now (nothing has been rendered yet).
    void restart_fresh(std::size_t s, const Zone& z) noexcept;
    void reset_zone(Zone& z) noexcept;

    static constexpr std::uint32_t still_sounding = 0xFFFFFFFFu;

    // What render_plain did: `frames` frames rendered; `ended`: the voice
    // ended there (frames is its first silent frame). Otherwise fewer than
    // asked means a P-P turn is due.
    struct Rendered {
        std::uint32_t frames = 0;
        bool ended = false;
    };

    // Renders one voice with `Looped` == v.loop.on: Rendered.ended, or
    // fewer frames than asked when its loop went on or off. `Fm` (issue
    // #170): the read moves by the slot's FM (fm_mod_).
    template <Resampler R, bool Stereo, bool Looped, bool Fm>
    Rendered render_voice(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // A root, cached or stale voice: render_voice with its loop on or off.
    template <Resampler R, bool Stereo, bool Fm>
    std::uint32_t render_plain_voice(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // `Turning`: the frames are within a turn's crossfade (frames <= turn_left).
    template <Resampler R, bool Stereo, bool Turning, bool Looped, bool Fm>
    Rendered render_plain(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // `Xf` (issue #293): within a landing's crossfade, with the plain read.
    template <Resampler R, bool Stereo, bool Fm, bool Xf>
    std::uint32_t render_shifted(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // Makes the live voice's next shifter_chunk frames of output (at its
    // `made`), its input fed, turned and looped as of then.
    template <Resampler R, bool Stereo>
    void make_shifted(Voice& v, R& resampler, double& position, double& rate) noexcept;
    template <Resampler R, bool Stereo, bool Xf>
    std::uint32_t render_shifted_any(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    template <Resampler R, bool Stereo>
    std::uint32_t render_plain_any(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // Reads `frames` frames of the sample from v.feed_position into
    // feed_[0..1], zero outside the sample. `played`: the voice's
    // frames_played when the first of them is fed (its loop's wraps and P-P
    // turns are heard shifter_lead_ frames after they are fed).
    template <Resampler R, bool Stereo, bool Looped>
    void feed(Voice& v, R& resampler, std::uint32_t frames, std::int64_t played) noexcept;
    template <Resampler R, bool Stereo>
    void feed_any(Voice& v, R& resampler, std::uint32_t frames, std::int64_t played) noexcept;
    // One layer at its zone's VARI (issue #296), piece by piece while it moves.
    std::uint32_t render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // The same at the VARI it has.
    std::uint32_t render_source(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // A sample layer (any source but osc) through its resampler.
    std::uint32_t render_sample(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // VARISPEED (issue #261): a sliding layer in pieces of
    // varispeed_glide_step frames (counted from the slide's start, so the
    // output doesn't depend on how a render is split), each at the rate of
    // the slide at its first frame; then as before.
    std::uint32_t render_varispeed_glide(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // |rate| = base_rate x 2^(semitones / 12) x VARI, the voice's direction kept
    // (and a turn's old read's).
    static void set_varispeed_rate(Voice& v, double semitones) noexcept;
    // GLIDE on a zone with a keymap sound (issue #261): every held layer of
    // `from` slides if each is VARISPEED or an oscillator; else false.
    bool legato_keymap(std::size_t zi, const SamplerZone& zone, std::uint8_t from, std::uint8_t note,
                       std::uint32_t glide_frames) noexcept;
    // An oscillator layer (issue #168): the frame it ended at (its envelope), or still_sounding.
    std::uint32_t render_osc(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // `Glide` (ADR 0205): the pitch frame by frame, along the layer's slide.
    template <OscWave W, bool Fm, bool Glide>
    std::uint32_t render_osc_wave(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    template <OscWave W, bool Glide>
    std::uint32_t render_osc_any(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    template <bool Glide>
    std::uint32_t render_osc_waves(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // A SPEECH layer (issue #350): the frame it ended at, or still_sounding.
    std::uint32_t render_speech(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    std::uint32_t render_tuned(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    std::uint32_t render_robot(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // MODE WORLD (issue #420, voice_pool_world.cpp).
    std::uint32_t render_world(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;
    // A WORLD voice for a note starting now (no_world: none left), the oldest
    // sounding one fading out for it past world_voices; and one given back.
    [[nodiscard]] std::uint8_t take_world() noexcept;
    void free_world(Voice& v) noexcept;
    // The speech's reader of a layer: a WORLD voice's place, or its SpeechReader.
    [[nodiscard]] bool speech_leaving(const Voice& v) const noexcept;
    // The key up (SpeechReader::release(); a WORLD voice's place too).
    bool speech_release(Voice& v) noexcept;
    [[nodiscard]] const WorldReader* world_reader(const Voice& v) const noexcept;
    // render_pair with one layer the other's carrier (ROBOT, issue #352).
    bool render_carried(Voice& speech, Voice& carrier, float* left, float* right, std::uint32_t frames,
                        bool& tape_counted, std::uint32_t& ended) noexcept;
    // Ends a carrier whose speech has ended.
    void end_carrier(std::size_t slot) noexcept;
    // Where v's grains and its vocoder are.
    [[nodiscard]] std::size_t speech_index(const Voice& v) const noexcept
    {
        const Voice* first = v.layer == 0 ? slots_array_.get() : b_array_.get();
        return static_cast<std::size_t>(&v - first) * 2 + v.layer;
    }
    [[nodiscard]] SpeechGrains& grains_of(const Voice& v) const noexcept { return speech_grains_[speech_index(v)]; }
    [[nodiscard]] Vocoder& vocoder_of(const Voice& v) const noexcept { return vocoders_[speech_index(v)]; }
    // One layer for a block, with its tape and a resumed start's fade-in:
    // the frame it ended at, or still_sounding.
    std::uint32_t render_layer(Voice& v, float* left, float* right, std::uint32_t frames, bool& tape_counted) noexcept;
    // render_layer without the fade-in.
    std::uint32_t render_tape(Voice& v, float* left, float* right, std::uint32_t frames, bool& tape_counted) noexcept;
    // Both layers of slot s for `frames` frames (issue #17): true while one
    // still sounds; otherwise `ended` is the frame the last one ended at.
    bool render_pair(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                     std::uint32_t& ended) noexcept;
    // render_pair through the slot's filter (issue #24), in its chunks.
    bool render_filtered(std::size_t s, float* left, float* right, std::uint32_t frames, bool& tape_counted,
                         std::uint32_t& ended) noexcept;
    // Adds what is left of slot s's filter tail (its ringing after the note
    // ended) into the first rames frames.
    void render_tail(std::size_t s, float* left, float* right, std::uint32_t frames) noexcept;
    // A slot's filter envelope (ADR 0174, see the top of this file).
    struct FilterEnvelope {
        AmpEnvelope envelope;
        float velocity = 1.0f;     // the note's velocity, 0-1
        float scale = 1.0f;        // the sweep's VEL scale, 1 - VEL (1 - velocity), taken at the note's start
        std::uint64_t behind = 0;  // frames not run yet (the filter was not active)
    };
    // Slot s's filter envelope, caught up.
    AmpEnvelope& filter_envelope(std::size_t s) noexcept
    {
        FilterEnvelope& f = filter_envs_[s];
        if (f.behind > 0) {
            f.envelope.skip(f.behind);
            f.behind = 0;
        }
        return f.envelope;
    }
    // Starts slot s's filter envelope at the zone's filter targets.
    void start_filter_envelope(std::size_t s, const FilterTargets& t, float velocity) noexcept
    {
        FilterEnvelope& f = filter_envs_[s];
        f.envelope.start(t.envelope);
        f.velocity = velocity;
        f.scale = filter_velocity_scale(t.env_velocity, velocity);
        f.behind = 0;
    }
    // Slot s's filter envelope level now (caught up on a copy), before the VEL scale.
    [[nodiscard]] float filter_envelope_now(std::size_t s) const noexcept
    {
        AmpEnvelope e = filter_envs_[s].envelope;
        e.skip(filter_envs_[s].behind);
        return e.level();
    }
    // Issue #440 (ADR 0462): the pitch slot s's filter follows in KEY, log2
    // Hz: its first sounding layer's key, slide (GLIDE) and VARI (with the
    // pitch envelope and whatever bends VARI); 0 when `t` is in HZ (unused).
    [[nodiscard]] double filter_note(std::size_t s, const FilterTargets& t) const noexcept
    {
        if (!t.key) {
            return 0.0;
        }
        const Voice& a = slots_array_[s];
        const Voice& v = a.envelope.idle() && !b_array_[s].envelope.idle() ? b_array_[s] : a;
        const double vari = v.vari > 0.0 ? std::log2(v.vari) : 0.0;
        return VoiceFilter::note_pitch(static_cast<double>(v.note) + glide_offset(v, v.frames_played)) + vari;
    }
    // The level the slot's filter follows: its filter envelope's x the VEL scale.
    [[nodiscard]] float filter_level(std::size_t s) noexcept
    {
        return filter_envelope(s).level() * filter_envs_[s].scale;
    }

    // A slot's FM operator and envelope (issue #170, ADR 0192, see the top
    // of this file).
    struct FmVoice {
        AmpEnvelope envelope;
        float velocity = 1.0f;    // the note's velocity, 0-1
        float scale = 1.0f;       // the VEL scale, 1 - VEL (1 - velocity), taken at the note's start
        std::uint64_t behind = 0; // frames the envelope and the operator are behind (FM was off)
        double phase = 0.0;       // the operator's, 0..1
        double y1 = 0.0;          // its last three outputs (FEEDBACK reads the 2nd and 3rd)
        double y2 = 0.0;
        double y3 = 0.0;
        double amount = 0.0;   // the index now, gliding to the zone's AMOUNT
        double feedback = 0.0; // the feedback index now, gliding to the zone's
        double step = 0.0;     // the operator's phase step at its last render
    };
    // Slot s's FM envelope and operator, caught up.
    AmpEnvelope& fm_envelope(std::size_t s) noexcept
    {
        FmVoice& f = fm_[s];
        if (f.behind > 0) {
            f.envelope.skip(f.behind);
            const double p = f.phase + f.step * static_cast<double>(f.behind);
            f.phase = p - std::floor(p);
            f.behind = 0;
        }
        return f.envelope;
    }
    void start_fm(std::size_t s, const FmTargets& t, float velocity) noexcept
    {
        FmVoice& f = fm_[s];
        f.envelope.start(t.envelope);
        f.velocity = velocity;
        f.scale = filter_velocity_scale(t.env_velocity, velocity);
        f.behind = 0;
        f.phase = 0.0;
        f.y1 = f.y2 = f.y3 = 0.0;
        f.amount = t.amount; // a note starts at the zone's values, no glide
        f.feedback = t.feedback;
        f.step = 0.0;
    }
    // True if slot s runs its operator now: AMOUNT, or its glide, above 0.
    [[nodiscard]] bool fm_engaged(std::size_t s, const Zone& z) const noexcept
    {
        return z.fm_targets.amount > 0.0 || fm_[s].amount > 0.0;
    }
    // Slot s's operator output x index for its next `frames` frames into
    // fm_buf_ (frames <= fm_chunk), and its layers' fm_base_.
    void fm_run(std::size_t s, const Zone& z, std::uint32_t frames) noexcept;
    void fm_info(std::size_t slot, VoiceInfo& i) const noexcept;
    static constexpr std::uint32_t fm_chunk = 64;

    // The layer's balance gain for this frame (issue #17), gliding to its target.
    [[nodiscard]] float next_mix(Voice& v) noexcept
    {
        if (v.unbalanced) { // issue #352
            return 1.0f;
        }
        const float target = zones_[v.zone].mix_target[v.layer];
        if (v.mix != target) {
            const float next = v.mix + (target - v.mix) * mix_coeff_;
            // Lands on the target within -100 dB (or where float steps stop).
            v.mix = next == v.mix || std::fabs(target - next) < 1e-5f ? target : next;
        }
        return v.mix;
    }

    // Where one layer's sound comes from (issue #17: A, or B at its note).
    struct Pick {
        KeySource source = KeySource::none;
        const Sample* sample = nullptr;
        const void* owner = nullptr;
        double shift = 0.0;
        std::uint8_t note = 0; // the note the layer plays
        OscWave wave = OscWave::none; // source osc (issue #168)
        bool free = false;            // FREE
        // Slices (issue #183): a slice, frames [slice_from, slice_to) of the sample.
        bool slice = false;
        bool one_shot = false;
        bool choke = false;
        double slice_from = 0.0;
        double slice_to = 0.0;
        // Keymaps (issue #196): the layer's own loop (else its zone's), its
        // gains and its keymap zone.
        bool own_loop = false;
        LoopPoints loop;
        const Sample* loop_sound = nullptr;
        float out_l = 1.0f;
        float out_r = 1.0f;
        std::int16_t keymap_zone = -1;
        // VARISPEED (issue #261): the sample read at rate_scale x its rate.
        bool varispeed = false;
        double rate_scale = 1.0;
        SoundChannels channels = SoundChannels::stereo; // issue #294: the sound's CHANNELS
        SpeechReader speech; // issue #350 (source speech), at its start
        bool tuned = false;  // issue #351: MODE TUNE
        // MODE WORLD (issue #420): its place in the speech's analysis (tuned
        // too: it sings as TUNE if no WORLD voice is left).
        const SpeechWorld* world = nullptr;
        WorldReader world_reader;
        bool carried = false; // issue #352, as Voice's
        bool unbalanced = false;
        bool carrier = false;
        // GLIDE (issue #411): frames from the note's start to where its speech
        // (a carrier: the speech it carries) is first voiced; a slide waits for it.
        std::uint32_t voiced_lead = 0;
        // The tape doesn't hold it: a slice, or SPEECH.
        [[nodiscard]] bool off_tape() const noexcept { return slice || source == KeySource::speech; }
    };
    // ROBOT (issue #352): what each of a note's two layers is to the other.
    static void pair_up(Pick& a, Pick& b) noexcept;
    [[nodiscard]] Pick pick(const SoundView& sound, const void* owner, const PitchSet* pitches, std::uint8_t note,
                            bool may_play_uncached, std::size_t free_shifters) const noexcept;
    // Issue #339: the zone's sound in `slot` as the copy made for the song's
    // tempo, if one is nearer than the sound itself; else as view_of().
    [[nodiscard]] SoundView tempo_view(const SamplerZone& zone, SoundSlot slot) const noexcept;
    // pick() from that copy where it can play `note`, else from `sound` (the
    // zone's); `sound` becomes the one picked from.
    [[nodiscard]] Pick pick_at_tempo(const SamplerZone& zone, SoundSlot slot, SoundView& sound, const void* owner,
                                     const PitchSet* pitches, std::uint8_t note, bool may_play_uncached,
                                     std::size_t free_shifters) const noexcept;
    void set_loop(std::size_t z, const SoundView& a, const SoundView& b) noexcept;
    // Keymaps (issue #196): a note on a zone with a keymap sound (see the top
    // of this file).
    KeySource note_on_keymap(std::size_t zi, const SamplerZone& zone, bool may_play_uncached, const void* owner,
                             const PitchSet* pitches, const PitchSet* pitches_b, std::uint8_t note, float velocity,
                             std::int64_t now) noexcept;
    // The layers of keymap sound `layer` for `note` into picks (at most
    // Keymap::max_note_zones), taking live shifters from `shifters`;
    // returns how many, and the aggregate source.
    std::size_t pick_keymap(std::size_t zi, std::uint8_t layer, const Keymap& km, const void* owner,
                            const PitchSet* pitches, std::uint8_t note, std::uint8_t velocity, bool may_play_uncached,
                            std::size_t& shifters, Pick* picks, KeySource& aggregate) noexcept;
    // A free slot for a note, one whose filter is not ringing out first;
    // else a stolen one (its pair moved to a fade slot).
    std::size_t take_slot() noexcept;
    // A sound in SLICES (issue #183): the slice on `key`, or none.
    [[nodiscard]] static Pick pick_slice(const SoundView& sound, const void* owner, std::uint8_t key) noexcept;
    // CHOKE (issue #183): fades every playing slice layer `layer` of zone z.
    void choke(std::size_t z, std::uint8_t layer) noexcept;
    // Starts layer v of a note (its slot is taken).
    // RESUME (issue #26): `path` is the key's path to record into (nullptr:
    // none), `at` where it is at the note on (nullptr: the note's start),
    // `tape_time` the key's tape used then. Returns false if the layer is not
    // started (a resumed position outside its sound).
    bool start_layer(Voice& v, const Pick& p, const SamplerZone& zone, std::size_t zi, std::uint8_t layer, std::uint8_t key,
                     float velocity, std::int64_t now, std::int64_t tape, KeyPath* path, const PathSegment* at,
                     double tape_time) noexcept;

    // Tape mode RESUME (issue #26, see the top of this file).
    [[nodiscard]] PathMode path_mode_of(const Voice& v) const noexcept
    {
        return !v.loop.on ? PathMode::straight : ping_pong(v) ? PathMode::bounce : PathMode::fold;
    }
    // Appends v's read at frames_played `played` (a live voice: its feed's)
    // to its path, if it records one.
    void record(Voice& v, std::int64_t played) noexcept;
    static void push_segment(KeyPath& path, const PathSegment& s) noexcept;
    // Drops the segments from tape time `t` on.
    static void truncate(KeyPath& path, double t) noexcept;
    // Where the path is at tape time `t`, as a segment starting there.
    [[nodiscard]] PathSegment path_at(const KeyPath& path, double t) const noexcept;
    // nullptr: the zone has no paths (reserve_zone).
    [[nodiscard]] KeyPath* key_path(std::size_t z, std::uint8_t key, std::size_t layer) const noexcept
    {
        KeyPath* paths = zones_[z].paths.load(std::memory_order_acquire);
        return paths != nullptr ? &paths[key * 2u + layer] : nullptr;
    }
    [[nodiscard]] bool slot_idle(std::size_t s) const noexcept
    {
        return slots_array_[s].envelope.idle() && b_array_[s].envelope.idle();
    }
    // The louder layer's envelope level x velocity.
    [[nodiscard]] float slot_level(std::size_t s) const noexcept;
    [[nodiscard]] VoiceInfo layer_info(const Voice& v) const noexcept;

    // The loop (issue #22). P-P: v plays the loop as ping-pong.
    [[nodiscard]] bool ping_pong(const Voice& v) const noexcept
    {
        return v.loop.on && zones_[v.zone].directions[v.layer] == PlayDirection::ping_pong;
    }
    // True if a P-P voice at `position` heading at `rate` turns now.
    [[nodiscard]] bool ping_pong_turn_due(const Voice& v, double position, double rate) const noexcept;
    // True if `position` is in (or one step from) the seam's crossfade of `loop`.
    [[nodiscard]] bool in_seam(const Voice& v, const LoopPoints& loop, double position, double rate) const noexcept;
    // True if the pool has a different loop for v's sound than v reads.
    [[nodiscard]] bool loop_pending(const Voice& v) const noexcept
    {
        const Zone& z = zones_[v.zone];
        return v.loop_sound != nullptr && v.loop_sound == z.loop_sounds[v.layer] && !(v.loop == z.loops[v.layer]);
    }
    // Takes the pool's loop if v plays its sound and it is safe to (see the
    // top of this file). `position`, `rate`: v's read (a live voice's feed).
    // `played`: v's frames_played (a live voice: its feed's), for its path.
    void adopt_loop(Voice& v, double position, double rate, std::int64_t played) noexcept;
    // Outside a crossfade: turns a P-P voice that is due, or brings back a
    // voice the loop left behind. `played`: v's frames_played now.
    void loop_step(Voice& v, std::int64_t played) noexcept;
    // Crossfades v's read to `target` in the same direction (a jump back
    // into the loop), over turn_frames().
    void jump(Voice& v, double target, std::int64_t played) noexcept;
    // Queues a heard turn or position move on v's live shifter.
    void push_pending(Voice& v, const ShifterState::Pending& p) noexcept;

    [[nodiscard]] std::size_t choose_victim() const noexcept;
    [[nodiscard]] std::size_t free_fade_slot() noexcept;
    // Frees the slot and returns its live shifter, if any, to the pool.
    void free_slot(Voice& v) noexcept;
    // release_all / release_zone: zone `only`, or every zone (only >= zone_count_).
    void release_zones(std::size_t only, std::int64_t now, std::uint32_t max_release_frames) noexcept;
    // Starts v's shifter at the beginning of its sample (the end, reversed).
    // RESUME (issue #26): at `start` instead, if `resumed`.
    void start_shifter(Voice& v, double start = 0.0, bool resumed = false) noexcept;
    // True if v plays against direction_ and is not in a crossfade.
    [[nodiscard]] bool wants_turn(const Voice& v) const noexcept;
    // Turns v around at output frame `played` (its frames_played count).
    void turn(Voice& v, std::int64_t played) noexcept;
    // The old direction's share of a turn's crossfade with `left` frames to
    // go: 1 -> 0 along a smoothstep (no slope at either end, so the gain
    // change itself adds no kink); the new direction gets 1 minus it.
    [[nodiscard]] float turn_gain(std::uint32_t left) const noexcept
    {
        const double t = static_cast<double>(left) * inv_turn_;
        return static_cast<float>(t * t * (3.0 - 2.0 * t));
    }

    // The sinc resampler's table (issue #10), built with the pool; every
    // voice reads through the one stateless SincResampler over it.
    std::unique_ptr<const SincTable> sinc_table_;
    SincResampler sinc_;
    std::unique_ptr<Voice[]> slots_array_; // layer A of every slot
    std::unique_ptr<Voice[]> b_array_;     // layer B of every slot (issue #17)
    std::size_t voices_;
    std::size_t slots_;
    std::unique_ptr<std::int64_t[]> finished_;
    std::size_t live_shifters_;
    std::unique_ptr<ShifterState[]> shifter_states_; // max(live_shifters_, 1)
    std::unique_ptr<ShifterState*[]> free_shifters_; // a stack of the free ones
    std::size_t free_count_ = 0;
    PitchShifterSettings shifter_settings_;
    double shifter_rate_ = 0.0; // the rate the shifters are configured for (0: not yet)
    std::uint32_t shifter_latency_ = 0;
    std::vector<float> feed_[2]; // shifter input scratch, shared by every voice
    std::vector<float> dry_[2];  // GLIDE (to_live): what a moving voice plays on as it is, a shifter block of it
    std::size_t finished_count_ = 0;

    double sample_rate_ = 48000.0;
    std::uint32_t declick_frames_ = 48;
    double inv_declick_ = 1.0 / 48.0;
    std::uint32_t turn_frames_ = 240;
    double inv_turn_ = 1.0 / 240.0;
    std::uint32_t shifter_lead_ = 0; // frames from feeding a live shifter a frame to hearing it
    float mix_coeff_ = 1.0f;             // the glide per frame (~5 ms)
    std::unique_ptr<VoiceFilter[]> filters_;     // one per slot (issue #24)
    std::unique_ptr<bool[]> filter_stereo_;      // per slot: the note has a stereo layer
    std::unique_ptr<FilterEnvelope[]> filter_envs_; // one per slot (ADR 0174)
    float filter_scratch_[2][VoiceFilter::chunk] = {};
    // FM (issue #170): one operator per slot. While a slot renders with FM,
    // fm_mod_ is its index x operator output per frame (fm_buf_), from each
    // layer's frames_played fm_base_[layer] on; nullptr: no FM.
    std::unique_ptr<FmVoice[]> fm_;
    float fm_buf_[fm_chunk] = {};
    const float* fm_mod_ = nullptr;
    std::int64_t fm_base_[2] = {0, 0};
    double fm_coeff_ = 1.0; // the AMOUNT and FEEDBACK glide per frame (~5 ms)
    SpeechNote words_; // the note being started (issue #350)
    double note_frames_ = 0.0; // and its length, if known (issue #415: note_length())
    bool speech_reverse_ = false; // and the picked sound's DIRECTION REV (issue #408; per sound, issue #442)
    // The sound's DIRECTION REV as a note on in zone `zi` takes it now.
    [[nodiscard]] bool speech_reverse_of(std::size_t zi, const SamplerZone& zone, SoundSlot slot) const noexcept;
    float speech_words_sum_ = 0.0f; // and the modulation on WORDS (issue #423)
    // Issue #417: BRIGHT's peak and BREATH's filters, for sample_rate_.
    BrightEq bright_eq_ = BrightEq::at(48000.0, SpeechGrains::control_frames);
    BreathFilters breath_filters_ = BreathFilters::at(48000.0);
    // The level of a breath before `words` on `zone` (0: none), at `velocity`.
    [[nodiscard]] static float breath_level(const SamplerZone& zone, const SpeechNote& words, float velocity) noexcept;
    // No key of zone `zi` down, nor any in the rest before `now`.
    [[nodiscard]] bool rested(std::size_t zi, std::int64_t now) const noexcept;
    [[nodiscard]] static std::uint64_t breath_seed(std::size_t zi, std::int64_t at) noexcept;
    double song_tempo_ = 0.0; // issue #339 (0: not said)
    std::unique_ptr<SpeechGrains[]> speech_grains_; // issue #351: per slot, A and B
    std::unique_ptr<Vocoder[]> vocoders_;           // issue #352: the same
    // MODE WORLD (issue #420): world_voices + world_reserve WORLD voices
    // (voice_pool_world.cpp), and which are free.
    std::unique_ptr<WorldVoices> world_;
    std::size_t world_used_ = 0;   // taken
    std::size_t world_fading_ = 0; // of them, fading out for a newer note
    std::uint64_t world_steals_ = 0;
    std::uint64_t world_fallbacks_ = 0;
    VocoderBank bank_;
    // The carrier of the layer being rendered, from its frames_played carrier_from_ on.
    static constexpr std::uint32_t carrier_chunk = 64;
    float carrier_[2][carrier_chunk] = {};
    std::int64_t carrier_from_ = 0;
    double speech_from_[2] = {0.0, 0.0};  // legato(): the shift A and B of the next note on slide from,
    std::uint32_t speech_slide_[2] = {0, 0}; // over this many frames (0: none)
    KeySource last_b_source_ = KeySource::none;
    std::uint8_t last_b_note_ = 0;
    std::uint32_t active_ = 0;
    std::uint64_t next_serial_ = 0;
    std::uint64_t steals_ = 0;
    std::uint64_t fade_cuts_ = 0;
    std::uint64_t tape_ends_ = 0;
    std::unique_ptr<Zone[]> zones_; // issue #29: one per track
    std::unique_ptr<bool[]> zone_touched_;   // issue #41: per zone, written by render() since clear_touched()
    std::unique_ptr<float*[]> single_out_;   // render(left, right): every zone's output, two per zone
    std::size_t zone_count_ = 1;
    std::vector<float> fade_in_[2];    // a resumed start's fade-in scratch, declick_frames_ long
};

} // namespace pun::engine
