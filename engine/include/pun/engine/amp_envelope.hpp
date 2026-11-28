// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Per-voice amplitude envelope (ADR 0006, 0025; issues #4, #18; as built:
// ADR 0055): attack, decay to a sustain level, release; plus a linear fade
// used when a voice is stolen or its tape runs out. Real-time safe, no
// allocation.
//
// The curves, so the UI can draw the same line on the wave (t: seconds into
// the stage, A / D / R: the stage's time, S: the sustain level, L: the level
// at the note off):
//   attack   y = t / A                       linear, 0 -> 1
//   decay    y = S + (1 - S) * curve(t / D)  exponential, 1 -> S
//   sustain  y = S                           flat, while the key is held
//   release  y = L * curve(t / R)            exponential, L -> 0
// with
//   curve(p) = (exp(-k p) - exp(-k)) / (1 - exp(-k)),  k = curve_k = 5,
// which runs from 1 at p = 0 to exactly 0 at p = 1: an exponential that
// lands on its target at the stated time (no endless tail). The release
// takes R from whatever level it starts at (any stage: attack, decay or
// sustain). A sustain of 0 ends the note at the end of the decay (a
// one-shot).
//
// Every stage runs for a whole number of frames and lands exactly on its
// target, and the level is advanced once per output frame, so the envelope
// is identical however a render is split into blocks. In frames: frame n
// (1..N) of a stage of N frames is at p = n / N; the first frame of an
// attack is 1/N (never 0), so a note starts sounding at exactly the frame it
// was triggered.
//
// Changes while notes sound (retime(), once per block; modulation later
// takes the same path, ADR 0011, 0014):
// - the sustain level glides to its new value (a one-pole, 5 ms), in the
//   decay and in the sustain; a sustain moved to 0 while sustaining ends the
//   note when the glide reaches 0;
// - a new A, D or R reshapes the stage in progress from where it is: it
//   keeps its phase p on the curve (so the level does not jump) and runs
//   the rest, (1 - p) of the new time; a stage is never cut to less than
//   1 ms (or what it had left, if less) by a change, so even a time set to 0
//   does not click. Later stages use the new times.

#include <cmath>
#include <cstdint>

namespace pun::engine {

struct AmpEnvelopeSettings {
    static constexpr double max_seconds = 30.0; // each of attack, decay and release

    double attack_seconds = 0.002;  // 0: start at full level (clicks unless the sample starts at 0)
    double decay_seconds = 0.0;     // time from full level to sustain_level
    float sustain_level = 1.0f;     // 0-1; 0 ends the note after the decay (one-shot)
    double release_seconds = 0.200; // 0: stop at once on note off; 200 ms since ADR 0195 (was 30 ms)

    friend bool operator==(const AmpEnvelopeSettings&, const AmpEnvelopeSettings&) noexcept = default;
};

// The settings in frames at one sample rate, as the voices run them.
struct AmpEnvelopeTimes {
    std::uint32_t attack = 0;
    std::uint32_t decay = 0;
    std::uint32_t release = 0;
    float sustain = 1.0f;
    float glide = 1.0f;       // the sustain glide's one-pole coefficient (5 ms)
    std::uint32_t settle = 1; // frames a change leaves a stage at least (1 ms)

    friend bool operator==(const AmpEnvelopeTimes&, const AmpEnvelopeTimes&) noexcept = default;
};

class AmpEnvelope {
public:
    enum class Stage : std::uint8_t { idle, attack, decay, sustain, release, fade };

    static constexpr double curve_k = 5.0;
    static constexpr double sustain_glide_seconds = 0.005;
    static constexpr double settle_seconds = 0.001;

    // The decay and release curve (see the top of this file): 1 at p = 0,
    // 0 at p = 1.
    [[nodiscard]] static double curve(double p) noexcept
    {
        const double floor = std::exp(-curve_k);
        return (std::exp(-curve_k * p) - floor) / (1.0 - floor);
    }

    // Times are clamped to 0..max_seconds, the sustain to 0-1.
    [[nodiscard]] static AmpEnvelopeTimes times(const AmpEnvelopeSettings& s, double sample_rate) noexcept
    {
        AmpEnvelopeTimes t;
        t.attack = frames_for(s.attack_seconds, sample_rate);
        t.decay = frames_for(s.decay_seconds, sample_rate);
        t.release = frames_for(s.release_seconds, sample_rate);
        t.sustain = s.sustain_level > 0.0f ? (s.sustain_level < 1.0f ? s.sustain_level : 1.0f) : 0.0f;
        t.glide = sample_rate > 0.0 ? static_cast<float>(1.0 - std::exp(-1.0 / (sustain_glide_seconds * sample_rate)))
                                    : 1.0f;
        const std::uint32_t settle = frames_for(settle_seconds, sample_rate);
        t.settle = settle > 0 ? settle : 1u;
        return t;
    }

