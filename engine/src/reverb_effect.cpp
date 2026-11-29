// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// REVERB as a TRACK FX (issue #218, ADR 0245): the return reverb's network
// (reverb_network.hpp) in a slot. See effect.hpp.

#include <pun/engine/effect.hpp>

#include <pun/engine/reverb_network.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

ReverbEffect::ReverbEffect() : reverb_(std::make_unique<ReverbNetwork>())
{
    reverb_->set_on(true); // always 100% wet: the chain's Mix and ON do the rest
}

ReverbEffect::~ReverbEffect() = default;

void ReverbEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    // The buffers for this rate only (not the return's 192 kHz).
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    reverb_->prepare(rate, rate);
    reverb_->reset(); // from silence: the first block takes its settings at once, nothing glides
}

void ReverbEffect::reset() noexcept
{
    reverb_->reset();
}

void ReverbEffect::set_params(const EffectParams& params) noexcept
{
    for (std::size_t i = 0; i < param_count; ++i) {
        (void)reverb_->set_param(static_cast<ReverbParam>(i), params.values[i]); // NaN: refused, kept
    }
}

void ReverbEffect::set_time(const EffectTime& time) noexcept
{
    // Tail on Stop: the transport's fall. Called every block, also while
    // the chain rests; an idle network holds nothing to clear.
    if (playing_ && !time.playing && !reverb_->idle()) {
        reverb_->stop();
    }
    playing_ = time.playing;
}

void ReverbEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    // Input below -120 dBFS counts as none (the network may go idle).
    float peak = 0.0f;
    for (std::uint32_t i = 0; i < frames; ++i) {
        peak = std::max({peak, std::abs(left[i]), std::abs(right[i])});
    }
    // `playing` false: the stop comes through stop() (set_time).
    (void)reverb_->process(left, right, frames, peak >= ReverbNetwork::silence, false);
}

std::uint32_t ReverbEffect::tail_frames() const noexcept
{
    return reverb_->idle() ? 0 : endless_tail;
}

void ReverbEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const ReverbEffect&>(other);
    reverb_->copy_state_from(*o.reverb_);
    playing_ = o.playing_;
}

} // namespace pun::engine
