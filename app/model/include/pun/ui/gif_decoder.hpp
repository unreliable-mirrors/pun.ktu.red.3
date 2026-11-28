// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The VISUALS' GIFs (ADR 0076; issue #89): a small GIF decoder of our own
// (GIF87a / GIF89a, LZW, local and global palettes, interlacing,
// transparency, the three disposal methods), and what the visuals keep of a
// GIF: every frame composed, made monochrome (luminance, Rec. 601), fitted
// to 512 x 512 and sampled down to 256 frames, plus which frame changes
// would flash (NO STROBE). JUCE's GIF loader decodes only the first frame,
// hence this one. Plain C++, no JUCE: unit tested; the app runs it on a
// worker thread (never the audio, message or GL thread).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pun::ui::gif {

// The limits (ADR 0076, scripts/make-default-gifs.ps1).
inline constexpr std::size_t max_file_bytes = 16u * 1024u * 1024u; // a bigger file is refused
inline constexpr int max_side = 512;                               // frames are fitted inside 512 x 512
inline constexpr std::size_t max_frames = 256;                     // longer GIFs are sampled down evenly
// The GIF's own canvas: past this the composition alone would take too much
// memory (one byte a pixel), so the file is refused as too big.
inline constexpr int max_canvas_side = 4096;

// A flash between two frames (NO STROBE, 0076): more than a quarter of the
// pixels change by more than 20% of the full range.
inline constexpr int flash_delta = 51;            // of 255
inline constexpr double flash_area = 0.25;

enum class Error : std::uint8_t {
    none,
    too_big,     // over 16 MB, or a canvas past max_canvas_side: "GIF TOO BIG · 16 MB MAX"
    not_gif,     // no GIF header: "NOT A GIF"
    broken,      // truncated or malformed data, or no frame: "GIF IS BROKEN"
};

// The red one-line message for an error (0070's message slot).
[[nodiscard]] std::string error_message(Error error);

// The decoded GIF as the visuals keep it.
struct Frames {
    int width = 0;                       // after fitting (<= 512)
    int height = 0;
    int source_width = 0;                // the GIF's own canvas
    int source_height = 0;
    std::size_t source_frames = 0;       // frames in the file
    std::vector<std::vector<std::uint8_t>> frames; // luminance, width * height each, top row first
    std::vector<int> delays_ms;          // each kept frame's own delay (informative: the tempo drives them)
    std::vector<bool> flash;             // flash[i]: the change from frame i - 1 (cyclic) to frame i flashes
    [[nodiscard]] bool empty() const noexcept { return frames.empty(); }
    [[nodiscard]] std::size_t count() const noexcept { return frames.size(); }
};

struct Result {
    std::optional<Frames> frames;
    Error error = Error::none;
};

// Decodes a whole GIF file's bytes: composes every frame, keeps max_frames of
// them (evenly sampled), monochrome and fitted.
[[nodiscard]] Result decode(std::span<const std::uint8_t> bytes);

// The pieces, for the tests.

// The size a w x h image is fitted to inside `side` x `side`, keeping its
// aspect, never enlarged (at least 1 x 1).
struct Size {
    int w = 0;
    int h = 0;
    friend bool operator==(const Size&, const Size&) = default;
};
[[nodiscard]] Size fit_size(int w, int h, int side = max_side) noexcept;

// Which of `total` frames are kept when at most `keep` may be: all of them,
// or `keep` indices spread evenly from the first.
[[nodiscard]] std::vector<std::size_t> sample_frames(std::size_t total, std::size_t keep = max_frames);

// An area-average downscale of a w x h luminance image to `to`.
[[nodiscard]] std::vector<std::uint8_t> downscale(const std::vector<std::uint8_t>& image, int w, int h, Size to);

// Whether the change from `a` to `b` (same size) flashes.
[[nodiscard]] bool is_flash(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) noexcept;

// A tiny GIF encoder for the tests (uncompressed-style LZW: a clear code
// every few codes), one global palette of up to 256 grey or RGB entries.
struct EncodeFrame {
    std::vector<std::uint8_t> indices; // w * h palette indices
    int delay_cs = 10;
    int disposal = 0;
    int transparent = -1;              // a palette index, or -1
    int left = 0, top = 0, w = 0, h = 0; // 0 w/h: the whole canvas
    bool interlaced = false;
};
[[nodiscard]] std::vector<std::uint8_t> encode_for_tests(int w, int h, const std::vector<std::uint32_t>& palette_rgb,
                                                         const std::vector<EncodeFrame>& frames);

} // namespace pun::ui::gif
