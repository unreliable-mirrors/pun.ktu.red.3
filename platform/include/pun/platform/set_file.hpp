#pragma once

// A set's file (issue #135, ADR 0166): `<name>.punset`, a zip holding
//   set.json    every setting, with "format": 1 (engine::set_format)
//   samples/    each sound's audio as 32-bit float WAV at its own rate and
//               channels, stored (not deflated): 0001.wav, 0002.wav, ...
//               A sample used by several sounds (A and B, or two tracks:
//               the same engine sample) is written once (issue #136).
//
// set.json has one object per SetState section (set_state.hpp):
//   { "format": 1, "app": "pun.ktu.red.3",
//     "transport": { "tempo_bpm": 120.0, "beats_per_bar": 4, "beat_unit": 4 },
//     "samples": [ { "name": "0001.wav", "sample_rate": 48000.0,
//                    "channels": 2, "frames": 96000 }, ... ],
//     "tracks": [ <track>, ... ] }      track 1 first
// with
//   <track> = { "a": <sound>, "b": <sound>,
//     "amp": { "attack_seconds", "decay_seconds", "sustain_level", "release_seconds" },
//     "filter": { "type": "off" | "low_pass" | "high_pass" | "band_pass",
//                 "cutoff_hz", "resonance", "env_octaves" },
//     "resampler": "sinc" | "linear", "may_play_uncached": true,
//     "direction": "forward" | "reverse" | "ping_pong",
//     "tape": { "on", "length_seconds", "rewind_seconds", "mode": "restart" | "resume" },
//     "b_offset_semitones": 0, "balance": 0.5 }
//   <sound> = { "audio": "0001.wav" (absent: no sound), "shaped": true,
//     "shape": { "start", "end", "mode": "speed" | "bars" | "seconds",
//                "speed", "bars", "seconds", "tempo_bpm", "beats_per_bar" },
//     "loop": { "on", "start", "end", "crossfade_ms" },
//     "root": { "key", "fine_tune_cents", "by_hand", "hand_pitch", "hand_semitones" } }
// A missing section or field keeps its default; unknown ones are ignored;
// values out of range are clamped (engine::clamp_set_state). A sound naming
// a sample the zip doesn't hold, or one that can't be decoded, fails the
// read.
//
// Any thread but the audio thread (the saver thread, a loader thread).
// Nothing throws out of these: failures come back with a short reason in
// capitals, for the message slot (NOT SAVED: <reason>, CAN'T OPEN: <reason>).

#include <pun/engine/set_state.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace pun::platform {

struct SetWriteResult {
    bool ok = false;
    std::string reason; // empty when ok

    explicit operator bool() const noexcept { return ok; }
};

struct SetReadResult {
    std::optional<engine::SetState> state; // set when the file was read
    std::string reason;                    // empty when read

    explicit operator bool() const noexcept { return state.has_value(); }
};

// The reasons a read or write gives.
namespace set_reason {
inline constexpr std::string_view not_found = "SET NOT FOUND";
inline constexpr std::string_view not_a_zip = "NOT A ZIP";
inline constexpr std::string_view no_set_json = "NO SET.JSON";
inline constexpr std::string_view broken_json = "BROKEN JSON";
inline constexpr std::string_view newer_version = "MADE BY A NEWER VERSION";
inline constexpr std::string_view cant_make_folder = "CAN'T MAKE THE FOLDER";
inline constexpr std::string_view cant_write = "CAN'T WRITE THE FILE";
inline constexpr std::string_view cant_replace = "CAN'T REPLACE THE FILE";
inline constexpr std::string_view missing_sample = "A SAMPLE IS MISSING";
inline constexpr std::string_view bad_sample = "A SAMPLE IS DAMAGED";
} // namespace set_reason

class SetFile {
public:
    // The file extension, with its dot.
    static constexpr std::string_view extension = ".punset";

    // Writes `state` to `<path>.tmp`, flushes it, then renames it over
    // `path` (made with its folder if missing). On failure `path` is left
    // as it was and the temporary file removed.
    static SetWriteResult write(const std::filesystem::path& path, const engine::SetState& state);

    // Reads and checks a set file. A newer format is refused.
    [[nodiscard]] static SetReadResult read(const std::filesystem::path& path);

    // set.json's text for a state, and a state from it (the JSON half of
    // write and read; exposed for tests). from_json has no samples: every
    // sound comes back without audio (and so empty, once clamped).
    [[nodiscard]] static std::string to_json(const engine::SetState& state);
    [[nodiscard]] static SetReadResult from_json(std::string_view json);
};

} // namespace pun::platform
