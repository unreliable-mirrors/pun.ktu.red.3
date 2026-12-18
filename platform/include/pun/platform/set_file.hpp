// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A set's file (issue #135, ADR 0166, 0189): `<name>.punk3` (`.punset` before
// 0189; the reader doesn't check the extension), a zip holding
//   set.json    every setting, with "format": 2 (engine::set_format)
//   samples/    each sound's audio as 32-bit float WAV at its own rate and
//               channels, stored (not deflated): 0001.wav, 0002.wav, ...
//               A sample used by several sounds (A and B, or two tracks:
//               the same engine sample) is written once (issue #136).
//
// set.json has one object per SetState section (set_state.hpp):
//   { "format": 2, "app": "pun.ktu.red.3",
//     "transport": { "tempo_bpm": 120.0, "beats_per_bar": 4, "beat_unit": 4,
//                    "launch_quantize": "bar" | "beat" | "now",
//                    "add_last_bars": 1 | 2 | 4 | 8 },  issue #372; absent: 2
//     "samples": [ { "name": "0001.wav", "sample_rate": 48000.0,
//                    "channels": 2, "frames": 96000 }, ... ],
//     "tracks": [ <track>, ... ],       track 1 first
//     "channels": [ <channel>, ... ],   track 1's first (issue #137)
//     (sets before ADR 0245 also have "returns": read into
//      SetReadResult::legacy, never written; their sends move into TRACK FX
//      slots on read: move_legacy_sends, issue #222)
//     "master": { "comp": <comp>,
//       "limit": { "on", "true_peak", "ceiling_db", "release_ms", "lookahead_ms" },
//       "level_db": <db> },
//     "clips": [ <clip>, ... ],         by id (issue #138)
//     "scenes": [ <scene>, ... ],       in the session grid's order
//     "chain": { "loop": false,         the SONG CHAIN (issue #144)
//       "steps": [ <step>, ... ] },       in playing order
//     "modulators": {                   issue #139
//       "slots": [ <modulator> | null, ... ],   M1 first, 16; null: empty
//       "assignments": [ <assignment>, ... ] },  in the table's order
//     "row": { "tracks": [                issue #140, the app's; absent: none
//       { "track": 1, "name": "KICK" | "", "colour": 0 }, ... ] },
//       the TRACKS row left to right: the engine track (from 1), its name
//       ("": the default) and colour (the palette's index). An entry
//       without a track number in range is skipped.
//     "spectrum": { "overlay": [ 2, 3 ] } }   issue #226, the app's; absent: none
//       the tracks drawn over MAIN's spectrum on MASTER, engine tracks from
//       1, in the order put on (at most 4); written only when there are any
// with
//   <modulator> = { "type": "lfo" | "env" | "note" | "random" | "step" | "macro" | "scene",
//     "on": true, then the type's settings by name (MacroSetting, LfoSetting, ...):
//       macro:  "value", "smoothing_ms"
//       lfo:    "shape", "rate_mode", "division", "feel", "free_hz", "phase_deg",
//               "retrigger", "note_track"
//       env:    "mode", "attack_ms", "decay_ms", "sustain", "release_ms", "trigger",
//               "grid_division", "velocity", "note_track"
//       note:   "source", "low", "high", "glide_ms", "release", "note_track"
//       random: "trigger", "division", "seed", "smoothing_ms", "note_track"
//       step:   "count", "length", "glide_ms", "retrigger", "steps": [ 16 numbers ]
//       scene:  "default", "smooth_ms", "scene_values": [ { "scene": <id>, "value": 0..1 }, ... ] }
//               (issue #258, ADR 0303: the set scenes only, by id; absent: all unset)
//     A choice is its whole number as the engine holds it (mod_matrix.hpp);
//     "note_track" is a track's number from 1, or "sel" (the selected
//     track). A MACRO's "value" is the macro's value; its knob's PICKUP /
//     JUMP is the mapping file's. What a modulator is doing as it runs (a
//     phase, an envelope, a glide) is not saved.
//   <assignment> = { "modulator": 1..16, "target": <target>, "sel": false,
//     "from": -1..1, "to": -1..1 }   the range (ADR 0188; TO below FROM inverts)
//     A set written before ADR 0188 has "depth": -1..1, "polarity": "bi" |
//     "uni" instead: BI d reads as FROM -d, TO d; UNI d as FROM 0, TO d.
//     An assignment of 0 / 0 is dropped.
//     With an assignment on "master/level_db", the modulators also have
//     "master_level_top_db": 6, the top of the range its from / to are shares
//     of (-60..+6 dB). 0, or absent (a set from before ADR 0372): -60..0 dB,
//     and modulation doesn't lift the level above 0 (ADR 0381).
//   <target> = what the parameter is, never its place in the registry:
//     "sound/<track>/cutoff" | resonance | filter_env | attack | decay | sustain
//       | release | balance | b_offset | filter_attack | filter_decay
//       | filter_sustain | filter_release | filter_vel (ADR 0174)
//       | a_oct | a_cents | b_oct | b_cents (ADR 0191: the oscillators)
//       | fm_ratio | fm_fine | fm_amount | fm_feedback | fm_attack | fm_decay
//       | fm_sustain | fm_release | fm_vel (ADR 0192: FM)
//       | vari (ADR 0340) | pitch_env | pitch_decay (ADR 0367: the pitch envelope)
//       | speech_words | speech_direction (ADR 0434: a SPEECH sound's, stepped)
//     "channel/<track>/level" | pan
//     "track_fx/<track>/<slot>/p<n>" (n 1..8) | "track_fx/<track>/<slot>/mix"
//     "midi_fx/<track>/<slot>/p<n>" (n 1..9)
//     "track_comp/<track>/<comp key>"
//     (before ADR 0245 also "channel/<track>/send_a" | send_b and "returns/...":
//      dropped on read, as any target that names no parameter)
//     "master/comp/<comp key>" | "master/limit/<limit key>" | "master/level_db"
//     "modulator/<m>/p<n>" (n 1..20)
//   Tracks, slots and modulators count from 1. TRACK FX, MIDI FX and a
//   modulator's settings go by index: an index means what the slot's type
//   makes it (ADR 0143, 0145). An assignment whose target doesn't name a
//   parameter (an unknown name, a choice) is dropped; the others are kept.
// and
//   <clip> = { "id": 1, "name": "CLIP_001", "beats": 8,      1..256
//     "step": "1/16" | "1/8" | "1/32" | "1/8T" | "1/16T" | "1/32T" | "1/4" | "1/2" | "1 BAR",
//     "quantize": <quantize>, "linked": false,
//     "text": <what its notes say on a SPEECH sound> (absent: none; issue #350), "rows": [ <pitch>, ... ],
//     "notes": [ [ <pitch>, <start tick>, <length ticks>, <velocity>, <accent> ], ... ] }
//     (the clip's STEP view is "step"; ticks are 960 per beat, clip.hpp)
//   <scene> = { "id": 1, "name": "SCENE_001",
//     "slots": [ <clip id> | 0, ... ],   track 1's first; 0: empty
//     "beats": 0 (AUTO) | 1..1024, "quantize": <quantize> }
//     (ADR 0323: lengths in beats from format 2. A clip or scene with no
//     "beats" but a "bars", as format 1 wrote them, is that many 4/4 bars:
//     "bars": 2 reads as 8 beats; a scene's "bars": 0 is AUTO.)
//     (sets written before ADR 0170 also have "then", "go_to" and
//     "repeat": read and ignored)
//   <step> = { "scene": <scene id>, "length": 1..256 (absent: the scene's own),
//     "repeat": 1..16 }
//     A step naming a scene the set doesn't hold is dropped; a length or
//     repeat out of range is clamped, a missing or non-numeric one keeps
//     its default (the scene's, x1). Past 256 steps the rest are dropped.
//   <quantize> = "project" | "bar" | "beat" | "now"
// Ids are the stores' own: a scene's slots name clips by them. A note that isn't a list of numbers is skipped; a slot naming a
// clip the set doesn't hold reads as empty. A list of numbers is written on
// one line.
// and
//   <db> = a number, or "-inf" (all the way down)
//   <channel> = { "level_db": <db>, "pan", "mute",
//     (before ADR 0245 also "sends": [ { "amount_db": <db>, "tap": "post" | "pre" },
//      ... ], A, B: read into SetReadResult::legacy and moved into slots,
//      never written)
//     "comp": <comp>,
//     "fx": { "bypass", "slots": [ <fx slot> | null, ... ] },          slot 1 first
//     "midi_fx": { "bypass", "slots": [ <midi fx slot> | null, ... ] } }
//   <comp> = { "on", "auto_makeup", "threshold_db", "ratio", "attack_ms",
//              "release_ms", "makeup_db", "knee_db" }
//   <fx slot> = { "type": "tremolo" | "distortion" | "bitcrusher" | "filter" | "lofi" | "autopan" | "delay" | "eq" | "reverb" | "comp" | "test",
//                 "on", "mix", "params": [ 8 numbers, by the type's index ],
//                 "key": "SELF" | 1..16 (comp only, issue #255: its KEY, as params[6]
//                 holds it, 0 SELF or the track number; read, it wins over params[6]) }
//   <midi fx slot> = { "type": "arp" | "chord" | "offset" | "test",
//                      "on", "params": [ 11 numbers, by the type's index ],
//                      "velocity": 0..1 (arp only, issue #304: its Velocity; params[7]
//                      is not read; without it, a set from before, 1),
//                      "slide_ms": 0..2000 (offset only, issue #323: its SLIDE;
//                      params[2] is not read; without it, a set from before, 80) }
// An effect type is written by its name, never its enum's value. A slot of
// a type this build doesn't know reads as empty; the other slots keep their
// places. A missing parameter takes the type's default. Parameters are
// base values: modulation is not in them.
// and
//   <track> = { "a": <sound>, "b": <sound>,
//     "amp": { "attack_seconds", "decay_seconds", "sustain_level", "release_seconds" }
//            (ADR 0195; a set without "release_seconds" opens with 30 ms),
//     "filter": { "type": "off" | "low_pass" | "high_pass" | "band_pass",
//                 "cutoff_hz", "key" (issue #440: Cutoff KEY; absent: HZ), "key_offset"
//                 (KEY: semitones from the note, -48..+48), "resonance", "env_octaves" },
//     "filter_env": { "attack_seconds", "decay_seconds", "sustain_level",
//                     "release_seconds", "vel" } (ADR 0174; a set without
//                     it takes the amp's ADSR and vel 0),
//     "fm": { "ratio", "fine_cents", "amount", "feedback",
//             "envelope": { "attack_seconds", "decay_seconds", "sustain_level",
//                           "release_seconds" }, "vel" }
//            (ADR 0192; a set without it opens with AMOUNT 0: no FM),
//     "pitch_env": { "amount_semitones": -48..48, "decay_seconds": 0.001..2 }
//            (ADR 0367; a set without it opens with AMOUNT 0: no pitch envelope),
//     "resampler": "sinc" | "linear", "may_play_uncached": true,
//     "direction": "forward" | "reverse" | "ping_pong" (sound A's; a build before
//            issue #442 plays both sounds in it),
//     "b_direction": as "direction", sound B's (issue #442, ADR 0466; a set
//            without it plays B in "direction"),
//     "tape": { "on", "length_seconds", "rewind_seconds", "mode": "restart" | "resume" },
//     "tape_b": { as "tape" }
//            (issue #443, ADR 0466: "tape" is sound A's, "tape_b" B's,
//            written only when it differs from A's; a build from before
//            reads "tape" as the track's, so A's; a set without "tape_b"
//            gives B a copy of "tape": an old set sounds as it did),
//     "b_offset_semitones": 0, "balance": 0.5 }
//   <sound> = { "audio": "0001.wav" (absent: no sound), "shaped": true,
//     "shape": { "start", "end", "mode": "speed" | "bars" | "seconds",
//                "speed", "bars", "seconds", "tempo_bpm", "beats_per_bar" },
//     "loop": { "on", "start", "end", "crossfade_ms" },
//     "root": { "key", "fine_tune_cents", "by_hand", "hand_pitch", "hand_semitones" },
//     "play": "keys" | "slices", "slices": [ source frames ], "one_shot": false,
//     "choke": false }
//     (issue #183, ADR 0209; a set without them opens in KEYS)
//   or, for an oscillator (ADR 0191), instead of all of that:
//   <sound> = { "osc": { "wave": "sine" | "triangle" | "saw" | "square" | "noise",
//     "oct": -3..3, "cents": -100..100, "free": false } }
//   or, for SPEECH (ADR 0374, issue #350):
//   <sound> = { "speech": { "words": "syllables" | "phrase", "mode": "tune" | "robot",
//     "correct_ms": 0..1000 (none: 0, issue #405), "oct": -3..3, "cents": -100..100 (issue #351),
//     "voice": "classic" (the plain one) or "classic/<name>" (issue #362),
//     "bands": 8..32, "shift": -12..12, "blend": 0..1 (ROBOT, issue #352),
//     "language": "en-us", "words_per_minute": 80..450, "text": <the default>,
//     "renders": [ { "text": <a text>, "audio": "0002.wav",
//       "syllables": [ [ <word>, <start>, <end>, <vowel start>, <vowel end> ], ... ],
//       "spelling": [ <each syllable's text>, ... ] }, ... ] } }
//     The speech is in samples/ like any sound, its marks in frames: a set
//     says the same without the speech library. A text without a render (the
//     default, a clip's) is silent until it is rendered again.
// A missing section or field keeps its default; unknown ones are ignored;
// values out of range are clamped (engine::clamp_set_state). A sound naming
// a sample the zip doesn't hold, or one that can't be decoded, fails the
// read.
//
// Any thread but the audio thread (the saver thread, a loader thread).
// Nothing throws out of these: failures come back with a short reason in
// capitals, for the message slot (NOT SAVED: <reason>, CAN'T OPEN: <reason>).
//
// Sturdier save and load (issue #200, ADR 0223):
// - A save streams: the zip is written as it goes (our own writer, not
//   JUCE's builder, which held every entry in memory), each sample's WAV
//   made in 64K-frame chunks straight into the file, its CRC and size
//   patched into the entry's header after. A save holds one chunk of
//   memory, not the set. A zip is limited to 4 GB (no ZIP64): a bigger set
//   isn't saved (SET TOO BIG TO SAVE).
// - With a SetWriteCache (autosave's), a sample still the same (the same
//   engine::Sample, which never changes) is copied from the file the cache
//   last wrote, as stored bytes with its known CRC: not made into a WAV
//   again. The file must be the one written then (its size and time
//   unchanged), and each entry's header is checked before it is copied;
//   anything else writes the sample afresh.
// - Opening decodes each WAV (or Ogg, issue #244) straight from the zip. A JSON nested deeper
//   than 64 levels, a set.json over 256 MB, or a WAV header claiming more
//   audio than its entry holds is refused with a reason, before anything
//   that size is read or allocated.

