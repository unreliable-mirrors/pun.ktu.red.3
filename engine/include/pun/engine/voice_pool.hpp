#pragma once

// The sampler's voice pool (ADR 0003, 0006; issue #4).
//
// A fixed number of voices and live shifters, allocated when the pool is
// constructed (the shifters configured in prepare()); playing notes never
// allocates.
//
// Keys (ADR 0024, 0027, issue #9). A note's shift is
//   shift = note - root + fine_tune_cents / 100 semitones,
// and note_on() picks where the note's sound comes from (KeySource):
// - root: shift 0 (the root key, no fine tune). The zone's sample read
//   through a resampler (resampler.hpp) at
//     rate = sample rate of the sample / engine sample rate
//   and shaped by an amp envelope (amp_envelope.hpp), exactly as issue #4
//   built it.
// - cached: the pitch cache (pitch_cache.hpp) has a copy of this sound
//   for the key: the copy plays through the same plain path as the root
//   (same rate, envelope, declick), from the note on, with no added delay.
// - live: no copy yet, and the zone may play un-cached keys (the selected
//   track): one of a small fixed pool of live shifters (pitch_shifter.hpp)
//   shifts the zone's sample as it plays. The pitch changes, the duration
//   does not; the sound starts shifter_latency() frames after the note on
//   and lasts as long as the root's. Shifters run in fixed chunks of
//   shifter_chunk frames counted from the note on, so the output does not
//   depend on how a render is split. A live note stays live to its end; the
//   next note on the key uses the copy once there is one.
// - stale: no copy of this sound, and no live shifter (the zone may not play
//   un-cached keys, or every live shifter is busy), but the cache still has
//   a copy of an older sound for the key (a sound change keeps the old
//   copies playable until replaced): that copy plays, like a cached one.
// - not_cached: none of the above: the note is not sounded (the engine
//   reports it, and the cache renders the key next).
//
// Direction (issue #16, ADR 0010). A zone set to reverse starts its notes at
// the sound's last frame and reads towards the first (the rate's sign flips,
// its size does not), for every source: the root and cached / stale copies
// are the same copies read backwards (no second cache: ADR 0042), a live
// shifter is fed the sample backwards. set_direction() turns every sounding
// voice around where it is: the voice reads on from its position in the new
// direction while the old direction's read fades out over turn_frames()
// (~5 ms, a smoothstep crossfade of two reads that start at the same frame, so
// level and slope are continuous); a change during a crossfade waits for it
// to end. A live voice turns its shifter's input at its next chunk
// (shifter_chunk) the same way; the turn is heard when that input comes out
// of the shifter (turn_lead() frames later, ~27 ms at 48 kHz), and its
// position follows.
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
// Each voice remembers the `owner` it was started with so the engine can
// keep what it reads alive until the voice is done: the ProjectSnapshot the
// zone came from (root and live keys), or the PitchSet the copy came from
// (cached and stale keys).
//
// A stolen live voice keeps its shifter while it fades; the shifter is free
// again when the fade ends.
//
// Threads: construct / prepare / read diagnostics on the control thread
// while not rendering; everything else on the audio thread. Real-time safe.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

struct PitchSet;

// Where a note's sound comes from (see the top of this file).
enum class KeySource : std::uint8_t {
    none,       // nothing to play: no sample, velocity 0 (a note off), or note > 127
    root,       // the zone's sample as is
    cached,     // the pitch cache's copy of this sound
    stale,      // the pitch cache's copy of an older sound
    live,       // a live shifter
    not_cached, // no copy and no live shifter: not sounded
};

[[nodiscard]] constexpr bool sounds(KeySource s) noexcept
{
    return s == KeySource::root || s == KeySource::cached || s == KeySource::stale || s == KeySource::live;
}

// A read-only view of one voice slot, for tests and diagnostics.
struct VoiceInfo {
    AmpEnvelope::Stage stage = AmpEnvelope::Stage::idle; // idle: the slot is free
    std::uint8_t note = 0;
    float velocity = 0.0f;
    float envelope_level = 0.0f;
    std::int64_t start_time = 0;    // engine sample time of the note on
    std::int64_t frames_played = 0; // output frames rendered so far (tape length, ADR 0010)
    // Fractional frame in the sample read at the voice's next output frame.
    // A live voice: the frame being heard (outside [0, frames) before its
    // sound begins, shifter_latency() frames after the note on).
    double position = 0.0;
    double rate = 0.0; // frames of sample per output frame; < 0: reverse (a live voice: as heard)
    bool turning = false; // a direction turn's crossfade is in progress
    KeySource source = KeySource::none;
    double shift_semitones = 0.0;
    const Sample* sample = nullptr; // what the voice reads: the zone's sample, or a copy
    const void* owner = nullptr;
};

