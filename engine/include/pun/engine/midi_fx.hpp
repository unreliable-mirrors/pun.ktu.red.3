#pragma once

// MIDI FX (issue #54, ADR 0059): a chain of up to 4 MIDI effects per track,
// between the track's note input (live notes and clip notes alike) and its
// instrument. The played-notes buffer, + ADD LAST and REC keep the notes as
// played, before the chain (the engine records them before it routes them).
//
// The effect interface (MidiEffect) is event driven and sample accurate:
//   - note(): a note comes in at `time.now` (engine sample time); the effect
//     emits what is due now into a fixed-capacity output buffer
//     (MidiNoteOut, preallocated) and keeps anything for later (an arp step,
//     a strum) in its own scheduler state;
//   - next_due(): the sample time of the earliest event it holds for later;
//   - advance(): emits what has fallen due by `time.now`.
// The engine splits its render at every chain's next_due(), as it does at
// commands and clip notes, so a scheduled event sounds at its exact frame at
// any block size. MidiFxTime carries the grid (beat position, the beat's
// length in frames, frames to the next beat) for grid-synced effects.
//
// Structure (which effect is in which slot) is a snapshot, as in the TRACK
// FX chain (0078): every add, remove, replace, duplicate or move builds a
// new MidiFxChainSnapshot on the control side and publishes it through a
// SnapshotExchange. Each effect is a MidiFxUnit, made off the audio thread
// when its slot is filled. ON / OFF, the parameters and BYPASS are atomics;
// any change bumps a counter, and the audio thread looks at the chain again
// at the start of the next block (one relaxed load per track per block when
// nothing changed).
//
// The running chain is the ON effects in slot order, or none under BYPASS
// (or with no effect ON): then notes go straight to the instrument, exactly
// as with no chain.
//
// Note-off bookkeeping: the chain counts the notes held at every boundary
// (its input, between effects, its output). When the running chain changes
// (add, remove, replace, ON / OFF, move, BYPASS), from the first effect that
// differs on:
//   1. every note held at the old output gets its note off at the
//      instrument (so removing an effect ends the notes it holds);
//   2. the old effects from there on are reset() (pending events dropped),
//      and so are the new ones;
//   3. the notes held going into that point (keys still down, clip notes
//      still sounding, an earlier effect's output) are fed into the new
//      chain from there, so they sound through it.
// Every note the chain emits gets its note off, through every change, PANIC
// (panic(): everything dropped, the engine releases the voices) and
// prepare().

#include <pun/engine/mutex.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

namespace pun::engine {

inline constexpr std::size_t midi_fx_slot_count = 4;
inline constexpr std::size_t midi_fx_param_count = 8;
// Notes one effect may emit in one call (note() or advance()); more are dropped.
inline constexpr std::size_t midi_fx_out_capacity = 128;
inline constexpr std::int64_t midi_fx_never = std::numeric_limits<std::int64_t>::max();

// The effect types. The arpeggiator, chorder and offset come with their own
// issues; pass_through is the test effect.
enum class MidiFxType : std::uint8_t { none, pass_through };

[[nodiscard]] constexpr bool valid_midi_fx_type(MidiFxType t) noexcept { return t == MidiFxType::pass_through; }

struct MidiNote {
    std::uint8_t pitch = 0;
    float velocity = 0.0f; // 0..1 (a note off's is 0)
    bool on = false;
};

// A parameter set; what each value means belongs to the type.
struct MidiFxParams {
    std::array<float, midi_fx_param_count> values{};
};

// Where the note or the advance falls (the clock at `now`).
struct MidiFxTime {
    std::int64_t now = 0;               // engine sample time
    double sample_rate = 48000.0;
    double grid_beat = 0.0;             // the bar grid's beat position at `now` (runs whether or not the transport plays)
    double beat_frames = 24000.0;       // the length of the beat in progress, in frames
    std::int64_t frames_to_next_beat = 0; // from `now` to the grid's next beat boundary (0: `now` is one)
    std::int64_t next_beat = 0;         // that boundary's index
    std::uint32_t beats_per_bar = 4;
    double tempo_bpm = 120.0;
    bool playing = false;               // the transport
    double song_beat = 0.0;             // the transport's beat position (while playing)
};

// A fixed-capacity output buffer (no allocation once made).
class MidiNoteOut {
public:
    // False (the note dropped, and counted) when full.
    bool push(const MidiNote& n) noexcept
    {
        if (size_ == notes_.size()) {
            ++dropped_;
            return false;
        }
        notes_[size_++] = n;
        return true;
    }
    void clear() noexcept { size_ = 0; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] const MidiNote& operator[](std::size_t i) const noexcept { return notes_[i]; }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

private:
    std::array<MidiNote, midi_fx_out_capacity> notes_{};
    std::size_t size_ = 0;
    std::uint64_t dropped_ = 0;
};

class MidiEffect {
public:
    virtual ~MidiEffect() = default;
    // Off the audio thread; may allocate.
    virtual void prepare(double /*sample_rate*/) {}
    // The rest: audio thread, no allocation, no locks.
    // Forget everything: held notes, pending events, latch. Emits nothing
    // (the chain ends the notes the effect sent).
    virtual void reset() noexcept = 0;
    // PANIC (ADR 0094): drop held notes, latch off. Emits nothing.
    virtual void panic() noexcept { reset(); }
    // At the start of a block where the settings may have changed.
    virtual void set_params(const MidiFxParams& /*params*/) noexcept {}
    // A note in at time.now; what is due now goes into `out`.
    virtual void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept = 0;
    // Emits what has fallen due by time.now.
    virtual void advance(const MidiFxTime& /*time*/, MidiNoteOut& /*out*/) noexcept {}
    // The sample time of the earliest event held for later (midi_fx_never: none).
    [[nodiscard]] virtual std::int64_t next_due() const noexcept { return midi_fx_never; }
};

// The test effect: each note out as it came in, transposed by `transpose`
// semitones (rounded; a note pushed outside 0..127 is dropped), and `delay`
// grid beats later (0: at once; else scheduled, `delay` x the beat's length
// in frames after it came in). A note off goes out at the pitch its note on
// went out at, never before it. Defaults (0, 0): each note out at once,
// unchanged.
class PassThroughMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t { transpose = 0, delay = 1 };
    static constexpr std::size_t pending_capacity = 256;

    PassThroughMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void panic() noexcept override
    {
        ++panics_;
        reset();
    }
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return next_due_; }

    // Tests: notes taken in since made, PANICs, notes waiting.
    [[nodiscard]] std::uint64_t received() const noexcept { return received_; }
    [[nodiscard]] std::uint64_t panics() const noexcept { return panics_; }
    [[nodiscard]] std::size_t pending() const noexcept { return pending_count_; }

private:
    struct Pending {
        std::int64_t due = 0;
        std::uint64_t order = 0;
        MidiNote note;
    };
    void update_next() noexcept;

    int transpose_ = 0;
    double delay_beats_ = 0.0;
    std::array<std::int16_t, 128> sent_{};     // per input pitch: the pitch its note on went out at, -1: none
    std::array<std::uint8_t, 128> sent_count_{}; // ... and how many of its note ons are out (or waiting)
    std::array<std::int64_t, 128> on_due_{};   // ... and when
    std::array<Pending, pending_capacity> pending_{};
    std::size_t pending_count_ = 0;
    std::uint64_t order_ = 0;
    std::int64_t next_due_ = midi_fx_never;
    std::uint64_t received_ = 0;
    std::uint64_t panics_ = 0;
};

// Off the audio thread. nullptr for none / an unknown type.
[[nodiscard]] std::unique_ptr<MidiEffect> make_midi_effect(MidiFxType type);
[[nodiscard]] MidiFxParams default_midi_fx_params(MidiFxType type) noexcept;

// One effect in a slot.
struct MidiFxUnit {
    explicit MidiFxUnit(MidiFxType t); // off the audio thread

    const MidiFxType type;
    std::unique_ptr<MidiEffect> effect;
    // Any thread (followed by a bump of the chain's change counter).
    std::atomic<bool> on{true};
    std::array<std::atomic<float>, midi_fx_param_count> params{};
};

struct MidiFxChainSnapshot {
    std::array<std::shared_ptr<MidiFxUnit>, midi_fx_slot_count> slots;
};

struct MidiFxSlotStatus {
    MidiFxType type = MidiFxType::none;
    bool on = false;
    MidiFxParams params{};
};

struct MidiFxChainStatus {
    std::array<MidiFxSlotStatus, midi_fx_slot_count> slots{};
    bool bypass = false;
};

// Where the chain's output goes (the track's instrument).
class MidiNoteSink {
public:
    virtual void midi_fx_out(const MidiNote& note, std::int64_t now) noexcept = 0;

protected:
    ~MidiNoteSink() = default;
};

class MidiFxChain {
public:
    explicit MidiFxChain(std::size_t retire_capacity = 16);
    ~MidiFxChain();
    MidiFxChain(const MidiFxChain&) = delete;
    MidiFxChain& operator=(const MidiFxChain&) = delete;

