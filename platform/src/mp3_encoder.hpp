// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One MP3 file (issue #361, ADR 0386), encoded by LAME: constant 320 kbps,
// joint stereo, LAME's high quality setting, 44.1 or 48 kHz. Platform's own
// (the ExportWriter's), not part of its interface.
//
// The file: an ID3v2.3 tag (title and album, UTF-16), the LAME header frame,
// the audio. The header, which holds the encoder's delay and padding, is
// known only at the end: its frame is written empty first and filled in by
// finish(), so the stream must be able to go back.
//
// Only LAME's float input is used, at the rate it encodes (no resampling in
// it), with the buffer sizes its API asks for. Samples are clipped to +-1 and
// NaN becomes 0 before they reach it.

#include <juce_core/juce_core.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

struct lame_global_struct;

namespace pun::platform {

class Mp3Encoder {
public:
    Mp3Encoder();
    ~Mp3Encoder();
    Mp3Encoder(const Mp3Encoder&) = delete;
    Mp3Encoder& operator=(const Mp3Encoder&) = delete;

    // Writes the tag. `out` must outlive the encoder's use. `title` and
    // `album` are UTF-8; an empty one is left out.
    bool open(juce::OutputStream& out, double rate, const std::string& title, const std::string& album);
    bool write(const float* left, const float* right, std::size_t frames);
    // The last frames, then the header. Nothing may be written after it.
    bool finish();

private:
    struct Close {
        void operator()(lame_global_struct* g) const noexcept;
    };
    bool put(int bytes); // encoded_'s first bytes (negative: LAME's error)

    std::unique_ptr<lame_global_struct, Close> lame_;
    juce::OutputStream* out_ = nullptr;
    juce::int64 header_at_ = 0;
    std::vector<float> left_, right_;
    std::vector<unsigned char> encoded_;
};

} // namespace pun::platform