#include <pun/engine/set_state.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::platform {

struct SetWriteResult {
    bool ok = false;
    std::string reason; // empty when ok

    explicit operator bool() const noexcept { return ok; }
};

// The sends and returns of a set written before ADR 0245 (3.0.1), which the
// engine no longer has (issue #221). The reader keeps what the file held,
// as written (not clamped; a missing key keeps the 3.0.1 default), for
// issue #222 to move into TRACK FX slots on load (move_legacy_sends, below).
// Nothing writes them.
struct LegacySend {
    float amount_db = -std::numeric_limits<float>::infinity(); // -inf: off
    bool pre = false;                                           // "tap": "pre"
};
struct LegacyReturns {
    std::array<float, 2> level_db{0.0f, 0.0f}; // A, B
    bool delay_on = true;
    // "time_mode", "division", "feel", "free_ms", "feedback", "hp_hz",
    // "lp_hz", "mix", "ping_pong", "tail_on_stop" (the old DelayParam):
    // synced 1/8 dotted, 375 ms, 0.35, 80 Hz, 8 kHz, wet only, ST, tail on.
    static constexpr std::array<const char*, 10> delay_keys{"time_mode", "division", "feel",  "free_ms",   "feedback",
                                                            "hp_hz",     "lp_hz",    "mix",   "ping_pong", "tail_on_stop"};
    std::array<float, 10> delay{0.0f, 2.0f, 2.0f, 375.0f, 0.35f, 80.0f, 8000.0f, 1.0f, 0.0f, 1.0f};
    bool reverb_on = true;
    // "size", "decay_seconds", "pre_delay_ms", "damp", "width", "freeze",
    // "tail_on_stop" (ReverbParam's order and units, the REVERB's).
    static constexpr std::array<const char*, 7> reverb_keys{"size",  "decay_seconds", "pre_delay_ms", "damp",
                                                            "width", "freeze",        "tail_on_stop"};
    std::array<float, 7> reverb{0.5f, 2.0f, 10.0f, 0.4f, 1.0f, 0.0f, 1.0f};
};
struct LegacySendsAndReturns {
    std::vector<std::array<LegacySend, 2>> sends; // by channel, as "channels" (track 1 first); A, B
    LegacyReturns returns;
    bool present = false; // the file had "sends" or "returns"
    // A send above -inf on some track.
    [[nodiscard]] bool any_send() const noexcept
    {
        for (const auto& track : sends) {
            for (const LegacySend& s : track) {
                if (s.amount_db > -std::numeric_limits<float>::infinity()) {
                    return true;
                }
            }
        }
        return false;
    }
};

