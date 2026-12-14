// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// KEY HPF (issue #255, ADR 0300): the high-pass COMP and GATE (issue #335,
// ADR 0368) run on their key only (the detector's input), so lows don't
// trigger them. 20 Hz (OFF) .. 500 Hz, 12 dB / octave: a TPT state-variable
// filter (Butterworth Q), per side. Off-thread: set_rate(); the rest is
// audio-thread code (ADR 0003: no allocation, locks or waiting).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pun::engine {

class KeyHighPass {
public:
    static constexpr float off_hz = 20.0f; // the range's bottom: OFF
    static constexpr float max_hz = 500.0f;

    [[nodiscard]] bool on() const noexcept { return on_; }
    [[nodiscard]] float hz() const noexcept { return on_ ? hz_ : 0.0f; } // 0: OFF

    void set_rate(double sample_rate) noexcept
    {
        rate_ = sample_rate;
        if (on_) {
            const float hz = hz_;
            on_ = false;
            set(hz); // the coefficients for the new rate
        }
    }

    void reset() noexcept
    {
        for (auto& side : ic_) {
            side[0] = 0.0;
            side[1] = 0.0;
        }
    }

    // Clamped to the range; NaN keeps the value.
    void set(float value) noexcept
    {
        if (std::isnan(value)) {
            return;
        }
        const float hz = std::clamp(value, off_hz, max_hz);
        if (hz <= off_hz) {
            on_ = false;
            hz_ = off_hz;
            return;
        }
        if (!on_) { // switched on: from silence
            reset();
        } else if (hz == hz_) {
            return;
        }
        on_ = true;
        hz_ = hz;
        constexpr double pi = 3.14159265358979323846;
        const double f = std::min(static_cast<double>(hz), 0.49 * rate_);
        const double g = std::tan(pi * f / rate_);
        a1_ = 1.0 / (1.0 + g * (g + k));
        a2_ = g * a1_;
        a3_ = g * a2_;
    }

    // `in` filtered into `out` (they may not overlap), `side` 0 or 1.
    void process(const float* in, float* out, int side, std::uint32_t frames) noexcept
    {
        double ic1 = ic_[side][0];
        double ic2 = ic_[side][1];
        const double a1 = a1_;
        const double a2 = a2_;
        const double a3 = a3_;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double x = in[i];
            const double v3 = x - ic2;
            const double v1 = a1 * ic1 + a2 * v3;
            const double v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2.0 * v1 - ic1;
            ic2 = 2.0 * v2 - ic2;
            out[i] = static_cast<float>(x - k * v1 - v2);
        }
        ic_[side][0] = ic1;
        ic_[side][1] = ic2;
    }

private:
    static constexpr double k = 1.41421356237309504880; // 1 / Q, Q = 1 / sqrt2

    double rate_ = 48000.0;
    bool on_ = false;
    float hz_ = off_hz;
    double a1_ = 1.0;
    double a2_ = 0.0;
    double a3_ = 0.0;
    double ic_[2][2]{}; // [side][ic1, ic2]
};

} // namespace pun::engine
