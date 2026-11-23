#pragma once

// A placeholder sound source (issue #3): one cosine oscillator played by
// note_on / note_off, so the render path, command timing and determinism can
// be tested before the voice pool and sampler exist (issue #4 replaces it).
//
// note_on(note, velocity) restarts the oscillator at phase 0 with amplitude
// `velocity` at the note's equal-tempered frequency (A4 = 69 = 440 Hz), so
// the first sample of a note is exactly `velocity`. note_off of the sounding
// note silences it at once (no envelope). Real-time safe.

#include <cmath>
#include <cstdint>
#include <numbers>

namespace pun::engine {

class TestTone {
public:
    void prepare(double sample_rate) noexcept
    {
        sample_rate_ = sample_rate;
        reset();
    }

    void reset() noexcept
    {
        amplitude_ = 0.0;
        phase_ = 0.0;
        increment_ = 0.0;
        note_ = no_note;
    }

    [[nodiscard]] static double frequency(std::uint8_t note) noexcept
    {
        return 440.0 * std::exp2((static_cast<double>(note) - 69.0) / 12.0);
    }

    void note_on(std::uint8_t note, float velocity) noexcept
    {
        if (note > 127) {
            return;
        }
        note_ = note;
        amplitude_ = static_cast<double>(velocity);
        phase_ = 0.0;
        increment_ = two_pi * frequency(note) / sample_rate_;
    }

    void note_off(std::uint8_t note) noexcept
    {
        if (note == note_) {
            amplitude_ = 0.0;
            note_ = no_note;
        }
    }

    [[nodiscard]] bool sounding() const noexcept { return note_ != no_note; }

    // Overwrites out[0..frames).
    void render(float* out, std::uint32_t frames) noexcept
    {
        if (note_ == no_note) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = 0.0f;
            }
            return;
        }
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = static_cast<float>(amplitude_ * std::cos(phase_));
            phase_ += increment_;
            if (phase_ >= two_pi) {
                phase_ -= two_pi;
            }
        }
    }

private:
    static constexpr double two_pi = 2.0 * std::numbers::pi;
    static constexpr std::uint32_t no_note = 0xFFFFFFFFu;

    double sample_rate_ = 48000.0;
    double amplitude_ = 0.0;
    double phase_ = 0.0;
    double increment_ = 0.0;
    std::uint32_t note_ = no_note;
};

} // namespace pun::engine