// What moving an old set's sends into slots did (issue #222, ADR 0245):
// the tracks that got a DELAY or REVERB, and the sends above -inf dropped,
// by why.
struct LegacyMigration {
    std::size_t tracks = 0;     // tracks with a send moved into a slot
    std::size_t moved = 0;      // sends moved (DELAY or REVERB slots made)
    std::size_t off_return = 0; // into a return whose effect was OFF (only a dry copy)
    std::size_t silent = 0;     // into a return at -inf, or a DELAY at Mix 0: nothing heard
    std::size_t no_room = 0;    // no empty slot after the track's last effect
    [[nodiscard]] std::size_t dropped() const noexcept { return off_return + silent + no_room; }
    [[nodiscard]] bool any() const noexcept { return moved > 0 || dropped() > 0; }
};

// Moves `legacy`'s sends into `state`'s TRACK FX (issue #222, ADR 0245), the
// reader's step after the JSON (before clamp_set_state). Per channel, a send
// above -inf becomes a DELAY (A) or a REVERB (B) with the return's settings,
// in the first empty slots after the channel's last effect, A before B:
//   DELAY: time_mode, rate = division x 3 + feel, free_ms, feedback, HP, LP,
//          PING, tail_on_stop;  REVERB: size, decay, pre, damp, width,
//          freeze, tail_on_stop (each clamped to the effect's range);
//   Mix = k / (1 + k), k = the send's gain x the Return level's x the
//         return's wet (the return DELAY's own Mix; the REVERB was all wet);
//   PRE moves as POST; ON, the chain's bypass as it was.
// Dropped (and counted): a send into a return whose effect was OFF, one
// whose k is 0, and one with no empty slot left.
LegacyMigration move_legacy_sends(engine::SetState& state, const LegacySendsAndReturns& legacy);

