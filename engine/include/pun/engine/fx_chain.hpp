// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACK FX chain of one track (issue #42, ADR 0060, 0077): up to 8
// effect slots, processed in place on the track's bus after the voices and
// the monitored input and before Level / Pan / MUTE (track_channel.hpp).
// The track compressor (ADR 0067, issue #47; track_compressor.hpp) follows
// the slots.
//
// Structure (which effect is in which slot) is a snapshot: every add,
// remove, replace, duplicate or move builds a new FxChainSnapshot on the
// control side and publishes it through a SnapshotExchange; the audio
// thread picks it up at the start of a block. Each effect is an FxUnit,
// made (with its two instances' state) off the audio thread when its slot
// is filled; snapshots share units, so an effect keeps its state across
// edits. Replaced snapshots (and with them removed units) are freed by the
// engine's housekeeping thread. The audio thread never allocates or frees.
//
// Settings (ON / OFF, Mix, the effect's parameters, the chain's BYPASS)
// are atomics on the unit / chain, read once per block and ramped: like the
// channel (0077), linear per frame over the fade time (EngineConfig::
// fx_fade_ms, 20 ms), landing exactly on the target.
//
// Per slot, the effect's output is blended with its input, linearly:
//   out = in * (1 - w) + effect(in) * w,  w = Mix when ON, 0 when OFF.
// (Linear, not equal power: an effect's output is correlated with its
// input, so a linear blend keeps the level through the middle.) A settled
// w of 1 is the effect's output exactly; a slot that is OFF and faded out
// is not processed at all (bit-exact pass-through), and is reset() when it
// is turned back on (it starts from silence and fades in).
//
// Phase-matched dry (issue #63): for an effect with a dry path
// (Effect::has_dry_path: its wet path shifts the phase), the dry side of
// the blend is
//   dry = in * (1 - m) + matched(in) * m,
// where matched(in) is the input through the effect's own phase shift
// (Effect::process_with_dry), so a partial Mix does not comb. m goes to 1
// while the slot is ON with a Mix above 0, and to 0 when it is OFF, at
// Mix 0 or removed, ramped like w (so where a unit starts and stops, the
// plain and the matched dry crossfade). A settled w of 1 runs no dry path;
// a settled w and m of 0 are the plain input exactly (bit-exact). Effects
// without a dry path keep the plain dry (m stays 0).
//
// BYPASS: the effects keep running on the bus (so their state stays warm),
// and the chain's output crossfades to its input; settled, the input is
// passed on exactly (bit-exact).
//
// Changes while playing, all click-free:
//   - add (and duplicate): the new slot fades in from 0 over the fade time;
//   - remove: the effect keeps running, fading out (its tail too) over the
//     fade time, then leaves;
//   - replace: the old effect fades out while the new one fades in right
//     after it in the chain;
//   - move (the order of the effects changes): a crossfade over the fade
//     time between the old order and the new one. Each unit has a second
//     instance of its effect: at the start of a move the second instance
//     copies the first's state (Effect::copy_state_from), the old order runs
//     on the first instances and the new order on the second, the outputs
//     are crossfaded linearly, and at the end the second instance is the
//     one in use. A move into an empty slot changes no order: nothing to do.
// While a change fades, a newer snapshot waits (at most the fade time);
// edits in between are coalesced into one change.
//
// A silent bus: the chain runs while its input has sound and for the
// longest tail (Effect::tail_frames) after; then it rests, and changes
// apply at once. An empty chain costs nothing.
//
// Per-effect meters (issue #62, ADR 0060): each running effect's output
// after its Mix (the slot's own output) adds to the unit's peak meter, one
// peak scan per running slot per block (during a move, the new order's).
// Not measured: an effect fading out of the chain, an OFF slot once faded
// out, the whole chain while it rests or is fully BYPASSed. take_meters()
// hands the peaks out per slot at the end of each meter window.
//
// COMP's KEY (issue #256, ADR 0300): the engine hands process() the key
// buffers of every track (FxKeys: each track's audio after its TRACK FX
// chain, this block's or, in a KEY cycle, the previous block's; a silent
// buffer for a track without sound). Before each call of a COMP whose KEY
// is another track, the chain hands it that track's buffer at the call's
// frame (Effect::set_key); during a move, both instances get it. A KEY on
// the chain's own track is SELF. key_sources() tells the engine which
// tracks this chain keys from, so it renders those first.
//
// GATE (issue #335, ADR 0368, 0383) has COMP's KEY, and DRY: the chain keeps
// a copy of its input while a GATE listens to it. A GATE is also run on a
// silent bus, where the rest of the chain sleeps: it follows its key and
// closes, so it is in the right state when sound comes back. So is a CHOP
// (issue #337, ADR 0369), which follows the grid; playing_step() is its step.
//
// Rate MOD (issue #302, ADR 0348): the engine hands process() the outputs
// of every modulator (FxRateSources). Before each call of a TREMOLO or an
// AUTOPAN, the chain hands it those of the slot's rate source
// (Effect::set_rate_source), also while it fades out of the chain.