    // Starts from silence. `sample_rate` is the engine's.
    void start(const AmpEnvelopeSettings& settings, double sample_rate) noexcept
    {
        start(times(settings, sample_rate));
    }
    void start(const AmpEnvelopeTimes& times) noexcept
    {
        times_ = times;
        sustain_now_ = times.sustain;
        level_ = 0.0f;
        capped_ = false;
        begin_attack(times.attack);
    }

    // Note off: from the current level to 0 over the release time, from any
    // held stage. Does nothing once released, fading or idle.
    void release() noexcept
    {
        if (held()) {
            begin_curve(Stage::release, times_.release);
        }
    }

    // PANIC (issue #74): ends the note within `max_frames` (at least 1),
    // whatever the stage, without a step. A held note releases over its
    // release time or `max_frames`, whichever is shorter; a release or a
    // fade with more than `max_frames` left starts again from the current
    // level over `max_frames` (a release on its curve, a fade linear). A
    // shorter one runs on as it is. The capped release then ignores
    // retime()'s new release times, so it cannot be stretched again.
    void release_within(std::uint32_t max_frames) noexcept
    {
        const std::uint32_t cap = max_frames > 0 ? max_frames : 1u;
        if (held()) {
            const bool shorter = cap < times_.release;
            begin_curve(Stage::release, shorter ? cap : times_.release);
            capped_ = shorter;
        } else if (stage_ == Stage::release && left_ > cap) {
            begin_curve(Stage::release, cap);
            capped_ = true;
        } else if (stage_ == Stage::fade && left_ > cap) {
            left_ = cap;
            step_ = -level_ / static_cast<float>(cap);
        }
    }

    // Voice stealing, a tape's end: linear from the current level to 0 over
    // `frames`, whatever the stage (not idle).
    void fade(std::uint32_t frames) noexcept
    {
        if (stage_ == Stage::idle) {
            return;
        }
        stage_ = Stage::fade;
        if (frames == 0) {
            reset();
            return;
        }
        left_ = frames;
        step_ = -level_ / static_cast<float>(frames);
    }

    // New settings for a sounding note (see the top of this file). Cheap
    // when nothing changed.
    void retime(const AmpEnvelopeTimes& times) noexcept
    {
        if (times == times_) {
            return;
        }
        const AmpEnvelopeTimes old = times_;
        times_ = times;
        switch (stage_) {
        case Stage::attack:
            sustain_now_ = times.sustain; // not heard yet: no glide needed
            if (times.attack != old.attack) {
                const float rest = 1.0f - level_;
                left_ = remaining(static_cast<double>(rest), times.attack);
                step_ = rest / static_cast<float>(left_);
            }
            break;
        case Stage::decay:
            if (times.decay != old.decay) {
                rephase(times.decay);
            }
            break;
        case Stage::release:
            if (times.release != old.release && !capped_) {
                rephase(times.release);
            }
            break;
        case Stage::idle:
        case Stage::sustain:
        case Stage::fade: break;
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
        case Stage::sustain:
            if (sustain_now_ != times_.sustain) {
                glide();
                level_ = sustain_now_;
                if (level_ == 0.0f) { // the sustain was moved to 0: the note ends
                    reset();
                }
            }
            return level_;
        case Stage::attack:
            if (--left_ == 0) {
                level_ = 1.0f;
                begin_curve(Stage::decay, times_.decay);
            } else {
                level_ += step_;
            }
            return level_;
        case Stage::decay:
            glide();
            if (--left_ == 0) {
                end_decay();
            } else {
                x_ *= r_;
                level_ = sustain_now_ + (from_ - sustain_now_) * shape();
            }
            return level_;
        case Stage::release:
            if (--left_ == 0) {
                reset();
            } else {
                x_ *= r_;
                level_ = from_ * shape();
            }
            return level_;
        case Stage::fade:
            if (--left_ == 0) {
                reset();
            } else {
                level_ += step_;
            }
            return level_;
        }
        return 0.0f;
    }

    // Advances `n` frames at once: as n calls of next() would, but a stage's
    // curve is jumped along in one step (so to within rounding, not
    // bit-identical). For an envelope nobody hears that catches up (a filter
    // envelope while its filter is off, ADR 0174). Cheap: a few steps per
    // stage it crosses.
    void skip(std::uint64_t n) noexcept
    {
        while (n > 0) {
            switch (stage_) {
            case Stage::idle: return;
            case Stage::sustain:
                if (sustain_now_ != times_.sustain) {
                    glide_by(n);
                    level_ = sustain_now_;
                    if (level_ == 0.0f) {
                        reset();
                    }
                }
                return;
            case Stage::attack:
            case Stage::fade:
                if (n < left_) {
                    left_ -= static_cast<std::uint32_t>(n);
                    level_ += step_ * static_cast<float>(n);
                    return;
                }
                break;
            case Stage::decay:
                if (n < left_) {
                    left_ -= static_cast<std::uint32_t>(n);
                    x_ *= std::pow(r_, static_cast<double>(n));
                    glide_by(n);
                    level_ = sustain_now_ + (from_ - sustain_now_) * shape();
                    return;
                }
                glide_by(left_ - 1u);
                break;
            case Stage::release:
                if (n < left_) {
                    left_ -= static_cast<std::uint32_t>(n);
                    x_ *= std::pow(r_, static_cast<double>(n));
                    level_ = from_ * shape();
                    return;
                }
                break;
            }
            // The stage ends within n: its last frame, as next() lands it.
            n -= left_;
            left_ = 1;
            next();
        }
    }