// The note on load (issue #222), "" when nothing moved or was dropped:
//   "SENDS MOVED INTO SLOTS ON 5 TRACKS · 2 SENDS INTO AN OFF RETURN DROPPED"
// (each part only when it counts; " · " between).
[[nodiscard]] std::string legacy_sends_note(const LegacyMigration& m);

struct SetReadResult {
    std::optional<engine::SetState> state; // set when the file was read
    std::string reason;                    // empty when read
    // Issue #221: an old set's sends and returns, as written.
    LegacySendsAndReturns legacy;
    // Issue #222: what moving them into slots did (already done in `state`).
    LegacyMigration migrated;

    explicit operator bool() const noexcept { return state.has_value(); }
};

// The reasons a read or write gives.
namespace set_reason {
inline constexpr std::string_view not_found = "SET NOT FOUND";
inline constexpr std::string_view not_a_zip = "NOT A ZIP";
inline constexpr std::string_view no_set_json = "NO SET.JSON";
inline constexpr std::string_view broken_json = "BROKEN JSON";
inline constexpr std::string_view newer_version = "MADE BY A NEWER VERSION";
inline constexpr std::string_view cant_make_folder = "CAN'T MAKE THE FOLDER";
inline constexpr std::string_view cant_write = "CAN'T WRITE THE FILE";
inline constexpr std::string_view cant_replace = "CAN'T REPLACE THE FILE";
inline constexpr std::string_view missing_sample = "A SAMPLE IS MISSING";
inline constexpr std::string_view bad_sample = "A SAMPLE IS DAMAGED";
// Issue #200: over a zip's 4 GB (no ZIP64).
inline constexpr std::string_view too_big = "SET TOO BIG TO SAVE";
// A saved sound (issue #194): the file is gone; a zip without sound.json
// (a set, say); a sound.json whose "kind" isn't "sound".
inline constexpr std::string_view sound_not_found = "SOUND NOT FOUND";
inline constexpr std::string_view no_sound_json = "NO SOUND.JSON";
inline constexpr std::string_view not_a_sound = "NOT A SOUND";
} // namespace set_reason