#include <pun/engine/effect.hpp>
#include <pun/engine/mutex.hpp>
#include <pun/engine/snapshot_exchange.hpp>
#include <pun/engine/track_channel.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

// 8 slots (ADR 0245, issue #216; 4 before). An empty slot costs nothing on
// the audio thread: the chain runs only the units it holds.
inline constexpr std::size_t fx_slot_count = 8;
// Modulation sums per call of FxChain::process (issue #115).
inline constexpr std::size_t fx_mod_size = fx_slot_count * track_fx_mod_params;
static_assert(fx_slot_count == track_fx_mod_slots && effect_param_count + 1 == track_fx_mod_params &&
              track_fx_mix_param == effect_param_count);

// A linear ramp per frame, computed back from the target so it lands on it
// exactly (as TrackChannel's).
struct FxRamp {
    float value = 0.0f;
    float target = 0.0f;
    float step = 0.0f;
    std::uint32_t left = 0;

    void jump(float v) noexcept
    {
        value = v;
        target = v;
        step = 0.0f;
        left = 0;
    }
    // A ramp from where it is to `t` over `frames` (a new target only).
    void go(float t, std::uint32_t frames) noexcept;
    // The value at frame `i` of the coming block.
    [[nodiscard]] float at(std::uint32_t i) const noexcept
    {
        return i < left ? target - step * static_cast<float>(left - 1 - i) : target;
    }
    void advance(std::uint32_t frames) noexcept;
    [[nodiscard]] bool settled() const noexcept { return left == 0; }
};

// One effect in a slot.
struct FxUnit {
    explicit FxUnit(EffectType t); // off the audio thread: makes both instances

    const EffectType type;
    std::unique_ptr<Effect> instance[2];
    bool matched_dry = false; // the type has a phase-matched dry path (Effect::has_dry_path)

    // Any thread.
    std::atomic<bool> on{true};
    std::atomic<float> mix{1.0f}; // 0 (dry) .. 1 (wet); a new unit's is default_effect_mix (issues #217, #218)
    std::array<std::atomic<float>, effect_param_count> params{};
    std::atomic<std::uint8_t> rate_source{0}; // 0..15 (M1..M16): rate_mode MOD's (issue #302)

    // Audio thread.
    std::uint8_t live = 0;     // the instance in use
    bool running = false;      // processed this block (OFF and faded out: not)
    bool leaving = false;      // removed: fading out
    bool spare_in_new = false; // during a move: the new order runs instance[1 - live]
    FxRamp wet;                // w above (0 while leaving)
    FxRamp dry_match;          // m above: 0 the plain dry .. 1 the matched dry (issue #63)
    PeakMeter meter;           // its output after Mix, this meter window (issue #62)
};

// One slot's meter window (FxChain::take_meters).
struct FxSlotMeter {
    std::uint8_t slot = 0;
    float left = 0.0f;
    float right = 0.0f;
    bool open = false; // take_gr_meters: a GATE that is open (issue #335)
};

