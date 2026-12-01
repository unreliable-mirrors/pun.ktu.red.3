// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Multi-sample keymaps (issue #196, ADR 0223): a sound (A or B) that is a
// KEYMAP of up to 256 zones instead of one sample or an oscillator.
//
// Each zone (KeymapZone) has its own sample, a key range and a velocity
// range (both inclusive), a root key and fine tune, S / E and a loop with
// X-Fade (in the zone's source frames, like a sample sound's), gain (dB),
// pan, and a round-robin group (0: none). What stays per sound and applies
// to every zone: the AMP / FILTER / FM envelopes, the filter, FM, the
// direction and the A/B balance (the SamplerZone's).
//
// Playing (VoicePool): a note plays every zone whose key and velocity
// ranges hold it (velocity layers come from the ranges alone: no crossfades
// between layers in v1). Zones of one round-robin group that hold the note
// take turns: one of them plays per note, in zone order, by a counter per
// sound and group (deterministic, not random), reset on transport start so
// an export repeats. Each zone pitches from its own root through the pitch
// cache (per zone: only the keys it covers; PitchCache::set_keymap) or a
// live shifter, as a sample sound does; a VARISPEED zone (issue #261, ADR
// 0307) instead reads its sample at the pitch ratio, with no copies and no
// shifter, and GLIDE slides its rate. A note sounds at most
// max_note_zones zones per sound (the lowest-numbered ones).
//
// Not in a keymap: SPEED is 1 (no BARS / KEEP PITCH stretch, no SECONDS),
// SLICES and warp don't apply, and the tape is ignored (a zone with a keymap
// sound plays with the tape off, RESTART, no RESUME paths). GLIDE on a
// keymap sound plays each note fresh, unless every layer the note plays is
// a VARISPEED zone (or an oscillator): those slide.
//
// Keymap::make() builds the immutable keymap on the control side (it
// allocates): it clamps every zone, drops zones without a sample and those
// past max_zones, trims each zone's sample to its S..E (a copy only when S/E
// is not the whole sample), resolves its loop onto the trimmed frames, works
// out its gains, and precomputes the key x velocity table of zone lists, so
// a note's lookup on the audio thread is one table read.

#include <pun/engine/loop.hpp>
#include <pun/engine/sample.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

struct KeymapZone {
    static constexpr double min_gain_db = -96.0;
    static constexpr double max_gain_db = 24.0;
    static constexpr double max_fine_cents = 100.0;
    static constexpr std::uint32_t max_group = 65535;

    std::shared_ptr<const Sample> sample; // nullptr: the zone is dropped
    std::uint8_t key_lo = 0;              // MIDI notes, inclusive
    std::uint8_t key_hi = 127;
    std::uint8_t vel_lo = 1;              // MIDI velocities 1-127, inclusive
    std::uint8_t vel_hi = 127;
    std::uint8_t root_key = 60;           // the note that plays the sample at its own pitch
    double fine_tune_cents = 0.0;         // + raises the pitch (as SamplerZone's)
    std::int64_t start = 0;               // S, frames of the sample
    std::int64_t end = -1;                // E (one past the last); -1: the sample's end
    ZoneLoop loop;                        // in frames of the sample, clamped to S..E
    double gain_db = 0.0;
    double pan = 0.0;                     // -1 (left) .. +1 (right)
    std::uint32_t group = 0;              // round robin; 0: none
    // VARISPEED (issue #261, ADR 0307): the zone plays its sample at
    // 2^((key - root + fine) / 12) times its rate, like tape, through the
    // voice's resampler, instead of a pitch-cache copy or a live shifter.
    // The loop scales with it (a loop of whole periods at the root is whole
    // at every key); a note's length changes with its pitch.
    bool varispeed = false;

    // The sample compares by pointer (set_state.hpp compares the audio).
    friend bool operator==(const KeymapZone&, const KeymapZone&) = default;
};

