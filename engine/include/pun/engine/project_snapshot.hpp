// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The immutable project data the audio thread reads (ADR 0003). Built on the
// control thread, handed over through SnapshotExchange, picked up by the
// engine at the start of a block and read for the whole block.
//
// Minimal for now: a master gain (issue #3) and one sampler zone mapped
// across the whole keyboard (issue #4): one track's instrument (issue #29:
// the Engine keeps one snapshot per track, Engine::publish(track, ...)).
// Instruments with several zones, clips, scenes and automation join in
// later issues.
//
// Samples are shared between snapshots (std::shared_ptr, structural
// sharing, ADR 0003): publishing a new snapshot with the same sample copies
// a pointer, not the audio. The last snapshot holding a sample frees it,
// on the housekeeping thread. A voice keeps the snapshot it started under
// alive until it has finished (see Engine), so replacing the sample while
// notes play is safe.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/fm.hpp>
#include <pun/engine/pitch_env.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/voice_filter.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace pun::engine {

enum class PlayDirection : std::uint8_t {
    forward,
    reverse,
    ping_pong, // P-P: needs the loop (direction_refusal); turns at its points (issue #22)
};

// Tape length (issue #23, ADR 0006, 0010, 0047): each key has a strip of
// tape `length_seconds` long. It runs while the key is down, in real time
// (engine frames, ADR 0024), whatever the note does (loop, direction,
// speed); a note stops when its key's tape runs out, with the ~1 ms fade of
// a stolen voice ending exactly at the tape's end, wherever it is (attack,
// sustain, a loop, its release). While the key is up the tape rewinds:
// `rewind_seconds` rewinds a whole tape (a part-used one in proportion);
// 0 rewinds at once, so every note gets the whole tape. A note struck
// before its key's tape is back gets only the tape that is left.
//
// Tape mode (issue #26, ADR 0050, 0051): RESTART (the default, as above)
// starts every note at its start. RESUME is the mellotron: each key keeps
// its own read position; holding it moves the position as the note plays,
// releasing rewinds it toward the note's start at the rewind speed (the
// path the voice took, loop wraps and P-P turns included, retraced in real
// time), and the next strike starts from there with a ~1 ms fade-in.
enum class TapeMode : std::uint8_t {
    restart,
    resume,
};

struct TapeLength {
    static constexpr double default_length_seconds = 8.0;
    // Tape left goes out in milliseconds in a 16-bit field (VoicePositionEvent).
    static constexpr double max_length_seconds = 60.0;
    static constexpr double max_rewind_seconds = 60.0;

    bool on = false; // off by default (ADR 0010)
    double length_seconds = default_length_seconds;
    double rewind_seconds = 0.0;
    TapeMode mode = TapeMode::restart; // issue #26

    friend bool operator==(const TapeLength&, const TapeLength&) noexcept = default;
};

// A/B dual sample (issue #17, ADR 0006, 0025, 0028, 0029): which of a zone's
// two sounds.
enum class SoundSlot : std::uint8_t {
    a = 0,
    b = 1,
};

// Slicing (ADR 0209, issue #183): a sound's PLAY mode and its slices.
//   - KEYS (the default): the sound plays chromatically across the keys.
//   - SLICES: slice i plays on key slice_base_key + i (C3 = MIDI 60 and
//     up); keys outside the slices play nothing. A slice plays at the
//     sound's own pitch (the root path: no pitch cache, no live shifter),
//     from its marker to the next one (the last one to E), with the zone's
//     AMP / FILTER / FM envelopes per slice. Gated: the key's note off
//     releases it; ONE-SHOT plays it to its end whatever the key does
//     (PANIC still releases it). CHOKE: a new slice of the sound cuts the
//     ones playing with the ~1 ms declick of a stolen voice. The direction
//     applies within a slice (reverse: from its last frame back to its
//     first; P-P plays forward); the loop is off; the tape is ignored (no
//     tape limit, no RESUME path). An oscillator ignores SLICES.
// The markers are slice start frames in source frames, like S and E (the
// sample's frames for a sound without a source), sorted; the first is
// normally S (slice_detect.hpp: detect_slices, tidy_slices). Markers
// outside S..E are clamped to it; a slice of no frames plays nothing.
enum class PlayMode : std::uint8_t {
    keys,
    slices,
};

inline constexpr std::uint8_t slice_base_key = 60; // C3: slice 1

