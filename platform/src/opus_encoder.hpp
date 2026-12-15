// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One Ogg Opus file (issue #383, ADR 0409), encoded by libopus through
// libopusenc: stereo at 48 kHz, VBR at the bit rate asked (unconstrained),
// complexity 10, signal MUSIC. Platform's own (the ExportWriter's), not part
// of its interface.
//
// The file: the OpusHead header (its pre-skip, the encoder's delay), the
// OpusTags comments (TITLE, ALBUM, ENCODER), the audio pages. The last page's
// granule position ends the audio at the last sample written, so a decoder
// drops the delay and the padding and gives back exactly what came in.
//
// Only 48 kHz goes in (libopusenc's resampler is never used). Samples are
// clipped to +-1 and NaN becomes 0 before they reach it. The stream's serial
// number is fixed: the same export gives the same bytes.

#include <juce_core/juce_core.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

struct OggOpusEnc;

namespace pun::platform {

class OpusFileEncoder {
public:
    OpusFileEncoder();
    ~OpusFileEncoder();
    OpusFileEncoder(const OpusFileEncoder&) = delete;
    OpusFileEncoder& operator=(const OpusFileEncoder&) = delete;

    // Writes the headers. `out` must outlive the encoder's use. `title` and
    // `album` are UTF-8; an empty one is left out. False for a rate other
    // than 48 kHz, a bit rate libopus refuses or a write that fails.
    bool open(juce::OutputStream& out, double rate, int kbps, const std::string& title, const std::string& album);
    bool write(const float* left, const float* right, std::size_t frames);
    // The last frames and pages. Nothing may be written after it.
    bool finish();

    // Where libopusenc's pages go (its callbacks' user data).
    struct Sink {
        juce::OutputStream* out = nullptr;
        bool failed = false;
    };

private:
    struct Close {
        void operator()(OggOpusEnc* e) const noexcept;
    };

    std::unique_ptr<OggOpusEnc, Close> enc_;
    Sink sink_;
    bool open_ = false;
    std::vector<float> interleaved_;
};

} // namespace pun::platform