struct FxChainSnapshot {
    std::array<std::shared_ptr<FxUnit>, fx_slot_count> slots;
};

// Work buffers shared by every chain of an engine (the chains run one after
// the other on the audio thread). Sized off the audio thread.
class FxScratch {
public:
    void prepare(std::uint32_t max_block);
    [[nodiscard]] float* get(std::size_t i) noexcept { return data_.data() + i * max_block_; }

private:
    std::vector<float> data_;
    std::uint32_t max_block_ = 0;
};

struct FxSlotStatus {
    EffectType type = EffectType::none;
    bool on = false;
    float mix = 0.0f;
    EffectParams params{}; // the effect's parameters (issue #43)
    std::uint8_t rate_source = 0; // 0..15 (M1..M16): TREMOLO's and AUTOPAN's Rate MOD (issue #302)
};

struct FxChainStatus {
    std::array<FxSlotStatus, fx_slot_count> slots{};
    bool bypass = false;
};

// The keys a chain's COMPs and GATEs may read (issue #256, ADR 0300), for one call of
// FxChain::process. Made by the engine; nothing here is owned.
struct FxKeys {
    const float* const* left = nullptr;  // per track (`tracks` of them): its key, from frame 0 of the block
    const float* const* right = nullptr;
    std::size_t tracks = 0;
    const float* silence = nullptr;      // a silent buffer (a KEY past `tracks`)
    std::size_t self = 0;                // the chain's own track: a KEY on it is SELF
    std::uint32_t offset = 0;            // the call's first frame in the block (a modulated sub-block's)
};

// The modulators' outputs for one call of FxChain::process (issue #302):
// outputs[m * stride + k], 0..1 or rate_source_none, k counted in sub-blocks
// of rate_source_span frames from the call's first frame. Not owned.
struct FxRateSources {
    const float* outputs = nullptr;
    std::size_t stride = 0;
};

class FxChain {
public:
    // `seed` (issue #192): the chain's seed; each effect made for a slot is
    // seeded (Effect::seed) from it and the slot, so effects with random
    // sources (LO-FI) differ between tracks and slots and repeat exactly.
    explicit FxChain(std::size_t retire_capacity = 16, std::uint64_t seed = 0);
    ~FxChain();
    FxChain(const FxChain&) = delete;
    FxChain& operator=(const FxChain&) = delete;

    // Control side: any thread but the audio thread (a lock the audio
    // thread never takes). False (nothing done) for a slot out of range or
    // an invalid request.
    // Fills `slot` with a new effect of `type` (replacing what was there;
    // none removes it).
    bool set(std::size_t slot, EffectType type);
    // Empties `slot`. False if it is empty.
    bool remove(std::size_t slot);
    // A copy of the effect in `slot` (type, ON, Mix, parameters; its own
    // state) goes right after it; the effects after it move right into the
    // first empty slot. False if `slot` is empty or no slot after it is.
    bool duplicate(std::size_t slot);
    // MOVE ◀ ▶: swaps `slot` with its neighbour (direction -1 or +1, which
    // may be empty). False if `slot` is empty or the neighbour is outside.
    bool move(std::size_t slot, int direction);
    bool set_on(std::size_t slot, bool on);
    // Mix 0..1 (clamped); NaN refused.
    bool set_mix(std::size_t slot, float mix);
    // A parameter of the slot's effect; NaN refused.
    bool set_param(std::size_t slot, std::size_t index, float value);
    // Issue #302: the modulator (0..15) the slot's effect follows while its
    // rate_mode is MOD. False for one out of range or a type without a rate
    // source (effect_has_rate_source).
    bool set_rate_source(std::size_t slot, std::size_t modulator);
    void set_bypass(bool on) noexcept { bypass_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] bool bypassed() const noexcept { return bypass_.load(std::memory_order_relaxed); }
    // Any thread (issue #43): a scene launch. From the next block, every
    // effect in the chain is restart()ed (each decides what that means;
    // TREMOLO restarts its phase if its On Scene Launch is on).
    void restart() noexcept { restart_requests_.fetch_add(1, std::memory_order_relaxed); }
    // Audio thread (PANIC HOLD, issue #53): every effect's state (both
    // instances, leaving ones too) reset() at once: no tail, no memory.
    // A jump: the engine calls it while the bus is silenced.
    void reset_effects() noexcept;
    [[nodiscard]] FxChainStatus status() const;
    // The unit in `slot` (tests): its settings and instances.
    [[nodiscard]] std::shared_ptr<FxUnit> unit(std::size_t slot) const;

