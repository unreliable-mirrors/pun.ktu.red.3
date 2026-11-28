// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Tracks (issue #13; ADR 0021, 0009). The smallest track there is for now:
// the engine has a fixed number of them (EngineConfig::tracks), made at
// construction, each with
//   - a source: nothing, device inputs (one channel, or a stereo pair of
//     neighbouring channels), or the master output (resampling);
//   - a monitor switch: the source is heard through the track;
//   - a rolling ListenBuffer of the last 30 s of the source, while the
//     source is live (inputs or master). A track without one has no buffer.
// Later issues grow it: STOP keeping a take (#14), a selected track (ADR
// 0027), the track's sounds.
//
// The audio thread sees the tracks through a ListenSet: an immutable
// snapshot of every track's source, monitor switch and buffer, swapped in
// through a SnapshotExchange like ProjectSnapshot (see Engine).

#include <pun/engine/listen_buffer.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

enum class SourceKind : std::uint8_t {
    none,   // no live source: no buffer (e.g. a track whose sound was loaded)
    input,  // device input channels, as indexed in render()'s input buffers
    master, // the master output, stereo, as rendered (resampling)
};

struct TrackSource {
    SourceKind kind = SourceKind::none;
    std::uint32_t first_channel = 0; // input: the (first) input channel
    std::uint32_t channels = 0;      // input: 1 (mono) or 2 (first_channel, first_channel + 1); master: 2

    [[nodiscard]] static constexpr TrackSource none() noexcept { return {}; }
    [[nodiscard]] static constexpr TrackSource mono(std::uint32_t channel) noexcept
    {
        return {SourceKind::input, channel, 1};
    }
    [[nodiscard]] static constexpr TrackSource stereo(std::uint32_t first_channel) noexcept
    {
        return {SourceKind::input, first_channel, 2};
    }
    [[nodiscard]] static constexpr TrackSource master() noexcept { return {SourceKind::master, 0, 2}; }

    // A source that is listened to (gets a buffer).
    [[nodiscard]] constexpr bool live() const noexcept { return kind != SourceKind::none; }
    [[nodiscard]] constexpr bool valid() const noexcept
    {
        switch (kind) {
        case SourceKind::none: return true;
        case SourceKind::input: return channels == 1 || channels == 2;
        case SourceKind::master: return channels == 2;
        }
        return false;
    }

    friend constexpr bool operator==(const TrackSource&, const TrackSource&) noexcept = default;
};

// One track as the audio thread sees it.
struct TrackListen {
    TrackSource source;
    bool monitor = false;
    std::shared_ptr<ListenBuffer> buffer; // set while the source is live and the engine is prepared
    std::uint32_t take_bars = 4;          // STOP keeps this many bars (issue #14); 1, 2, 4 or 8
};

// Every track; built on the control side, read by the audio thread.
struct ListenSet {
    std::vector<TrackListen> tracks;
};

} // namespace pun::engine
