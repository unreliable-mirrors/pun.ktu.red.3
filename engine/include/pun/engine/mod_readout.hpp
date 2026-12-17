// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Modulation readouts (issue #119, ADR 0135, 0147): what the UI draws of the
// modulation matrix, published by the audio thread and polled by the UI
// once per frame.
//
// - ModReadout: one consistent snapshot, taken at the end of an engine block
//   (its last 32-frame sub-block): every modulator's output (the traces),
//   and per assignment, in the audio thread's bank order, the target's base
//   and effective value in its 0..1, and the range that assignment alone can
//   swing it over (the brackets of ADR 0064: a range bracket per modulator
//   plus a line for the current value).
// - ModReadoutBuffer: a triple buffer. The audio thread fills the back
//   buffer and swaps it in with one atomic exchange; the reader swaps the
//   newest in for itself the same way. No locks, no waiting, no allocation
//   after construction; a snapshot is never torn. One writer, one reader.
// - mod_target_spec / mod_display_value: a 0..1 value of any address in the
//   parameter's own units, with the type-dependent specs of TRACK FX, MIDI
//   FX (the effect type in the slot) and modulator settings (the target
//   modulator's type).

#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace pun::engine {

// How often the audio thread publishes at most: every block that ends at
// least this long after the last publish (4 ms: every second block at 128
// frames / 48 kHz, every block from 192 frames). A UI frame (8-17 ms) always
// sees a new one.
inline constexpr double mod_readout_interval_ms = 4.0;

struct ModulatorReadout {
    ModType type = ModType::none;
    bool on = false;
    bool sounding = false; // on, and of a type that runs: its assignments add (else the brackets are dashed)
    float output = 0.0f;   // 0..1 in the last sub-block (as Engine::modulator_output)
    int step = -1;         // STEP: the playing step (as Engine::modulator_step); -1 otherwise
    // The synced length playing (issue #300, ADR 0345): the index of the
    // LFO's division, STEP's length or RANDOM's division
    // (modulator_length_setting), as modulated, a change counting from the
    // line it lands on; -1 for the other types.
    int length = -1;
};

struct ModAssignmentReadout {
    ModAddress target{};   // as assigned
    ModAddress resolved{}; // where it acts in this block: SEL's track replaced by the selected one (ADR 0146)
    std::uint8_t modulator = 0;
    // The type in the resolved target's slot, for mod_target_spec: the
    // EffectType (TRACK FX), MidiFxType (MIDI FX) or the target modulator's
    // ModType (modulator settings); master_level_mod_kind for the master
    // Level; sound_cutoff_key_kind for a sound's Cutoff in KEY (issue #440); 0
    // for the other domains.
    std::uint8_t kind = 0;
    bool follow_selected = false;
    float from = 0.0f; // the range, as assigned (ADR 0188)
    float to = 0.0f;
    // The target is a continuous parameter in this block (the track exists,
    // the sound has a zone, the slot's type moves that index, a TRACK FX Mix
    // is ON). False: ignored, it adds nothing; base, lo, hi and value are 0.
    bool active = false;
    // The rest in the target's 0..1 (mod_target_spec gives the units):
    float base = 0.0f;  // the player's value
    // The range this assignment alone swings the base over (ADR 0188): base
    // + min(FROM, TO) .. base + max(FROM, TO), clamped to 0..1. lo_clipped /
    // hi_clipped: the unclamped range passes 0 / 1 (the bracket stops at the
    // edge, â–²MAX).
    float lo = 0.0f;
    float hi = 0.0f;
    bool lo_clipped = false;
    bool hi_clipped = false;
    float contribution = 0.0f; // FROM + v x (TO - FROM) in the last sub-block (0 when its modulator does not sound)
    // The target's effective value in the last sub-block: clamp(base + the
    // sum of every assignment on it, 0, 1). Equal for every assignment on
    // one resolved target. A modulator setting hears it from the next
    // sub-block (ADR 0145). A synced length (issue #300): where the sum puts
    // it, not rounded to an entry; ModulatorReadout::length is what plays.
    float value = 0.0f;
};

struct ModReadout {
    std::uint64_t serial = 0;          // publishes since the engine was made (0: none yet)
    std::int64_t sample_time = 0;      // the engine's sample time at the end of the block it was taken in
    std::uint32_t block_frames = 0;    // that block's frames
    std::uint32_t selected = 0;        // the selected track in that block (SEL)
    std::uint32_t scene = 0;           // SCENE modulators' current scene at its end (a SceneId; 0: none; issue #258)
    std::array<ModulatorReadout, modulator_count> modulators{};
    std::uint32_t count = 0;           // assignments
    std::array<ModAssignmentReadout, mod_assignment_capacity> assignments{};

    [[nodiscard]] std::span<const ModAssignmentReadout> list() const noexcept { return {assignments.data(), count}; }
};

// One writer (the audio thread), one reader (the UI thread).
class ModReadoutBuffer {
public:
    ModReadoutBuffer(); // allocates the three snapshots

    // Writer: the snapshot to fill (what it held two publishes ago), then
    // publish() it.
    [[nodiscard]] ModReadout& back() noexcept { return (*buffers_)[back_]; }
    void publish() noexcept;
    // Reader: the newest snapshot published; it stays valid and unchanged
    // until the reader's next read().
    [[nodiscard]] const ModReadout& read() noexcept;

private:
    static constexpr std::uint8_t fresh = 4; // the middle buffer is newer than the reader's
    std::unique_ptr<std::array<ModReadout, 3>> buffers_;
    std::atomic<std::uint8_t> middle_{1};
    std::uint8_t back_ = 0;  // writer
    std::uint8_t front_ = 2; // reader
};

// The `kind` of the master Level (ADR 0381): 0 for its own range, else the
// range a set from before ADR 0372 modulates it by (old_master_level_spec),
// 1 + its top in tenths of a dB.
[[nodiscard]] std::uint8_t master_level_mod_kind(bool old_range, float level_db) noexcept;

// The range and curve of the parameter at `address` in its own units, with
// `kind` the type in its slot (ModAssignmentReadout::kind: an EffectType for
// TRACK FX, with fx_mix_spec for the Mix; a MidiFxType for MIDI FX; the
// target modulator's ModType for modulator settings; master_level_mod_kind
// for the master Level; ignored elsewhere);
// nullptr when the address is not a continuous parameter there.
[[nodiscard]] const ModParamSpec* mod_target_spec(const ModAddress& address, std::uint8_t kind) noexcept;
// A 0..1 value of `address` in the parameter's units (mod_from_unit of
// mod_target_spec: dB for Level, Hz, ms, ...; a db curve's 0 is -inf); NaN
// when there is no spec.
[[nodiscard]] float mod_display_value(const ModAddress& address, std::uint8_t kind, float unit) noexcept;

} // namespace pun::engine
