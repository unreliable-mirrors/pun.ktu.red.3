// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// An Ogg Opus file read back, for EXPORT's tests (issue #383, ADR 0409): its
// pages (libogg), its OpusHead and OpusTags headers, and its audio decoded by
// libopus, the pre-skip dropped and the end trimmed at the last granule
// position, as RFC 7845 says a player does.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace pun::test {

struct OpusFile {
    bool whole = false;       // every byte in a page with a good CRC, one stream, the last page ends it
    std::size_t pages = 0;
    std::uint32_t serial = 0;
    // OpusHead.
    int version = 0;
    int channels = 0;
    int pre_skip = 0;
    std::uint32_t input_rate = 0;
    int output_gain = 0; // Q7.8 dB
    int mapping_family = -1;
    // OpusTags.
    std::string vendor;
    std::map<std::string, std::string> tags; // by name, in capitals
    // The audio packets.
    std::size_t packets = 0;
    std::size_t stereo_packets = 0;
    std::size_t fullband_packets = 0;
    std::size_t audio_bytes = 0;   // the packets' bytes
    std::int64_t last_granule = 0; // at 48 kHz, the pre-skip included
    // The audio at 48 kHz: what a player plays.
    std::vector<float> l, r;
};

[[nodiscard]] OpusFile read_opus(const std::filesystem::path& path);

} // namespace pun::test
