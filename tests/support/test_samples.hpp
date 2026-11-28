// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Samples synthesised in memory for sampler tests (issue #4), and helpers
// that publish a one-zone snapshot playing them. Test code only.

#include <pun/engine/engine.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

namespace pun::test {

inline constexpr double middle_c_hz = 261.6255653005986; // MIDI note 60, A4 = 440 Hz

[[nodiscard]] inline double note_frequency(double note) noexcept
{
    return 440.0 * std::exp2((note - 69.0) / 12.0);
}

[[nodiscard]] inline double cents_between(double measured, double expected) noexcept
{
    return 1200.0 * std::log2(measured / expected);
}

[[nodiscard]] inline std::vector<float> sine_wave(double frequency, double sample_rate, std::size_t frames,
                                                  double amplitude = 1.0, double phase = 0.0, double offset = 0.0)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = static_cast<float>(
            offset + amplitude * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(i) / sample_rate + phase));
    }
    return v;
}

[[nodiscard]] inline std::shared_ptr<const engine::Sample> sine_sample(double frequency, double sample_rate,
                                                                       double seconds, double amplitude = 1.0)
{
    const auto frames = static_cast<std::size_t>(std::llround(seconds * sample_rate));
    return engine::Sample::make_mono(sample_rate, sine_wave(frequency, sample_rate, frames, amplitude));
}

// A constant value: output = value x envelope x velocity, easy to reason about.
[[nodiscard]] inline std::shared_ptr<const engine::Sample> dc_sample(float value, std::size_t frames,
                                                                     double sample_rate = 48000.0)
{
    return engine::Sample::make_mono(sample_rate, std::vector<float>(frames, value));
}

// 1 at frame 0, then zeros.
[[nodiscard]] inline std::shared_ptr<const engine::Sample> impulse_sample(std::size_t frames,
                                                                          double sample_rate = 48000.0)
{
    std::vector<float> v(frames, 0.0f);
    v[0] = 1.0f;
    return engine::Sample::make_mono(sample_rate, v);
}

// Envelope with no attack or release: a note starts and stops on the exact
// frame at full level (clicks; for timing tests).
[[nodiscard]] inline engine::AmpEnvelopeSettings instant_envelope() noexcept
{
    engine::AmpEnvelopeSettings e;
    e.attack_seconds = 0.0;
    e.decay_seconds = 0.0;
    e.sustain_level = 1.0f;
    e.release_seconds = 0.0;
    return e;
}

[[nodiscard]] inline std::unique_ptr<engine::ProjectSnapshot>
sampler_snapshot(std::shared_ptr<const engine::Sample> sample, std::uint8_t root_key = 60,
                 engine::AmpEnvelopeSettings amp = {}, double fine_tune_cents = 0.0, float master_gain = 1.0f)
{
    auto s = std::make_unique<engine::ProjectSnapshot>();
    s->master_gain = master_gain;
    s->zone.sample = std::move(sample);
    s->zone.root_key = root_key;
    s->zone.fine_tune_cents = fine_tune_cents;
    s->zone.amp = amp;
    return s;
}

inline void publish_sampler(engine::Engine& engine, std::shared_ptr<const engine::Sample> sample,
                            std::uint8_t root_key = 60, engine::AmpEnvelopeSettings amp = {},
                            double fine_tune_cents = 0.0)
{
    engine.publish(sampler_snapshot(std::move(sample), root_key, amp, fine_tune_cents));
}

// The engine's test sound since issue #4 for tests that just need a pitched
// note: a 440 Hz sine (2 s at 48 kHz) rooted at A4 (69), so note n sounds
// at its equal-tempered frequency, at any engine rate.
[[nodiscard]] inline std::shared_ptr<const engine::Sample> a440_sample()
{
    return sine_sample(440.0, 48000.0, 2.0);
}

inline void publish_a440(engine::Engine& engine, engine::AmpEnvelopeSettings amp = {})
{
    publish_sampler(engine, a440_sample(), 69, amp);
}

// Engine settings for tests that must not depend on timing (issue #9): the
// pitch cache has no thread and renders only when the test asks
// (fill_pitch_cache, or engine.pitch_cache().render_next()), so a key
// other than the root plays through a live shifter until then.
// `range_semitones`: how far fill_pitch_cache goes either side of the root.
[[nodiscard]] inline engine::EngineConfig manual_pitch_cache(engine::EngineConfig config = {},
                                                             int range_semitones = 24)
{
    config.pitch_cache.background = false;
    config.pitch_cache.range_semitones = range_semitones;
    return config;
}

// Renders, on this thread, every key the cache wants (keys being played,
// then `keys`, then outward from the root), for an engine made with
// manual_pitch_cache(). The engine picks the copies up at its next block.
inline std::size_t fill_pitch_cache(engine::Engine& engine, std::vector<std::uint8_t> keys = {})
{
    if (!keys.empty()) {
        engine.request_pitch_keys(keys);
    }
    return engine.pitch_cache().render_all();
}

} // namespace pun::test