// FROM SET (issue #448, ADR 0471): another set read without its audio, for
// browsing. What each sound's JSON names, since a sound without its audio
// reads empty once clamped (a sample's or a keymap's; an oscillator and
// SPEECH keep their settings, a SPEECH sound without its renders).
struct SetSoundAudio {
    bool sample = false;           // names one audio file (a sample sound)
    std::int64_t frames = 0;       // its length as set.json gives it (0: not given)
    double sample_rate = 0.0;      // as set.json gives it (0: not given)
    std::size_t zones = 0;         // keymap zones with a file
    std::size_t speech_renders = 0; // SPEECH renders with a file

    bool operator==(const SetSoundAudio&) const = default;
};

struct SetOutlineResult {
    // The set, clamped, with no audio decoded: sample and keymap sounds read
    // empty (`audio` says what they name), SPEECH sounds without renders.
    std::optional<engine::SetState> state;
    // By track (as state->tracks, at least as long): sound A's, B's.
    std::vector<std::array<SetSoundAudio, 2>> audio;
    std::string reason; // empty when read: SetFile::read's reasons
    LegacyMigration migrated;

    explicit operator bool() const noexcept { return state.has_value(); }
};

// A sound library (issue #182, ADR 0208: the factory sounds; phase 9's
// presets later): a JSON file of named sounds, each in the set's format for
// one track:
//   { "format": 1, "sounds": [
//     { "name": "VOID BASS", "family": "basses",  (and an optional "group")
//       "tracks": [ <track> ], "channels": [ <channel> ],
//       "modulators": { "slots": [ <modulator>, ... ],
//                       "assignments": [ <assignment>, ... ] } }, ... ] }
// read with the set's own readers (above), track 1 being the sound's track.
// Each sound's state is clamped (engine::clamp_set_state). A sound without a
// name is skipped; a sound's modulator slots are its own (M1 first), not
// the bank's.
struct LibrarySound {
    std::string name;
    std::string family;   // as written: the app knows the families
    std::string group;    // as written, "" without one (issue #246, ADR 0285: an INSTRUMENTS row)
    engine::SetState state; // tracks[0], channels[0], modulators
};