    [[nodiscard]] Stage stage() const noexcept { return stage_; }
    [[nodiscard]] float level() const noexcept { return level_; }
    [[nodiscard]] const AmpEnvelopeTimes& current_times() const noexcept { return times_; }
    [[nodiscard]] bool idle() const noexcept { return stage_ == Stage::idle; }
    // Still held (not released, fading or idle).
    [[nodiscard]] bool held() const noexcept
    {
        return stage_ == Stage::attack || stage_ == Stage::decay || stage_ == Stage::sustain;
    }

private:
    [[nodiscard]] static std::uint32_t frames_for(double seconds, double sample_rate) noexcept
    {
        if (!(seconds > 0.0) || !(sample_rate > 0.0)) {
            return 0;
        }
        const double s = seconds < AmpEnvelopeSettings::max_seconds ? seconds : AmpEnvelopeSettings::max_seconds;
        return static_cast<std::uint32_t>(std::round(s * sample_rate));
    }

    // Frames left for the rest (1 - p) of a stage retimed to `frames`: never
    // fewer than settle (or than were left, if fewer), at least 1.
    [[nodiscard]] std::uint32_t remaining(double rest, std::uint32_t frames) const noexcept
    {
        auto n = static_cast<std::uint32_t>(std::round(rest * static_cast<double>(frames)));
        const std::uint32_t floor = left_ < times_.settle ? left_ : times_.settle;
        n = n > floor ? n : floor;
        return n > 0 ? n : 1u;
    }

    // The curve at the current phase, from x_ = exp(-k p).
    [[nodiscard]] float shape() const noexcept
    {
        constexpr double floor = 0.006737946999085467; // exp(-5)
        constexpr double scale = 1.0 / (1.0 - floor);
        static_assert(curve_k == 5.0);
        return static_cast<float>((x_ - floor) * scale);
    }

    void glide() noexcept
    {
        const float d = times_.sustain - sustain_now_;
        if (d == 0.0f) {
            return;
        }
        if (std::fabs(d) < 1e-5f) {
            sustain_now_ = times_.sustain;
        } else {
            sustain_now_ += times_.glide * d;
        }
    }

    // glide() n times (to within rounding).
    void glide_by(std::uint64_t n) noexcept
    {
        const float d = times_.sustain - sustain_now_;
        if (d == 0.0f || n == 0) {
            return;
        }
        const double rest = static_cast<double>(d) * std::pow(1.0 - static_cast<double>(times_.glide), static_cast<double>(n));
        sustain_now_ = std::fabs(rest) < 1e-5 ? times_.sustain : times_.sustain - static_cast<float>(rest);
    }

    void begin_attack(std::uint32_t frames) noexcept
    {
        stage_ = Stage::attack;
        if (frames == 0) {
            level_ = 1.0f;
            begin_curve(Stage::decay, times_.decay);
            return;
        }
        left_ = frames;
        step_ = 1.0f / static_cast<float>(frames);
    }

    // Enters the decay or the release from the current level, over `frames`
    // (0: lands at once).
    void begin_curve(Stage stage, std::uint32_t frames) noexcept
    {
        stage_ = stage;
        from_ = level_;
        if (frames == 0) {
            if (stage == Stage::decay) {
                end_decay();
            } else {
                reset();
            }
            return;
        }
        left_ = frames;
        x_ = 1.0;
        r_ = std::exp(-curve_k / static_cast<double>(frames));
    }

    void end_decay() noexcept
    {
        level_ = sustain_now_;
        if (level_ > 0.0f || times_.sustain > 0.0f) {
            stage_ = Stage::sustain;
        } else {
            reset();
        }
    }

    // Retimes the decay or release in progress to `frames`, keeping its phase.
    void rephase(std::uint32_t frames) noexcept
    {
        const double p = -std::log(x_) / curve_k; // 0..1
        const double rest = p < 1.0 ? 1.0 - p : 0.0;
        left_ = remaining(rest, frames);
        r_ = std::exp(-curve_k * rest / static_cast<double>(left_));
    }

    Stage stage_ = Stage::idle;
    float level_ = 0.0f;
    float step_ = 0.0f;  // attack, fade: per frame
    float from_ = 0.0f;  // decay, release: the level the stage started at
    double x_ = 1.0;     // decay, release: exp(-k p)
    double r_ = 1.0;     // decay, release: x_'s factor per frame
    std::uint32_t left_ = 0;
    bool capped_ = false; // a release shortened by release_within()
    float sustain_now_ = 1.0f; // the sustain level, gliding to times_.sustain
    AmpEnvelopeTimes times_;
};

} // namespace pun::engine
