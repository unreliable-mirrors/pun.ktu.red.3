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
    // Next issues: tremolo, distortion, bitcrusher, filter (ADR 0060).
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

} // namespace pun::engine