struct LibraryReadResult {
    std::vector<LibrarySound> sounds;
    std::string reason; // empty when read (set_reason::broken_json, newer_version)

    explicit operator bool() const noexcept { return reason.empty(); }
};

// What a write left in its file, for the next write to reuse (issue #200):
// autosave keeps one, on the set thread. Each sample written, by a weak
// pointer (a sample let go of is not kept alive), with where its stored
// bytes are. Not shared between threads.
struct SetWriteCache {
    struct Entry {
        std::weak_ptr<const engine::Sample> sample;
        std::uint64_t header_offset = 0; // the entry's local header
        std::uint64_t data_offset = 0;   // its stored bytes (the WAV)
        std::uint64_t size = 0;
        std::uint32_t crc = 0;
    };
    std::filesystem::path file; // the file written last; empty: nothing to reuse
    std::uintmax_t file_size = 0;
    std::filesystem::file_time_type file_time{};
    std::vector<Entry> entries;
    // The last write's samples: copied from the file, and made afresh.
    std::size_t reused = 0;
    std::size_t encoded = 0;
};

class SetFile {
public:
    // A sound library's JSON text (above).
    [[nodiscard]] static LibraryReadResult library_from_json(std::string_view json);

    // The file extension, with its dot (ADR 0189), and the older one.
    static constexpr std::string_view extension = ".punk3";
    static constexpr std::string_view old_extension = ".punset";