struct SoundSlices {
    static constexpr std::size_t capacity = 64; // max_slices (slice_detect.hpp)

    PlayMode play = PlayMode::keys;
    std::array<std::int64_t, capacity> starts{}; // [0, count): the markers
    std::uint32_t count = 0;
    bool one_shot = false;
    bool choke = false;

    [[nodiscard]] std::span<const std::int64_t> markers() const noexcept { return {starts.data(), count}; }
    // Sets the markers (the first `capacity` of them, as given).
    void set_markers(std::span<const std::int64_t> markers) noexcept
    {
        count = static_cast<std::uint32_t>(std::min(markers.size(), capacity));
        starts.fill(0);
        std::copy_n(markers.begin(), count, starts.begin());
    }
    [[nodiscard]] bool slicing() const noexcept { return play == PlayMode::slices; }

    friend bool operator==(const SoundSlices& x, const SoundSlices& y) noexcept
    {
        return x.play == y.play && x.one_shot == y.one_shot && x.choke == y.choke &&
               std::ranges::equal(x.markers(), y.markers());
    }
};

// A KEEP PITCH sound rendered ahead for the tempos the set's scenes ask for
// (issue #339, ADR 0370), set by the Engine in the snapshot it publishes: a
// note takes the copy made for the tempo nearest the one it starts at, so
// a scene's first note plays at its scene's tempo, whenever the sound itself
// has caught up. `keys`: pitched copies of the keys the scenes' clips play.
struct TempoCopy {
    std::shared_ptr<const Sample> sample;
    ShapeReadout shape; // shape.tempo_bpm: the tempo it is for
    std::uint8_t root_key = 60;
    double fine_tune_cents = 0.0;
    std::vector<std::pair<std::uint8_t, std::shared_ptr<const Sample>>> keys;

    [[nodiscard]] const Sample* key(std::uint8_t note) const noexcept
    {
        for (const auto& [n, sample_of] : keys) {
            if (n == note) {
                return sample_of.get();
            }
        }
        return nullptr;
    }
};
using TempoCopies = std::vector<TempoCopy>;

// Audio thread. The copy to play at `bpm`, or nullptr: the sound as it is,
// made for `own_bpm`, is nearer. (As near: the copy, whose keys are ready.)
[[nodiscard]] inline const TempoCopy* copy_for_tempo(const TempoCopies* copies, double own_bpm, double bpm) noexcept
{
    if (copies == nullptr || !(bpm > 0.0)) {
        return nullptr;
    }
    const auto off = [bpm](double tempo) { return tempo > bpm ? tempo / bpm : bpm / tempo; };
    const TempoCopy* best = nullptr;
    double least = off(own_bpm);
    for (const TempoCopy& c : *copies) {
        if (const double d = off(c.shape.tempo_bpm); d < least || (best == nullptr && d == least)) {
            least = d;
            best = &c;
        }
    }
    return best;
}

// The B sound of a zone (issue #17): everything that is per sound, as the
// zone's own fields are for A. Shaped and analysed on its own (its S/E,
// time, detected root, pitch cache) and looped with its own points, in its
// own source frames.
struct SamplerSound {
    std::shared_ptr<const Sample> sample; // the playable sound; nullptr: B is empty (A only)
    std::shared_ptr<const Sample> source; // as recorded or loaded (nullptr: no shaping)
    SoundShape shape;
    ShapeReadout shape_readout;           // set by the Engine
    std::uint8_t root_key = 60;           // set by the Engine from B's key detection, as for A
    double fine_tune_cents = 0.0;
    ZoneLoop loop;
    OscSettings osc; // issue #168: on, B is an oscillator (sample and the rest ignored)
    SoundSlices slices; // issue #183: B's PLAY mode and slices
    // Issue #196 (keymap.hpp): set (and the oscillator off), B is a KEYMAP:
    // the sample fields above are ignored (no shaping, key detection or
    // single-sound cache).
    std::shared_ptr<const Keymap> keymap;
    // Issue #350 (speech_sound.hpp): set (and the oscillator off), B is SPEECH:
    // the sample fields and the keymap are ignored.
    std::shared_ptr<const SpeechSound> speech;
    SpeechControls speech_controls; // issue #351
    std::shared_ptr<const TempoCopies> tempo_copies; // issue #339: as the zone's, for B; set by the Engine
};

