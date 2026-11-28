// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Deinterleaved audio in memory, as the offline harness renders it.

#include <cstddef>
#include <vector>

namespace pun::test {

struct AudioBuffer {
    double sample_rate = 0.0;
    std::vector<std::vector<float>> channels; // channels[c][frame]

    AudioBuffer() = default;
    AudioBuffer(double rate, std::size_t channel_count, std::size_t frame_count)
        : sample_rate(rate), channels(channel_count, std::vector<float>(frame_count, 0.0f))
    {
    }

    [[nodiscard]] std::size_t channel_count() const noexcept { return channels.size(); }
    [[nodiscard]] std::size_t frames() const noexcept { return channels.empty() ? 0 : channels.front().size(); }
    [[nodiscard]] double seconds() const noexcept
    {
        return sample_rate > 0.0 ? static_cast<double>(frames()) / sample_rate : 0.0;
    }

    friend bool operator==(const AudioBuffer&, const AudioBuffer&) = default; // bit-exact comparison
};

} // namespace pun::test