    // Control thread, never while process() runs (Engine::prepare):
    // prepares every effect for the rate, and makes the next block start
    // settled (no fades left over).
    void prepare(double sample_rate, std::uint32_t max_block, std::uint32_t fade_frames);
    // Housekeeping thread: frees replaced snapshots.
    std::size_t collect() { return exchange_.collect(); }

    // Audio thread: one block of the bus, in place. `has_input`: the bus
    // has sound this block (else it holds silence). `time`: the grid over
    // the block (issue #43), given to every effect at the block's start.
    // Returns true if the bus may hold sound after it (input, or an
    // effect's tail).
    // `mod` (issue #115, ADR 0143): modulation sums for this call, in 0..1,
    // fx_mod_size of them: mod[slot * track_fx_mod_params + p], p the
    // effect's parameter (0..7) or track_fx_mix_param (the Mix). Each is
    // added to the slot's base in its type's 0..1 (effect_mod_spec), clamped,
    // and mapped back before set_params() and the Mix ramp, so the effects
    // smooth it as any move. A sum of exactly 0, a parameter the type does
    // not modulate, and an effect fading out of the chain keep the base as
    // it is. The engine calls process() once per 32-frame sub-block for a
    // modulated track (nullptr: none).
    // `keys` (issue #256): the key buffers for COMPs keyed from another track
    // (nullptr: every KEY acts as SELF).
    // `sources` (issue #302): the modulators' outputs for Rate MOD (nullptr:
    // every source acts as an empty one).
    bool process(float* left, float* right, std::uint32_t frames, bool has_input, FxScratch& scratch,
                 const EffectTime& time = {}, const float* mod = nullptr, const FxKeys* keys = nullptr,
                 const FxRateSources* sources = nullptr) noexcept;

    // Audio thread, before process() (issue #256): the tracks this chain's
    // COMPs and GATEs key from, bit k for track k (KEY k + 1), its own included; over
    // the effects it runs now (ON, or still fading), a move's old order too.
    // A structure change it hasn't taken up yet counts from the block it
    // does.
    [[nodiscard]] std::uint32_t key_sources() const noexcept;

    // Audio thread, at the end of a meter window (issue #62): into `out`,
    // per slot of the current structure whose window had sound, its peak
    // per side; plus one 0 / 0 for a slot that had sound in the last window
    // posted and has none now (fallen silent, emptied, OFF, BYPASSed).
    // Starts the next window. Returns how many it wrote.
    std::size_t take_meters(std::array<FxSlotMeter, fx_slot_count>& out) noexcept;
    // Audio thread, at the end of a meter window (issue #255, ADR 0300): the
    // gain reduction of the slots whose effect has a GR meter (COMP, GATE,
    // Effect::take_gr_meter): per slot of the current structure that reduced
    // in the window, `left` its largest reduction and `right` the reduction
    // now (dB); plus one 0 / 0 for a slot that reduced in the last window
    // posted and doesn't now (stopped reducing, OFF and faded out, emptied,
    // replaced). `open`: a GATE that is open; a slot is also written when that
    // changed. Starts the next window. Returns how many it wrote.
    std::size_t take_gr_meters(std::array<FxSlotMeter, fx_slot_count>& out) noexcept;

    // Audio thread (issue #119, the readouts): the type in `slot` of the
    // current structure and the base of its parameter `param` (0..7, or
    // track_fx_mix_param: the Mix). False for an empty slot, and for the
    // Mix of a slot that is OFF (a Mix sum is not heard then).
    bool mod_base(std::size_t slot, std::size_t param, EffectType& type, float& value) const noexcept;