// A read-only view of one of a zone's sounds, for the audio thread (no
// shared_ptr is copied).
struct SoundView {
    const Sample* sample = nullptr;
    const Sample* source = nullptr;
    const ShapeReadout* shape_readout = nullptr;
    const ZoneLoop* loop = nullptr;
    std::uint8_t root_key = 60;
    double fine_tune_cents = 0.0;
    OscSettings osc; // issue #168
    const SoundSlices* slices = nullptr; // issue #183; nullptr: KEYS
    const Keymap* keymap = nullptr;      // issue #196: a KEYMAP (sample nullptr); the oscillator wins
    SoundChannels channels = SoundChannels::stereo; // issue #294: its CHANNELS (the shape's)
    const SpeechSound* speech = nullptr; // issue #350: SPEECH (sample and keymap nullptr); the oscillator wins
    const TempoCopy* tempo_copy = nullptr; // issue #339: `sample` is this copy
};

// True if the sound plays: an oscillator, SPEECH (rendered yet or not), a keymap or a sample.
[[nodiscard]] inline bool has_sound(const SoundView& s) noexcept
{
    return s.osc.on() || s.speech != nullptr || s.keymap != nullptr || s.sample != nullptr;
}

// One sample mapped to every key (ADR 0006, 0024, 0027). The root key (with
// no fine tune) plays the sample as is, at
//   rate = sample's sample rate / engine sample rate.
// Every other key plays the sound pitch-shifted by
//   note - root_key + fine_tune_cents / 100 semitones,
// keeping its duration: from the pitch cache's copy for that key if there
// is one (pitch_cache.hpp), else through a live shifter if the zone may play
// un-cached keys, else not at all (see VoicePool::note_on).
//
// Shaping (issue #11, ADR 0024 steps 2-3): with `source` set, the zone plays
// the source trimmed and varispeeded by `shape`. The source stays whole; the
// Engine renders the shaped sound off the audio thread and publishes the
// snapshot with `sample` set to it (the caller's `sample` is ignored then)
// and `shape_readout` describing it. Without `source`, `sample` plays as
// given (and `shape` is ignored).
struct SamplerZone {
    std::shared_ptr<const Sample> sample; // the playable sound; nullptr: notes are silent
    std::shared_ptr<const Sample> source; // the sound as recorded or loaded, kept whole (nullptr: no shaping)
    SoundShape shape;                     // trim and time applied to `source`
    ShapeReadout shape_readout;           // set by the Engine: what `sample` is (trim, speed, readouts)
    std::uint8_t root_key = 60;           // the note that plays the sample at its own pitch
    double fine_tune_cents = 0.0;         // + raises the pitch
    // Amp ADSR (issue #18, amp_envelope.hpp): read by the voices every block,
    // so it can be moved (and later modulated) while notes sound.
    AmpEnvelopeSettings amp;
    // The basic filter (issue #24, voice_filter.hpp): one per note, on the sum
    // of its A and B layers, swept by its own filter envelope (ADR 0174:
    // filter.envelope, per note). Read by the voices every block; they glide
    // to it (~5 ms). Off by default.
    FilterSettings filter;
    ResamplerKind resampler = ResamplerKind::sinc; // linear: cheap, aliases (issue #10)
    // The zone of the selected track (ADR 0027) may play keys that are not
    // cached yet through the voice pool's few live shifters, 16 ms late; the
    // other tracks' zones may not (issue #29: the Engine plays un-cached keys
    // live only for the selected track, and only if this is set). Without it,
    // un-cached keys are reported (Event key_not_cached) and not sounded.
    bool may_play_uncached = true;
    // Playback direction (issue #16, ADR 0010): reverse starts at the shaped
    // sound's last frame and runs to its first, for every key (root, cached
    // copies read backwards, live). Changing it while notes sound turns them
    // around where they are, with a short crossfade (VoicePool). ping_pong
    // (issue #22) alternates at the loop's points; without the loop it is
    // refused (direction_refusal) and the zone plays forward.
    // Per sound (issue #442, ADR 0466): `direction` is sound A's, b_direction
    // sound B's (direction_of). A sound put into a slot (loaded, recorded,
    // an oscillator, SPEECH) plays in its slot's direction; REMOVE B keeps
    // B's for the next B.
    PlayDirection direction = PlayDirection::forward;
    PlayDirection b_direction = PlayDirection::forward;
    // The loop (issue #22, loop.hpp): in source frames like S and E (the
    // sample's frames without a source). Moving it while notes sound moves
    // their loop without a glitch (VoicePool).
    ZoneLoop loop;
    // Tape length (issue #23): taken at each note on; a sounding note keeps
    // the tape it started with. Per sound (issue #443, ADR 0466 item 9):
    // `tape` is sound A's, `tape_b` sound B's (tape_of()); each key has a
    // tape per sound, so A's can run out (its layer stops) while B plays on.
    // A sample or an oscillator uses its sound's tape (an oscillator always
    // RESTART); SPEECH, a slice and a keymap ignore it. They stay with the
    // track's slot when a new sound is loaded into it, as the zone's other
    // settings do.
    TapeLength tape;
    TapeLength tape_b;

