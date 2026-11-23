#pragma once

// Audio effects for the TRACK FX chain (issue #42, ADR 0060): the interface
// every effect type implements, the effect types, and the pass-through test
// effect. The chain that runs them is fx_chain.hpp.
//
// Threads:
//   - prepare() runs off the audio thread (it may allocate the effect's
//     state, sized for the rate and the largest block);
//   - everything else is audio-thread code and follows the real-time rules
//     (ADR 0003): no allocation, locks, I/O or waiting, bounded work.
//
// Per block the chain calls set_params() with the effect's parameter set
// (read once at block start: where modulation, ADR 0064, will add to it),
// then process() on the track's bus, in place. An effect smooths its own
// parameter moves. tail_frames() says how long the effect keeps sounding
// after its input falls silent, so the chain knows when it may stop
// running it on a silent bus.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace pun::engine {

// The parameters of one effect, by index; what each index means is the
// type's (see default_effect_params). Continuous values, set any thread.
inline constexpr std::size_t effect_param_count = 8;
struct EffectParams {
    std::array<float, effect_param_count> values{};
};

enum class EffectType : std::uint8_t {
    none = 0,          // an empty slot
    pass_through = 1,  // the test effect (below)
    tremolo = 2,       // issue #43 (TremoloEffect below)
    // Next issues: distortion, bitcrusher, filter (ADR 0060).
};

// The bar grid's time over one block (issue #43, ADR 0061: the grid is the
// one source of musical time, and runs while the transport is stopped).
// Synced effects follow it, so they stay phase-locked to the bar.
struct EffectTime {
    double beat_position = 0.0;   // grid beat at the block's first frame
    double beats_per_frame = 0.0; // grid beats per frame over the block
};

[[nodiscard]] bool valid_effect_type(EffectType type) noexcept;
[[nodiscard]] const char* effect_type_name(EffectType type) noexcept;
// A new effect's parameters.
[[nodiscard]] EffectParams default_effect_params(EffectType type) noexcept;

class Effect {
public:
    // tail_frames(): the effect may sound for ever after its input stops
    // (the chain runs it on every block).
    static constexpr std::uint32_t endless_tail = 0xFFFFFFFFu;

    virtual ~Effect() = default;

    // Off the audio thread, never while process() runs. Sizes the state
    // for `sample_rate` and blocks of up to `max_block` frames, and resets.
    virtual void prepare(double sample_rate, std::uint32_t max_block) = 0;

    // Audio thread. Clears the state (silence, phases to their start).
    virtual void reset() noexcept = 0;
    // Audio thread, once per block before process().
    virtual void set_params(const EffectParams& params) noexcept = 0;
    // Audio thread, once per block before process() (and before restart()):
    // the grid's time for this block. Effects that don't sync ignore it.
    virtual void set_time(const EffectTime& /*time*/) noexcept {}
    // Audio thread: a scene launch (ADR 0060's On Scene Launch). An effect
    // with a phase may restart it from the current block's start; others
    // ignore it.
    virtual void restart() noexcept {}
    // Audio thread: `frames` (<= max_block) frames, in place.
    virtual void process(float* left, float* right, std::uint32_t frames) noexcept = 0;
    // Audio thread: frames the output may still sound after the input falls
    // silent (0: silence in, silence out), or endless_tail.
    [[nodiscard]] virtual std::uint32_t tail_frames() const noexcept = 0;
    // Audio thread: takes the state of `other`, an instance of the same type
    // prepared the same way (a move crossfade starts the second instance
    // from where the first one is).
    virtual void copy_state_from(const Effect& other) noexcept = 0;
};

// Off the audio thread: a new, unprepared effect of `type` (nullptr for
// none or an unknown type).
[[nodiscard]] std::unique_ptr<Effect> make_effect(EffectType type);

// The test effect (EffectType::pass_through). With its default parameters it
// leaves the signal exactly as it is (bit-exact). Parameters:
//   0 gain   (default 1)  out = in * gain + offset
//   1 offset (default 0)  a DC added after the gain (tells orders apart)
//   2 tail_ms (default 0) what tail_frames() reports (no sound of its own)
// State: the frames it has processed (reset() clears it, copy_state_from
// copies it), so tests can see which instance ran.
class PassThroughEffect final : public Effect {
public:
    static constexpr std::size_t gain = 0;
    static constexpr std::size_t offset = 1;
    static constexpr std::size_t tail_ms = 2;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override { frames_ = 0; }
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return tail_frames_; }
    void copy_state_from(const Effect& other) noexcept override;

    [[nodiscard]] std::uint64_t frames_processed() const noexcept { return frames_; }