class VoicePool {
public:
    static constexpr std::size_t default_voices = 64;
    static constexpr std::size_t default_fade_slots = 8;
    // Live shifters (ADR 0027, issue #9): sized by the render benchmark's
    // gate alongside 64 cached voices (ADR 0030).
    static constexpr std::size_t default_live_shifters = 8;

    // Frames a live shifter is run for at a time (see the top of this file).
    static constexpr std::uint32_t shifter_chunk = 32;

    // Allocates every slot. `voices` >= 1 playable voices plus `fade_slots`
    // slots where stolen voices fade out (0 allowed: stolen voices are cut),
    // and `live_shifters` live shifters (0 allowed: un-cached keys never
    // play live). `shifter`: their settings, applied in prepare().
    explicit VoicePool(std::size_t voices = default_voices, std::size_t fade_slots = default_fade_slots,
                       std::size_t live_shifters = default_live_shifters, const PitchShifterSettings& shifter = {});

    VoicePool(const VoicePool&) = delete;
    VoicePool& operator=(const VoicePool&) = delete;

    // Control thread, not while rendering. Silences every voice. Configures
    // a mono and a stereo shifter per live shifter for `sample_rate`
    // (allocates; skipped when the rate has not changed).
    void prepare(double sample_rate);
    void reset() noexcept;

    // Audio thread. Starts `note` with `zone` at engine sample time `now`,
    // stealing a voice if none is free. `owner`: what the zone came from;
    // `pitches`: the pitch cache's published set (nullptr: none). Velocity
    // is clamped to 0-1; a velocity of 0 acts as note_off (MIDI
    // convention). Returns where the sound comes from; for none and
    // not_cached nothing plays and no voice is taken.
    KeySource note_on(const SamplerZone& zone, const void* owner, const PitchSet* pitches, std::uint8_t note,
                      float velocity, std::int64_t now) noexcept;

    // Audio thread. Releases every held voice playing `note`.
    void note_off(std::uint8_t note) noexcept;

    // Audio thread. Sets the direction every sounding voice turns to, where
    // it is (see the top of this file), when it is next rendered; a note on
    // sets it to its zone's too. The engine calls it once per block with the
    // zone's direction.
    void set_direction(PlayDirection direction) noexcept;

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
    // Frames over which a direction turn crossfades (~5 ms).
    [[nodiscard]] std::uint32_t turn_frames() const noexcept { return turn_frames_; }

    [[nodiscard]] std::size_t live_shifter_count() const noexcept { return live_shifters_; }
    // Live shifters playing a note (fading stolen ones included).
    [[nodiscard]] std::size_t live_shifters_in_use() const noexcept { return live_shifters_ - free_count_; }

    // Frames from a live note's note on to its sound (0 with pre-roll),
    // the same for mono and stereo samples; valid after prepare().
    [[nodiscard]] std::uint32_t shifter_latency() const noexcept { return shifter_latency_; }
    // Frames from feeding a live shifter a frame of input to hearing it
    // (its start_frames() plus shifter_latency()): how much later a live
    // voice's turn is heard than it is fed (plus up to one shifter_chunk).
    [[nodiscard]] std::uint32_t turn_lead() const noexcept { return shifter_lead_; }
    // The first live shifter for `channels` (1 or 2), for its settings and
    // latencies; valid after prepare() (with 0 live shifters: a spare one,
    // configured but never played).
    [[nodiscard]] const PitchShifter& shifter(std::uint32_t channels) const noexcept
    {
        return channels == 2 ? shifter_states_[0].stereo : shifter_states_[0].mono;
    }
    [[nodiscard]] const PitchShifterSettings& shifter_settings() const noexcept { return shifter_settings_; }

    // The sinc resampler's table, for offline renders that want to share it
    // (resample()); immutable, lives as long as the pool.
    [[nodiscard]] const SincTable& sinc_table() const noexcept { return *sinc_table_; }

private:
    // A live shifter and the shifted output not yet played.
    struct ShifterState {
        PitchShifter mono;
        PitchShifter stereo;
        float out[2][shifter_chunk] = {};
        std::uint32_t read = shifter_chunk; // next frame of `out` to play; == shifter_chunk: empty
        // Direction turns fed to the shifter but not heard yet: the voice's
        // frames_played at which each is heard, oldest first (a ring).
        static constexpr std::uint32_t max_turns = 16;
        std::int64_t turn_at[max_turns] = {};
        std::uint32_t turn_head = 0;
        std::uint32_t turn_count = 0;
    };

