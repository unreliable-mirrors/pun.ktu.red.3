// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// An MP3 file read back, for EXPORT's tests (issue #361, ADR 0386): its
// ID3v2 tag, every frame's header, LAME's header, and its audio decoded by
// JUCE's software decoder, which only the tests compile.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace pun::test {

struct Mp3File {
    // The text frames of the ID3v2 tag, as UTF-8, by name ("TIT2").
    std::map<std::string, std::string> tag;
    std::size_t tag_bytes = 0;
    // Every frame up to the end of the file, the header frame first.
    struct Frame {
        int kbps = 0;
        int rate = 0;
        int channels = 0;
        std::size_t bytes = 0;
    };
    std::vector<Frame> frames;
    bool whole = false; // the frames end where the file does
    // LAME's header.
    std::uint32_t header_frames = 0; // the audio frames it says there are
    std::uint32_t header_bytes = 0;  // the file's size without the tag
    int delay = 0;
    int padding = 0;
    // The audio, without the encoder's and the decoder's delay and the
    // padding: what a player that reads the header plays.
    double rate = 0.0;
    std::vector<float> l, r;
};

[[nodiscard]] Mp3File read_mp3(const std::filesystem::path& path);

} // namespace pun::test