    // Control side: any thread but the audio thread (a lock the audio
    // thread never takes). False (nothing done) for a slot out of range or
    // an invalid request. As FxChain (0078):
    // Fills `slot` with a new effect of `type` (replacing what was there;
    // none empties it). A new effect is ON.
    bool set(std::size_t slot, MidiFxType type);
    bool remove(std::size_t slot);
    // A copy (type, ON, parameters; its own state) right after `slot`; the
    // effects after it move right into the first empty slot. False if
    // `slot` is empty or no slot after it is.
    bool duplicate(std::size_t slot);
    // MOVE: swaps `slot` with its neighbour (direction -1 or +1).
    bool move(std::size_t slot, int direction);
    bool set_on(std::size_t slot, bool on);
    // NaN refused.
    bool set_param(std::size_t slot, std::size_t index, float value);
    void set_bypass(bool on) noexcept;
    [[nodiscard]] bool bypassed() const noexcept { return bypass_.load(std::memory_order_relaxed); }
    [[nodiscard]] MidiFxChainStatus status() const;
    [[nodiscard]] std::shared_ptr<MidiFxUnit> unit(std::size_t slot) const;

    // Control thread, never while the audio thread uses the chain
    // (Engine::prepare): prepares every effect for the rate and forgets
    // every held note (the voices are reset too); the next sync() rebuilds
    // the running chain.
    void prepare(double sample_rate);
    // Housekeeping thread: frees replaced snapshots.
    std::size_t collect() { return exchange_.collect(); }

    // Audio thread.
    // At a block's start: takes up a change (see the top of this file).
    void sync(const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // A note into the chain at time.now.
    void note(const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // Every effect's events due by time.now, in chain order.
    void advance(const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // The earliest pending event of the running chain (midi_fx_never: none).
    [[nodiscard]] std::int64_t next_due() const noexcept;
    // PANIC: every effect's panic(), every held note forgotten (no note
    // offs: the engine releases every voice).
    void panic() noexcept;
    // Effects running (0: notes go straight through).
    [[nodiscard]] std::size_t running() const noexcept { return count_; }
    // Notes held at a boundary (0: the input, running(): the output), per
    // pitch and in all (tests).
    [[nodiscard]] std::uint32_t held(std::size_t boundary, std::uint8_t pitch) const noexcept
    {
        return boundary <= midi_fx_slot_count && pitch < 128 ? held_[boundary].count[pitch] : 0u;
    }
    [[nodiscard]] std::uint32_t held_total(std::size_t boundary) const noexcept
    {
        return boundary <= midi_fx_slot_count ? held_[boundary].total : 0u;
    }
    // Notes the effects emitted beyond their output buffer (diagnostics).
    [[nodiscard]] std::uint64_t dropped() const noexcept;

private:
    struct Held {
        std::array<std::uint8_t, 128> count{};
        std::array<float, 128> velocity{};
        std::uint32_t total = 0;
        void clear() noexcept
        {
            count.fill(0);
            total = 0;
        }
    };
    using Units = std::array<MidiFxUnit*, midi_fx_slot_count>;

    void publish_locked();
    void changed() noexcept { changes_.fetch_add(1, std::memory_order_release); }
    [[nodiscard]] std::shared_ptr<MidiFxUnit> make_unit_locked(MidiFxType type) const;
    // Counts `n` at `boundary`, then delivers it there.
    void accept(std::size_t boundary, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // Into the effect at `level` (level == count_: out to the sink).
    void deliver(std::size_t level, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    void drain(std::size_t level, const MidiFxTime& time, MidiNoteSink& sink) noexcept;

    // Control side.
    mutable Mutex mutex_;
    std::array<std::shared_ptr<MidiFxUnit>, midi_fx_slot_count> slots_;
    double rate_ = 0.0; // 0: not prepared

    SnapshotExchange<MidiFxChainSnapshot> exchange_;
    std::atomic<bool> bypass_{false};
    std::atomic<std::uint32_t> changes_{0};

    // Audio thread.
    std::uint32_t seen_ = 0;          // changes_ taken up
    bool resync_ = true;              // look again at the next sync() (prepare(), a retire that waited)
    const MidiFxChainSnapshot* retiring_ = nullptr; // replaced, waiting for room in the retire queue
    Units run_{};                     // the running chain
    std::size_t count_ = 0;
    std::array<Held, midi_fx_slot_count + 1> held_{};
    std::array<MidiNoteOut, midi_fx_slot_count> out_{};
};

} // namespace pun::engine
