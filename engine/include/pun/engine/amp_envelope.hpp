#pragma once

// Per-voice amplitude envelope (ADR 0006, issue #4): linear attack, decay
// to a sustain level, linear release; plus a fast fade used when a voice is
// stolen. Real-time safe, no allocation.
//
// Every ramp runs for a whole number of frames and lands exactly on its
// target, and the level is advanced once per output frame, so the envelope
// is identical however a render is split into blocks.
//
// next() advances one frame and returns the level for that frame: the
// first frame of an attack of N frames is 1/N (never 0), so a note starts
// sounding at exactly the frame it was triggered.

#include <cmath>
#include <cstdint>

namespace pun::engine {

struct AmpEnvelopeSettings {
    double attack_seconds = 0.002;  // 0: start at full level (clicks unless the sample starts at 0)
    double decay_seconds = 0.0;     // time from full level to sustain_level
    float sustain_level = 1.0f;     // 0-1; 0 ends the note after the decay (one-shot)
    double release_seconds = 0.030; // 0: stop at once on note off
};

class AmpEnvelope {
public:
    enum class Stage : std::uint8_t { idle, attack, decay, sustain, release, fade };

    // Starts from silence. `sample_rate` is the engine's.
    void start(const AmpEnvelopeSettings& settings, double sample_rate) noexcept
    {
        sustain_ = settings.sustain_level < 0.0f ? 0.0f : (settings.sustain_level > 1.0f ? 1.0f : settings.sustain_level);
        decay_frames_ = frames_for(settings.decay_seconds, sample_rate);
        release_frames_ = frames_for(settings.release_seconds, sample_rate);
        level_ = 0.0f;
        ramp(Stage::attack, 1.0f, frames_for(settings.attack_seconds, sample_rate));
    }

    // Note off: ramps from the current level to 0 over the release time.
    // Does nothing once released, fading or idle.
    void release() noexcept
    {
        if (stage_ == Stage::attack || stage_ == Stage::decay || stage_ == Stage::sustain) {
            ramp(Stage::release, 0.0f, release_frames_);
        }
    }

    // Voice stealing: ramps from the current level to 0 over `frames`.
    void fade(std::uint32_t frames) noexcept
    {
        if (stage_ != Stage::idle) {
            ramp(Stage::fade, 0.0f, frames);
        }
    }

    void reset() noexcept
    {
        stage_ = Stage::idle;
        level_ = 0.0f;
        left_ = 0;
    }

    // Advances one frame; returns that frame's level.
    float next() noexcept
    {
        switch (stage_) {
        case Stage::idle: return 0.0f;
        case Stage::sustain: return level_;
        case Stage::attack:
        case Stage::decay:
        case Stage::release:
        case Stage::fade:
            if (--left_ == 0) {
                level_ = target_;
                finish_ramp();
            } else {
                level_ += step_;
            }
            return level_;
        }
        return 0.0f;
    }

    [[nodiscard]] Stage stage() const noexcept { return stage_; }
    [[nodiscard]] float level() const noexcept { return level_; }
    [[nodiscard]] bool idle() const noexcept { return stage_ == Stage::idle; }
    // Still held (not released, fading or idle).
    [[nodiscard]] bool held() const noexcept
    {
        return stage_ == Stage::attack || stage_ == Stage::decay || stage_ == Stage::sustain;
    }

private:
    [[nodiscard]] static std::uint32_t frames_for(double seconds, double sample_rate) noexcept
    {
        if (!(seconds > 0.0)) {
            return 0;
        }
        const double frames = std::round(seconds * sample_rate);
        return frames >= 4294967295.0 ? 4294967295u : static_cast<std::uint32_t>(frames);
    }

    // Enters `stage`, ramping to `target` over `frames` (0: jump there now).
    void ramp(Stage stage, float target, std::uint32_t frames) noexcept
    {
        stage_ = stage;
        target_ = target;
        if (frames == 0) {
            level_ = target;
            finish_ramp();
            return;
        }
        left_ = frames;
        step_ = (target - level_) / static_cast<float>(frames);
    }

    void finish_ramp() noexcept
    {
        switch (stage_) {
        case Stage::attack: ramp(Stage::decay, sustain_, decay_frames_); break;
        case Stage::decay:
            if (sustain_ > 0.0f) {
                stage_ = Stage::sustain;
            } else {
                reset();
            }
            break;
        case Stage::release:
        case Stage::fade: reset(); break;
        case Stage::idle:
        case Stage::sustain: break;
        }
    }

    Stage stage_ = Stage::idle;
    float level_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    std::uint32_t left_ = 0;
    float sustain_ = 1.0f;
    std::uint32_t decay_frames_ = 0;
    std::uint32_t release_frames_ = 0;
};

} // namespace pun::engine