private:
    double rate_ = 48000.0;
    float gain_ = 1.0f;
    float offset_ = 0.0f;
    std::uint32_t tail_frames_ = 0;
    std::uint64_t frames_ = 0;
};

// TREMOLO (issue #43, ADR 0060): the level rises and falls with an LFO.
//   gain = 1 - depth * (1 - level(phase)),  level 0..1 (1 = full level).
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 rate_mode        0 synced (default), 1 FREE
//   1 division         0..4: 1/2, 1/4, 1/8 (default), 1/16, 1/32 (of a whole
//                      note; a grid beat is a quarter note)
//   2 feel             0 straight (default), 1 triplet (x 2/3), 2 dotted (x 3/2)
//   3 free_hz          FREE rate, 0.10..20.00 Hz (default 4)
//   4 depth            0..1 (default 0.5); 0 is bit-exact pass-through
//   5 shape            0 SINE (default), 1 TRIANGLE, 2 SQUARE, 3 SAW UP, 4 SAW DOWN
//   6 stereo_phase     the right side's phase lead, 0..180 degrees (default 0)
//   7 on_scene_launch  1 restart() restarts the phase (default), 0 ignores it
// Out-of-range values are clamped (indices rounded); NaN keeps the default.
//
// Synced: the phase is (grid beat - anchor) / cycle beats, from the grid's
// position each block (set_time), so it is locked to the bar, also while
// the transport is stopped. The anchor is the grid's origin (beat 0: on
// the bar lines) until restart() moves it to the block it is called in.
// FREE: the phase runs on its own at free_hz; restart() sets it to 0.
// Phase 0 is full level for SINE, TRIANGLE and SQUARE (on the beat), the
// bottom of SAW UP and the top of SAW DOWN.
//
// No clicks: the gain moves at most a full swing per 2 ms (a slew limit),
// which softens the edges of SQUARE and the SAWs and any jump from a
// changed rate, shape or restart; SINE and TRIANGLE stay below it up to
// 20 Hz at full depth, so they follow their shape exactly. Depth ramps
// linearly over each block.
class TremoloEffect final : public Effect {
public:
    static constexpr std::size_t rate_mode = 0;
    static constexpr std::size_t division = 1;
    static constexpr std::size_t feel = 2;
    static constexpr std::size_t free_hz = 3;
    static constexpr std::size_t depth = 4;
    static constexpr std::size_t shape = 5;
    static constexpr std::size_t stereo_phase = 6;
    static constexpr std::size_t on_scene_launch = 7;

    static constexpr int division_count = 5;
    static constexpr int feel_count = 3;
    enum Shape : int { sine = 0, triangle = 1, square = 2, saw_up = 3, saw_down = 4 };
    static constexpr int shape_count = 5;
    static constexpr float min_hz = 0.1f;
    static constexpr float max_hz = 20.0f;
    static constexpr float max_stereo_degrees = 180.0f;
    static constexpr double edge_seconds = 0.002; // the slew limit: a full swing per 2 ms

    // One cycle, in grid beats (quarter notes), of a division and feel.
    [[nodiscard]] static double cycle_beats(int division_index, int feel_index) noexcept;
    // The shape's level at `phase` (0..1): 0..1, 1 = full level (unsoftened).
    [[nodiscard]] static float level(int shape_index, double phase) noexcept;
    // A division and feel as text ("1/8", "1/8T", "1/8D").
    [[nodiscard]] static const char* division_name(int division_index, int feel_index) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override { time_ = time; }
    void restart() noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return 0; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: where the phase is anchored (synced), and the FREE phase.
    [[nodiscard]] double anchor_beat() const noexcept { return anchor_beat_; }
    [[nodiscard]] double free_phase() const noexcept { return free_phase_; }

private:
    double rate_ = 48000.0;
    float max_step_ = 1.0f / 96.0f; // the slew limit per frame

    // Parameters (set_params).
    bool free_ = false;
    double cycle_beats_ = 0.5;
    double hz_ = 4.0;
    float depth_target_ = 0.5f;
    int shape_ = sine;
    double stereo_ = 0.0; // the right side's lead, in cycles (0..0.5)
    bool retrigger_ = true;
    EffectTime time_{};

    // State.
    float depth_ = 0.0f;       // where the depth ramp is
    double anchor_beat_ = 0.0; // synced: the grid beat of phase 0
    double free_phase_ = 0.0;  // FREE: the phase at the next frame
    float gain_[2] = {1.0f, 1.0f};
    bool primed_ = false;      // gain_ follows the shape (false after reset: jump to it)
};

} // namespace pun::engine