    struct Voice {
        AmpEnvelope envelope;
        const Sample* sample = nullptr;
        const void* owner = nullptr;
        double position = 0.0;
        double rate = 0.0; // sample frames per output frame
        double inv_abs_rate = 0.0;
        double feed_position = 0.0; // live: next sample frame to feed the shifter
        double feed_rate = 0.0;     // live: the feed's rate (rate is as heard)
        // A direction turn's crossfade: the old direction's read, fading out
        // over turn_left more frames (0: none). Plain voices: the output;
        // live voices: the shifter's input.
        double turn_position = 0.0;
        double turn_rate = 0.0;
        std::uint32_t turn_left = 0;
        double shift = 0.0;         // semitones
        ShifterState* shifter = nullptr; // live voices only
        KeySource source = KeySource::none;
        float velocity = 0.0f;
        std::uint8_t note = 0;
        ResamplerKind resampler = ResamplerKind::linear;
        LinearResampler linear; // per-voice resampler state (stateless for linear); the sinc
                                // resampler is stateless (the pool's sinc_)
        std::uint64_t serial = 0; // note-on order, for "oldest"
        std::int64_t start_time = 0;
        std::int64_t frames_played = 0;
    };

    static constexpr std::uint32_t still_sounding = 0xFFFFFFFFu;

    // Renders one voice; returns the frame (0..frames) at which it ended
    // (its first silent frame), or still_sounding.
    template <Resampler R, bool Stereo>
    std::uint32_t render_voice(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // `Turning`: the frames are within a turn's crossfade (frames <= turn_left).
    template <Resampler R, bool Stereo, bool Turning>
    std::uint32_t render_plain(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    template <Resampler R, bool Stereo>
    std::uint32_t render_shifted(Voice& v, R& resampler, float* left, float* right, std::uint32_t frames) noexcept;
    // Reads `frames` frames of the sample from v.feed_position into
    // feed_[0..1], zero outside the sample.
    template <Resampler R, bool Stereo>
    void feed(Voice& v, R& resampler, std::uint32_t frames) noexcept;
    std::uint32_t render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept;

    [[nodiscard]] std::size_t choose_victim() const noexcept;
    [[nodiscard]] std::size_t free_fade_slot() noexcept;
    // Frees the slot and returns its live shifter, if any, to the pool.
    void free_slot(Voice& v) noexcept;
    // Starts v's shifter at the beginning of its sample (the end, reversed).
    void start_shifter(Voice& v) noexcept;
    // True if v plays against direction_ and is not in a crossfade.
    [[nodiscard]] bool wants_turn(const Voice& v) const noexcept;
    // Turns v around at output frame `played` (its frames_played count).
    void turn(Voice& v, std::int64_t played) noexcept;
    // The old direction's share of a turn's crossfade with `left` frames to
    // go: 1 -> 0 along a smoothstep (no slope at either end, so the gain
    // change itself adds no kink); the new direction gets 1 minus it.
    [[nodiscard]] float turn_gain(std::uint32_t left) const noexcept
    {
        const double t = static_cast<double>(left) * inv_turn_;
        return static_cast<float>(t * t * (3.0 - 2.0 * t));
    }

    // The sinc resampler's table (issue #10), built with the pool; every
    // voice reads through the one stateless SincResampler over it.
    std::unique_ptr<const SincTable> sinc_table_;
    SincResampler sinc_;
    std::unique_ptr<Voice[]> slots_array_;
    std::size_t voices_;
    std::size_t slots_;
    std::unique_ptr<std::int64_t[]> finished_;
    std::size_t live_shifters_;
    std::unique_ptr<ShifterState[]> shifter_states_; // max(live_shifters_, 1)
    std::unique_ptr<ShifterState*[]> free_shifters_; // a stack of the free ones
    std::size_t free_count_ = 0;
    PitchShifterSettings shifter_settings_;
    double shifter_rate_ = 0.0; // the rate the shifters are configured for (0: not yet)
    std::uint32_t shifter_latency_ = 0;
    std::vector<float> feed_[2]; // shifter input scratch, shared by every voice
    std::size_t finished_count_ = 0;

    double sample_rate_ = 48000.0;
    std::uint32_t declick_frames_ = 48;
    double inv_declick_ = 1.0 / 48.0;
    std::uint32_t turn_frames_ = 240;
    double inv_turn_ = 1.0 / 240.0;
    std::uint32_t shifter_lead_ = 0; // frames from feeding a live shifter a frame to hearing it
    PlayDirection direction_ = PlayDirection::forward; // the last set_direction()
    std::uint32_t active_ = 0;
    std::uint64_t next_serial_ = 0;
    std::uint64_t steals_ = 0;
    std::uint64_t fade_cuts_ = 0;
};

} // namespace pun::engine