    // A/B dual sample (issue #17). The fields above (sample, source, shape,
    // shape_readout, root_key, fine_tune_cents, loop) are sound A's; `b` is
    // sound B's. Every key plays A at the key and B at the key + b_offset
    // (ADR 0028), each pitched from its own root (ADR 0029). Each sound has
    // its own direction (issue #442: direction, b_direction) and tape (issue
    // #443: tape, tape_b); the envelope, resampler and may_play_uncached are
    // the zone's and apply to both.
    SamplerSound b;
    static constexpr int max_b_offset = 24;
    int b_offset_semitones = 0; // -24..+24 (clamped); B plays at key + this
    // A/B balance, 0 = A only, 1 = B only, equal-power in between
    // (balance_gains). A zone with one sound plays it at full level, whatever
    // the balance. Read by the voices every block, so it can be moved (and
    // later modulated) while notes sound; the voices glide to it over ~5 ms.
    float balance = 0.5f;
    // Oscillator sounds (issue #168, ADR 0191, oscillator.hpp): with
    // osc.on(), sound A is an oscillator and its sample fields are ignored
    // (no shaping, key detection or pitch cache); B's is b.osc. The zone's
    // envelopes, filter, balance, tape and modulation apply as for samples;
    // direction, the loop, S/E and the time mode don't.
    OscSettings osc;
    // FM (issue #170, ADR 0192, fm.hpp): one operator per note, on A and B.
    // Read by the voices every block; AMOUNT 0 (the default) is off.
    FmSettings fm;
    // The pitch envelope (issue #333, ADR 0367, pitch_env.hpp): each note
    // starts AMOUNT semitones off and falls to its pitch over DECAY, on A and
    // B. Read by the voices every block; AMOUNT 0 (the default) is off.
    PitchEnvSettings pitch_env;
    // Slicing (issue #183, ADR 0209, SoundSlices): sound A's PLAY mode and
    // slices; B's is b.slices. Each sound uses its own: with A in SLICES and
    // B in KEYS, a key plays A's slice and B's chromatic note, each where it
    // has one. B's slices map from the key itself (B's offset is a pitch, and
    // a slice has none).
    SoundSlices slices;
    // Multi-sample keymaps (issue #196, ADR 0223, keymap.hpp): set (and the
    // oscillator off), sound A is a KEYMAP and A's sample fields are ignored
    // (the Engine publishes it without a sample: no shaping, key detection
    // or single-sound cache; its pitch cache renders the zones' keys). B's
    // is b.keymap. With either sound a keymap the zone plays with the tape
    // off, and GLIDE plays fresh notes.
    std::shared_ptr<const Keymap> keymap;
    // SPEECH (issue #350, ADR 0374, speech_sound.hpp): set (and the oscillator
    // off), sound A says words and A's sample fields and keymap are ignored.
    // B's is b.speech. The direction, the tape, the loop and S/E don't apply;
    // GLIDE plays fresh notes, in TUNE sliding from the last one's pitch.
    // TUNE (issue #351) sings the key, moved by osc.oct and osc.cents (b.osc's
    // for B) as an oscillator is, modulated too.
    std::shared_ptr<const SpeechSound> speech;
    // Read by the voices every block (issue #351): CORRECT.
    SpeechControls speech_controls;
    // A's copies for the scenes' tempos (issue #339); nullptr: none. Only
    // in the snapshots the Engine publishes.
    std::shared_ptr<const TempoCopies> tempo_copies;
};

// The SPEECH the zone's sound in `slot` says, or nullptr (none, or the
// oscillator on).
[[nodiscard]] inline const SpeechSound* speech_of(const SamplerZone& zone, SoundSlot slot) noexcept
{
    if (slot == SoundSlot::a) {
        return zone.osc.on() ? nullptr : zone.speech.get();
    }
    return zone.b.osc.on() ? nullptr : zone.b.speech.get();
}