    // Any thread (issue #337), as of the last block: the step the CHOP in
    // `slot` plays, and the pattern it is in. None (-1) for any other slot,
    // and for a CHOP that is OFF.
    [[nodiscard]] FxPlayingStep playing_step(std::size_t slot) const noexcept;

    // Audio thread (tests): effects in the running order, with those
    // fading out; a move crossfade in progress.
    [[nodiscard]] std::size_t run_count() const noexcept { return run_count_; }
    [[nodiscard]] bool crossfading() const noexcept { return crossfading_; }

private:
    using Units = std::array<FxUnit*, fx_slot_count * 2>;

    void publish_locked();
    [[nodiscard]] std::shared_ptr<FxUnit> make_unit_locked(EffectType type, std::size_t slot) const;
    void begin_change(const FxChainSnapshot* old_snapshot, const FxChainSnapshot* new_snapshot) noexcept;
    void settle() noexcept;
    void end_block(std::uint32_t frames) noexcept;
    [[nodiscard]] bool wants_dry() const noexcept;
    void post_steps() noexcept;
    void give_key(Effect& e, EffectType type) const noexcept;
    void run_chain(float* left, float* right, std::uint32_t frames, FxScratch& scratch, bool metered) noexcept;
    void run_unit(FxUnit& u, bool newer, float* left, float* right, std::uint32_t frames, FxScratch& scratch) noexcept;
    void run_list(const Units& units, std::size_t count, bool newer, bool metered, float* left, float* right,
                  std::uint32_t frames, FxScratch& scratch) noexcept;
    [[nodiscard]] bool changing() const noexcept { return crossfading_ || leaving_count_ > 0; }

    // Control side.
    mutable Mutex mutex_;
    std::array<std::shared_ptr<FxUnit>, fx_slot_count> slots_;
    double rate_ = 0.0; // 0: not prepared
    std::uint32_t max_block_ = 0;
    const std::uint64_t seed_; // issue #192

    SnapshotExchange<FxChainSnapshot> exchange_;
    std::atomic<bool> bypass_{false};
    std::atomic<std::uint32_t> restart_requests_{0};

    // playing_step(), written by the audio thread: step + 1 (0: none) and the
    // pattern above it, in one word.
    std::array<std::atomic<std::uint32_t>, fx_slot_count> playing_steps_{};

    // Audio thread.
    bool steps_posted_ = false; // a slot of playing_steps_ is not none
    const FxChainSnapshot* held_ = nullptr; // the snapshot before the current one, while a change fades
    Units run_{};                            // the running order (new order during a move)
    std::size_t run_count_ = 0;
    Units old_{};                            // a move: the old order
    std::size_t old_count_ = 0;
    std::size_t leaving_count_ = 0;
    bool crossfading_ = false;
    FxRamp xfade_;                           // a move: 0 old order .. 1 new order
    FxRamp bypass_ramp_;                     // 0 effects .. 1 input
    std::uint32_t fade_frames_ = 960;
    std::uint64_t quiet_ = 0;                // frames of silent input since the last sound
    bool settle_next_ = false;               // after prepare()
    std::uint32_t restarts_seen_ = 0;        // restart_requests_ handled
    const FxKeys* keys_ = nullptr;           // this process() call's keys (issue #256)
    const float* dry_left_ = nullptr;        // ... its input (GATE's KEY DRY), or null
    const float* dry_right_ = nullptr;
    const FxRateSources* sources_ = nullptr; // ... and its modulators' outputs (issue #302)
    std::array<bool, fx_slot_count> slot_posted_sound_{}; // the slot's last meter window had sound (issue #62)
    std::array<bool, fx_slot_count> slot_posted_gr_{};    // ... its last GR window reduced (issue #255)
    std::array<bool, fx_slot_count> slot_posted_open_{};  // ... its GATE was open (issue #335)
};

} // namespace pun::engine