// Pulls a zone's values into range: the ranges ordered (lo <= hi), keys and
// the root to 0-127, velocities to 1-127, S / E inside the sample (E > S),
// the loop's points and X-Fade as a sample sound's, gain and fine tune to
// their ranges, pan to -1..1 (NaN: the defaults).
void clamp_keymap_zone(KeymapZone& zone) noexcept;

// The pan law: unity at the centre, the far side cut linearly (a balance),
// times the gain: out_l = g x min(1, 1 - pan), out_r = g x min(1, 1 + pan).
struct KeymapGains {
    float left = 1.0f;
    float right = 1.0f;
};
[[nodiscard]] KeymapGains keymap_gains(double gain_db, double pan) noexcept;

// MIDI velocity (1-127) of an engine velocity (0-1).
[[nodiscard]] std::uint8_t keymap_velocity(float velocity) noexcept;

class Keymap {
public:
    static constexpr std::size_t max_zones = 256;
    static constexpr std::size_t max_note_zones = 32;

    // Control side (allocates). nullptr when no zone is left.
    [[nodiscard]] static std::shared_ptr<const Keymap> make(std::vector<KeymapZone> zones);

    // The zones as clamped (what a set saves).
    [[nodiscard]] std::span<const KeymapZone> zones() const noexcept { return zones_; }
    [[nodiscard]] std::size_t size() const noexcept { return zones_.size(); }

    // What zone k plays: its sample trimmed to S..E (the sample itself when
    // S/E is all of it), its loop on those frames, its gains, its group as a
    // dense index (0: none, 1 .. group_count()).
    [[nodiscard]] const Sample* playable(std::size_t k) const noexcept { return play_[k].sample.get(); }
    [[nodiscard]] const std::shared_ptr<const Sample>& playable_ptr(std::size_t k) const noexcept
    {
        return play_[k].sample;
    }
    [[nodiscard]] const LoopPoints& loop(std::size_t k) const noexcept { return play_[k].loop; }
    [[nodiscard]] KeymapGains gains(std::size_t k) const noexcept { return play_[k].gains; }
    [[nodiscard]] std::uint16_t group_index(std::size_t k) const noexcept { return play_[k].group; }
    [[nodiscard]] std::size_t group_count() const noexcept { return group_count_; }
    // Issue #261: zone k is VARISPEED (no pitch-cache copies).
    [[nodiscard]] bool varispeed(std::size_t k) const noexcept { return zones_[k].varispeed; }

    // Audio thread: the zones (ascending) whose ranges hold `key` at MIDI
    // velocity `velocity` (1-127; 0 reads as 1).
    [[nodiscard]] std::span<const std::uint16_t> cell(std::uint8_t key, std::uint8_t velocity) const noexcept
    {
        const Cell& c = cells_[(static_cast<std::size_t>(key & 127) << 7) | (velocity == 0 ? 1u : velocity & 127u)];
        return {lists_.data() + c.offset, c.count};
    }
    // The zones whose key range holds `key`, at any velocity (the pitch
    // cache's played and requested keys).
    [[nodiscard]] std::span<const std::uint16_t> on_key(std::uint8_t key) const noexcept
    {
        const Cell& c = keys_[key & 127];
        return {lists_.data() + c.offset, c.count};
    }

    Keymap(const Keymap&) = delete;
    Keymap& operator=(const Keymap&) = delete;

private:
    Keymap() = default;
    struct Play {
        std::shared_ptr<const Sample> sample;
        LoopPoints loop;
        KeymapGains gains;
        std::uint16_t group = 0;
    };
    struct Cell {
        std::uint32_t offset = 0;
        std::uint32_t count = 0;
    };
    std::vector<KeymapZone> zones_;
    std::vector<Play> play_;
    std::size_t group_count_ = 0;
    std::vector<Cell> cells_; // 128 keys x 128 velocities
    std::array<Cell, 128> keys_{};
    std::vector<std::uint16_t> lists_; // every distinct zone list, end to end
};

} // namespace pun::engine