// The keymap the zone's sound in `slot` plays, or nullptr (none, or the
// oscillator or SPEECH on).
[[nodiscard]] inline const Keymap* keymap_of(const SamplerZone& zone, SoundSlot slot) noexcept
{
    if (slot == SoundSlot::a) {
        return zone.osc.on() || zone.speech != nullptr ? nullptr : zone.keymap.get();
    }
    return zone.b.osc.on() || zone.b.speech != nullptr ? nullptr : zone.b.keymap.get();
}
[[nodiscard]] inline bool has_keymap(const SamplerZone& zone) noexcept
{
    return keymap_of(zone, SoundSlot::a) != nullptr || keymap_of(zone, SoundSlot::b) != nullptr;
}

// The tape of the zone's sound in `slot` (issue #443).
[[nodiscard]] inline const TapeLength& tape_of(const SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.tape_b : zone.tape;
}
[[nodiscard]] inline TapeLength& tape_of(SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.tape_b : zone.tape;
}

// The direction of the zone's sound in `slot` (issue #442).
[[nodiscard]] inline PlayDirection direction_of(const SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::a ? zone.direction : zone.b_direction;
}
[[nodiscard]] inline PlayDirection& direction_of(SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::a ? zone.direction : zone.b_direction;
}

// Why the direction of the zone's sound in `slot` cannot be used as set
// (ADR 0025), or nullptr: P-P without the sound's loop. The engine then
// plays that sound forward. A keymap (issue #196) has its loops per zone:
// its zones without one play forward.
[[nodiscard]] inline const char* direction_refusal(const SamplerZone& zone, SoundSlot slot) noexcept
{
    const ZoneLoop& loop = slot == SoundSlot::a ? zone.loop : zone.b.loop;
    return direction_of(zone, slot) == PlayDirection::ping_pong && !loop.on && keymap_of(zone, slot) == nullptr
               ? "P-P NEEDS LOOP"
               : nullptr;
}
// Sound A's.
[[nodiscard]] inline const char* direction_refusal(const SamplerZone& zone) noexcept
{
    return direction_refusal(zone, SoundSlot::a);
}

// The zone's sound in `slot`, as the audio thread reads it.
[[nodiscard]] inline SoundView view_of(const SamplerZone& zone, SoundSlot slot) noexcept
{
    if (slot == SoundSlot::a) {
        return {zone.sample.get(), zone.source.get(), &zone.shape_readout, &zone.loop, zone.root_key,
                zone.fine_tune_cents, zone.osc, &zone.slices, keymap_of(zone, slot), zone.shape.channels, speech_of(zone, slot)};
    }
    const SamplerSound& b = zone.b;
    return {b.sample.get(), b.source.get(), &b.shape_readout, &b.loop, b.root_key, b.fine_tune_cents, b.osc, &b.slices,
            keymap_of(zone, slot), b.shape.channels, speech_of(zone, slot)};
}

// True if the zone's sound in `slot` plays (an oscillator, SPEECH, a keymap or a sample).
[[nodiscard]] inline bool has_sound(const SamplerZone& zone, SoundSlot slot) noexcept
{
    return keymap_of(zone, slot) != nullptr || speech_of(zone, slot) != nullptr ||
           (slot == SoundSlot::a ? zone.osc.on() || zone.sample != nullptr : zone.b.osc.on() || zone.b.sample != nullptr);
}

// Control side: a copy of the zone's sound in `slot`, and setting it.
[[nodiscard]] SamplerSound sound_of(const SamplerZone& zone, SoundSlot slot);
void set_sound(SamplerZone& zone, SoundSlot slot, const SamplerSound& sound);

// The A/B balance's gains (issue #17): equal power, A = cos(balance * pi/2),
// B = sin(balance * pi/2) (0.5: both -3 dB). A sound alone plays at 1.
struct BalanceGains {
    float a = 1.0f;
    float b = 0.0f;
};
[[nodiscard]] BalanceGains balance_gains(float balance, bool has_a, bool has_b) noexcept;
[[nodiscard]] inline BalanceGains balance_gains(const SamplerZone& zone) noexcept
{
    return balance_gains(zone.balance, has_sound(zone, SoundSlot::a), has_sound(zone, SoundSlot::b));
}

struct ProjectSnapshot {
    float master_gain = 1.0f; // linear gain on the engine's output
    SamplerZone zone;
};

} // namespace pun::engine
