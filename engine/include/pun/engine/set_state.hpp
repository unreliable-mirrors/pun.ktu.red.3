#pragma once

// A set's state (issue #135, ADR 0166): everything that changes what plays
// or how it sounds, as plain values, for saving and opening sets. The
// engine hands one out (Engine::capture_set) and takes one in
// (Engine::restore_set); platform/ reads and writes it as a .punset file
// (SetFile). No I/O and no JUCE here (ADR 0001).
//
// One section per domain, in the struct and in set.json alike:
//   transport   the tempo and metre (issue #135)
//   tracks      each track's sounds A and B and its zone settings (issue #136)
// Later issues add theirs next to it (#137 the mixer and FX, #138 clips and
// scenes, #139 the modulators). Each section has its defaults (an empty
// set) and its ranges; clamp_set_state() pulls every value into range, as a
// value from MIDI would be.
//
// Samples are held as the engine's immutable samples (shared, ADR 0003): a
// capture copies pointers, not audio. Only what the player set is held;
// what the engine derives from it (the shaped render, its readouts, the
// detected root, the pitch caches) is worked out again on restore, off the
// audio thread, through the normal publish path.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/voice_filter.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

// set.json's "format": the newest this build writes and reads.
inline constexpr int set_format = 1;

// The tempo range a set holds: the top bar's (ADR 0070).
inline constexpr double set_tempo_min_bpm = 20.0;
inline constexpr double set_tempo_max_bpm = 300.0;
// The metre: beats per bar, and the note value of a beat (a power of two).
inline constexpr std::uint32_t set_beats_per_bar_min = 1;
inline constexpr std::uint32_t set_beats_per_bar_max = 16;
inline constexpr std::uint32_t set_beat_unit_min = 1;
inline constexpr std::uint32_t set_beat_unit_max = 16;

struct SetTransport {
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t beat_unit = 4;

    bool operator==(const SetTransport&) const = default;
};

// The most tracks a set holds (more are dropped by clamp_set_state; an
// engine with fewer tracks ignores the rest on restore).
inline constexpr std::size_t set_tracks_max = 256;
// The fine tune a set's root holds, in cents either way.
inline constexpr double set_fine_tune_max_cents = 100.0;

// True if both are the same audio: the same sample, or equal rates,
// channels and bits (nullptr only equals nullptr).
[[nodiscard]] bool same_audio(const std::shared_ptr<const Sample>& a, const std::shared_ptr<const Sample>& b) noexcept;

// One of a track's sounds, A or B (SamplerZone's fields for A, SamplerSound
// for B), as the player set it.
struct SetSound {
    // The audio: with `shaped`, the source (kept whole; S/E and the time
    // apply to it); else the sample, played as given. nullptr: no sound.
    std::shared_ptr<const Sample> audio;
    bool shaped = false;
    SoundShape shape; // S/E, time mode and speed (with `shaped`)
    ZoneLoop loop;    // the loop and its X-Fade
    // The root as given: an unshaped sound plays from it; a shaped one
    // until its key is detected (the detected root itself is derived: the
    // analysis runs again on restore).
    std::uint8_t root_key = 60;
    double fine_tune_cents = 0.0;
    // A root set by hand (shaped sounds only; Engine::set_root): wins over
    // the detection. `hand_pitch` (a fractional note) was set at the
    // varispeed `hand_semitones`; the root moves with the varispeed from
    // there. Without it both keep their defaults.
    bool root_by_hand = false;
    double hand_pitch = 60.0;
    double hand_semitones = 0.0;

    // The audio compares by content (same_audio), the rest by value.
    friend bool operator==(const SetSound& x, const SetSound& y) noexcept
    {
        return same_audio(x.audio, y.audio) && x.shaped == y.shaped && x.shape == y.shape && x.loop == y.loop &&
               x.root_key == y.root_key && x.fine_tune_cents == y.fine_tune_cents &&
               x.root_by_hand == y.root_by_hand && x.hand_pitch == y.hand_pitch &&
               x.hand_semitones == y.hand_semitones;
    }
};

// A track's instrument: its sounds and the zone's settings that apply to
// both (SamplerZone).
struct SetTrack {
    SetSound a;
    SetSound b;
    AmpEnvelopeSettings amp;
    FilterSettings filter;
    ResamplerKind resampler = ResamplerKind::sinc;
    bool may_play_uncached = true;
    PlayDirection direction = PlayDirection::forward;
    TapeLength tape;
    int b_offset_semitones = 0;
    float balance = 0.5f;

    bool operator==(const SetTrack&) const = default;
    [[nodiscard]] bool empty() const noexcept { return *this == SetTrack{}; }
};

struct SetState {
    SetTransport transport;
    // Track 1 first. A track past the end is an empty track (SetTrack{}):
    // capture_set leaves trailing empty tracks out.
    std::vector<SetTrack> tracks;

    // Missing tracks compare as empty ones.
    friend bool operator==(const SetState& x, const SetState& y) noexcept
    {
        if (!(x.transport == y.transport)) {
            return false;
        }
        const std::size_t n = x.tracks.size() > y.tracks.size() ? x.tracks.size() : y.tracks.size();
        static const SetTrack empty_track{};
        for (std::size_t i = 0; i < n; ++i) {
            const SetTrack& a = i < x.tracks.size() ? x.tracks[i] : empty_track;
            const SetTrack& b = i < y.tracks.size() ? y.tracks[i] : empty_track;
            if (!(a == b)) {
                return false;
            }
        }
        return true;
    }
};

// Pulls every value into its range (NaN becomes the default; a beat unit
// becomes the power of two at or below it). A sound without audio is
// empty (its other fields to their defaults); a root by hand needs a
// shaped sound.
void clamp_set_state(SetState& state) noexcept;
void clamp_set_track(SetTrack& track) noexcept;

// The zone a track's set state publishes (SamplerZone: A's fields, b), and
// the set state of a zone as given (root by hand left out: it lives in the
// engine, not the zone).
[[nodiscard]] SamplerZone zone_of(const SetTrack& track);
[[nodiscard]] SetTrack set_track_of(const SamplerZone& zone);

} // namespace pun::engine
