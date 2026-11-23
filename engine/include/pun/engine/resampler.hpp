#pragma once

// Resampler interface (ADR 0006, issue #4).
//
// A resampler reads a sample channel at a fractional frame position. The
// voice advances the position by its playback rate (the "increment") once
// per output frame and asks the resampler for the value there; the
// increment is passed along so a band-limited resampler can widen its
// anti-aliasing kernel when pitching up (increment > 1) and so the sign
// (reverse playback, ADR 0010) is known.
//
// Interface (the `Resampler` concept below):
//   - `R::reach`: how many frames before floor(position) and after it the
//     resampler may read; must not exceed Sample::guard_frames.
//   - `r.reset()`: called when a voice starts (for resamplers with state).
//   - `r.read(channel, position, increment)`: the interpolated value;
//     `channel` points at frame 0 of a Sample channel (guard frames around
//     it), `position` is in [-1, frames]. Real-time safe, noexcept.
//
// Voices are templated on the resampler type, so the per-frame call is
// inlined; which resampler a voice uses is chosen per note by
// `ResamplerKind` (voice_pool.cpp dispatches once per voice per block).
// Phase 1 has only `LinearResampler`; the windowed-sinc / polyphase
// resampler (Phase 2) adds a kind and a class with the same members.

#include <pun/engine/sample.hpp>

#include <concepts>
#include <cstdint>

namespace pun::engine {

enum class ResamplerKind : std::uint8_t {
    linear,
};

template <typename R>
concept Resampler = requires(R r, const R cr, const float* channel, double position, double increment) {
    { R::reach } -> std::convertible_to<std::int64_t>;
    { r.reset() } noexcept;
    { cr.read(channel, position, increment) } noexcept -> std::same_as<float>;
} && (R::reach <= Sample::guard_frames);

// Two-point linear interpolation: the Phase 1 placeholder. No
// anti-aliasing; aliases when pitching up and dulls slightly between frames.
class LinearResampler {
public:
    static constexpr std::int64_t reach = 1;

    constexpr void reset() noexcept {}

    [[nodiscard]] float read(const float* channel, double position, double /*increment*/) const noexcept
    {
        // floor() without the library call; also right for negative
        // positions (reverse playback reaches into the leading guard).
        auto i = static_cast<std::int64_t>(position);
        if (position < static_cast<double>(i)) {
            --i;
        }
        const auto frac = static_cast<float>(position - static_cast<double>(i));
        const float a = channel[i];
        const float b = channel[i + 1];
        return a + (b - a) * frac;
    }
};

static_assert(Resampler<LinearResampler>);

} // namespace pun::engine