    // Writes `state` to `<path>.tmp`, flushes it, then renames it over
    // `path` (made with its folder if missing). On failure `path` is left
    // as it was and the temporary file removed.
    // With `cache` (issue #200), samples unchanged since the cache's last
    // write to this same path are copied from it, and the cache then
    // describes this write (left as it was when the write fails).
    static SetWriteResult write(const std::filesystem::path& path, const engine::SetState& state,
                                SetWriteCache* cache = nullptr);

    // Reads and checks a set file. A newer format is refused.
    [[nodiscard]] static SetReadResult read(const std::filesystem::path& path);

    // FROM SET (issue #448, ADR 0471). Both only read the file (it is opened
    // read-only and never written) and migrate an older set as read() does.
    //   read_outline: set.json alone, no sample decoded (a damaged or missing
    //     sample doesn't fail it): for browsing another set.
    //   read_tracks: as read(), but only the samples of `tracks` (engine
    //     tracks, 0-based) are decoded; every other track's sample and
    //     keymap sounds read empty. A sample of those tracks missing or
    //     damaged fails it, as read().
    [[nodiscard]] static SetOutlineResult read_outline(const std::filesystem::path& path);
    [[nodiscard]] static SetReadResult read_tracks(const std::filesystem::path& path,
                                                   const std::vector<std::size_t>& tracks);

    // set.json's text for a state, and a state from it (the JSON half of
    // write and read; exposed for tests). from_json has no samples: every
    // sound comes back without audio (and so empty, once clamped).
    [[nodiscard]] static std::string to_json(const engine::SetState& state);
    [[nodiscard]] static SetReadResult from_json(std::string_view json);

    // A saved sound (issue #194, ADR 0223): `<name>.punk3sound`, a zip like
    // a set's that stands alone:
    //   sound.json  { "format": 1, "kind": "sound", "app": "pun.ktu.red.3",
    //                 "samples": [ ... ],        as set.json's
    //                 "tracks": [ <track> ], "channels": [ <channel> ],
    //                 "modulators": { "slots": [ <modulator>, ... ],
    //                                 "assignments": [ <assignment>, ... ] } }
    //   samples/    the sound's audio, as a set's (A and B; one sample once)
    // Issue #244 (ADR 0285): a sample named `.ogg` (an instruments pack's)
    // is Ogg Vorbis, decoded on read (at most max_file_minutes long; a set's
    // reader takes it too). Writing is always WAV: a sound read from Ogg and
    // saved again is WAV.
    // The state is one track's, as a library sound's (track 1 the sound's
    // track; the modulator slots its own, M1 first): what
    // ui::sound_to_save makes of a track. Written with only those sections;
    // the name is the file's.
    static constexpr std::string_view sound_extension = ".punk3sound";
    // As write(): `<path>.tmp`, flushed, renamed over `path` (its folder
    // made if missing); on failure `path` is left as it was.
    static SetWriteResult write_sound(const std::filesystem::path& path, const engine::SetState& sound);
    // Reads and checks a saved sound: tracks and channels at most one each,
    // the rest of the state its defaults, clamped with the audio in place.
    // Reasons: SOUND NOT FOUND, NOT A ZIP, NO SOUND.JSON, NOT A SOUND (its
    // kind), BROKEN JSON, MADE BY A NEWER VERSION, A SAMPLE IS MISSING / IS
    // DAMAGED.
    [[nodiscard]] static SetReadResult read_sound(const std::filesystem::path& path);
    // sound.json's text (tests).
    [[nodiscard]] static std::string sound_to_json(const engine::SetState& sound);
};

} // namespace pun::platform
