// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/sample.hpp>

#include <algorithm>
#include <stdexcept>

namespace pun::engine {

Sample::Sample(double sample_rate, std::span<const std::span<const float>> channels)
    : sample_rate_(sample_rate),
      frames_(channels.empty() ? 0 : static_cast<std::int64_t>(channels.front().size())),
      channel_count_(static_cast<std::uint32_t>(channels.size()))
{
    if (!(sample_rate > 0.0)) {
        throw std::invalid_argument("Sample: sample rate must be positive");
    }
    if (channels.empty() || channels.size() > max_channels) {
        throw std::invalid_argument("Sample: needs 1 or 2 channels");
    }
    if (frames_ == 0) {
        throw std::invalid_argument("Sample: needs at least one frame");
    }
    for (std::size_t c = 0; c < channels.size(); ++c) {
        if (static_cast<std::int64_t>(channels[c].size()) != frames_) {
            throw std::invalid_argument("Sample: channels differ in length");
        }
        auto& data = data_[c];
        data.assign(static_cast<std::size_t>(frames_ + 2 * guard_frames), 0.0f);
        std::copy(channels[c].begin(), channels[c].end(), data.begin() + guard_frames);
    }
}

std::shared_ptr<const Sample> Sample::make_mono(double sample_rate, std::span<const float> audio)
{
    const std::span<const float> channels[] = {audio};
    return std::make_shared<const Sample>(sample_rate, channels);
}

std::shared_ptr<const Sample> Sample::make_stereo(double sample_rate, std::span<const float> left,
                                                  std::span<const float> right)
{
    const std::span<const float> channels[] = {left, right};
    return std::make_shared<const Sample>(sample_rate, channels);
}

} // namespace pun::engine
