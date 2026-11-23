#pragma once

// The sampler's voice pool (ADR 0003, 0006; issue #4).
//
// A fixed number of voices, allocated when the pool is constructed; playing
// notes never allocates. Each voice plays the zone's sample repitched:
//   rate = 2^((note - root + fine_tune_cents / 100) / 12)
//          x (sample rate of the sample / engine sample rate),
// read through a resampler (resampler.hpp) and shaped by an amp envelope
// (amp_envelope.hpp).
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
// Each voice remembers the `owner` it was started with (the engine passes
// the ProjectSnapshot the zone came from) so the engine can keep that
// snapshot, and with it the sample, alive until the voice is done.
//
// Threads: construct / prepare / read diagnostics on the control thread
// while not rendering; everything else on the audio thread. Real-time safe.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace pun::engine {

// A read-only view of one voice slot, for tests and diagnostics.
struct VoiceInfo {
    AmpEnvelope::Stage stage = AmpEnvelope::Stage::idle; // idle: the slot is free
    std::uint8_t note = 0;
    float velocity = 0.0f;
    float envelope_level = 0.0f;
    std::int64_t start_time = 0;    // engine sample time of the note on
    std::int64_t frames_played = 0; // output frames rendered so far (tape length, ADR 0010)
    double position = 0.0;          // fractional frame in the sample
    double rate = 0.0;              // frames of sample per output frame; < 0 would be reverse
    const Sample* sample = nullptr;
    const void* owner = nullptr;
};

class VoicePool {
public:
    static constexpr std::size_t default_voices = 64;
    static constexpr std::size_t default_fade_slots = 8;

    // Allocates every slot. `voices` >= 1 playable voices plus `fade_slots`
    // slots where stolen voices fade out (0 allowed: stolen voices are cut).
    explicit VoicePool(std::size_t voices = default_voices, std::size_t fade_slots = default_fade_slots);

    VoicePool(const VoicePool&) = delete;
    VoicePool& operator=(const VoicePool&) = delete;

    // Control thread, not while rendering. Silences every voice.
    void prepare(double sample_rate) noexcept;
    void reset() noexcept;

    // Audio thread. Starts `note` with `zone` at engine sample time `now`,
    // stealing a voice if none is free. Velocity is clamped to 0-1; a
    // velocity of 0 acts as note_off (MIDI convention). Returns false (and
    // plays nothing) when the zone has no sample.
    bool note_on(const SamplerZone& zone, const void* owner, std::uint8_t note, float velocity,
                 std::int64_t now) noexcept;

    // Audio thread. Releases every held voice playing `note`.
    void note_off(std::uint8_t note) noexcept;

    // Audio thread. Adds `frames` frames of every sounding voice into
    // left[0..frames) and right[0..frames); `start` is the engine sample
    // time of left[0]. Afterwards finished() lists when voices ended.
    void render(float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept;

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
    [[nodiscard]] VoiceInfo info(std::size_t slot) const noexcept;

    // Notes that stole a voice since prepare().
    [[nodiscard]] std::uint64_t steals() const noexcept { return steals_; }
    // Fading voices cut because every fade slot was busy, since prepare().
    [[nodiscard]] std::uint64_t fade_cuts() const noexcept { return fade_cuts_; }
    // Frames over which a stolen voice fades out, and over which a voice
    // fades as it reaches the end of its sample (~1 ms).
    [[nodiscard]] std::uint32_t declick_frames() const noexcept { return declick_frames_; }

private:
    struct Voice {
        AmpEnvelope envelope;
        const Sample* sample = nullptr;
        const void* owner = nullptr;
        double position = 0.0;
        double rate = 0.0;
        double inv_abs_rate = 0.0;
        float velocity = 0.0f;
        std::uint8_t note = 0;
        ResamplerKind resampler = ResamplerKind::linear;
        LinearResampler linear; // per-voice resampler state (stateless for linear)
        std::uint64_t serial = 0; // note-on order, for "oldest"
        std::int64_t start_time = 0;
        std::int64_t frames_played = 0;
    };

    static constexpr std::uint32_t still_sounding = 0xFFFFFFFFu;

    // Renders one voice; returns the frame (0..frames) at which it ended
    // (its first silent frame), or still_sounding.
    template <Resampler R, bool Stereo>
    std::uint32_t render_voice(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    std::uint32_t render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;

    [[nodiscard]] std::size_t choose_victim() const noexcept;
    [[nodiscard]] std::size_t free_fade_slot() noexcept;
    void free_slot(Voice& v) noexcept;

    std::unique_ptr<Voice[]> slots_array_;
    std::size_t voices_;
    std::size_t slots_;
    std::unique_ptr<std::int64_t[]> finished_;
    std::size_t finished_count_ = 0;

    double sample_rate_ = 48000.0;
    std::uint32_t declick_frames_ = 48;
    double inv_declick_ = 1.0 / 48.0;
    std::uint32_t active_ = 0;
    std::uint64_t next_serial_ = 0;
    std::uint64_t steals_ = 0;
    std::uint64_t fade_cuts_ = 0;
};

} // namespace pun::engine
