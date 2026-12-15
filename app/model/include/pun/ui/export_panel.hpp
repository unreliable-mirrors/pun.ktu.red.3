// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The EXPORT panel (issue #160; ADR 0182, 0074): the plain part, unit tested
// without a window. The app's ExportPanel (app/src/ui/ExportPanel) draws it
// above the SONG CHAIN; ExportJob runs the render and the writer on a worker.
//
// - EXPORT on the chain's line opens the panel upward, above the chain.
// - What it holds: the range (SONG / FROM SEL / STEP / SCENE with N bars),
//   the format (WAV 16 / 24 / 32F, FLAC 16 / 24, MP3 320, OPUS 128 / 192 /
//   256), the rate (SET / 44.1 / 48 / 96), STEMS and NORMALIZE, the tail (OFF / 2 S / 4 S / UNTIL SILENCE), the
//   length (m:ss at the set's tempo) and the estimated size, the folder with
//   CHANGE (this export only), and RENDER.
// - With an empty chain only SCENE is offered (the selected or playing
//   scene). FROM SEL and STEP need a selected step. A choice that isn't
//   offered now stays chosen (and remembered) but the render uses SONG, or
//   SCENE for the empty chain.
// - MP3 (issue #361, ADR 0386) has no rate above 48 kHz: 96 is dim and 48 is
//   used in its place, and a line says when SET is brought down.
// - Opus (issue #383, ADR 0409) is always 48 kHz: 48 is lit and the other
//   rates are dim (the choice stays, for the next format), and a line says
//   when SET isn't 48. Its size is an estimate (~).
// - RENDER: PREPARING n/N, then a percentage, fills the key; CANCEL stops it.
//   One export at a time.
// - The choices (not the folder, not the scene's bars) are remembered in the
//   app's settings (export-settings.txt), not the set.
//
// Message thread only.

#include <pun/engine/export_render.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

enum class ExportRangeChoice : std::uint8_t { song, from_sel, step, scene };
enum class ExportFormatChoice : std::uint8_t { wav16, wav24, wav32f, flac16, flac24, mp3_320, opus128, opus192, opus256 };
enum class ExportRateChoice : std::uint8_t { set, r44100, r48000, r96000 };
enum class ExportTailChoice : std::uint8_t { off, s2, s4, until_silence };

inline constexpr std::size_t export_range_count = 4;
inline constexpr std::size_t export_format_count = 9;
inline constexpr std::size_t export_rate_count = 4;
inline constexpr std::size_t export_tail_count = 4;

// What the panel's choices are (the defaults are ADR 0182's: WAV 24 at the
// set's rate, no stems, no normalize, no tail).
struct ExportChoices {
    ExportRangeChoice range = ExportRangeChoice::song;
    ExportFormatChoice format = ExportFormatChoice::wav24;
    ExportRateChoice rate = ExportRateChoice::set;
    ExportTailChoice tail = ExportTailChoice::off;
    bool stems = false;
    bool normalize = false;
    friend bool operator==(const ExportChoices&, const ExportChoices&) = default;
};

// The buttons' words: "SONG", "FROM SEL", "STEP", "SCENE"; "WAV 16" ...
// "FLAC 24", "MP3 320", "OPUS 128" ... "OPUS 256"; "SET", "44.1", "48", "96"; "OFF", "2 S", "4 S", "UNTIL SILENCE".
[[nodiscard]] std::string_view export_range_word(ExportRangeChoice c) noexcept;
[[nodiscard]] std::string_view export_format_word(ExportFormatChoice c) noexcept;
[[nodiscard]] std::string_view export_rate_word(ExportRateChoice c) noexcept;
[[nodiscard]] std::string_view export_tail_word(ExportTailChoice c) noexcept;

// The format's parts: FLAC, MP3, Opus or WAV, its bits (16, 24, 32 float; MP3
// and Opus take the floats), Opus's bit rate (0 for the others); lossy: MP3
// or Opus.
[[nodiscard]] bool export_is_flac(ExportFormatChoice c) noexcept;
[[nodiscard]] bool export_is_mp3(ExportFormatChoice c) noexcept;
[[nodiscard]] bool export_is_opus(ExportFormatChoice c) noexcept;
[[nodiscard]] bool export_is_lossy(ExportFormatChoice c) noexcept;
[[nodiscard]] int export_opus_kbps(ExportFormatChoice c) noexcept;
[[nodiscard]] int export_format_bits(ExportFormatChoice c) noexcept;
// Hz, or 0 for the set's rate.
[[nodiscard]] double export_rate_hz(ExportRateChoice c) noexcept;
// The rate used for a format: the choice, or 48 for 96 with MP3 and for any
// rate with Opus (the choice stays, for the next WAV or FLAC).
[[nodiscard]] ExportRateChoice export_effective_rate(ExportFormatChoice format, ExportRateChoice rate) noexcept;
// Why a rate isn't offered for a format: "MAX 48" under 96 with MP3, "ONLY
// 48" under the rates but 48 with Opus, else "".
[[nodiscard]] std::string_view export_rate_reason(ExportFormatChoice format, ExportRateChoice rate) noexcept;
// The line when MP3 or Opus can't go out at the set's rate: "MP3 AT 48 KHZ
// (SET IS 96)", "OPUS AT 48 KHZ (SET IS 44.1)".
// `out_rate`: the rate it goes out at (platform::export_rate).
[[nodiscard]] std::string export_rate_note(const ExportChoices& choices, double set_rate, double out_rate);
// The fixed tail in seconds (0 for OFF and UNTIL SILENCE).
[[nodiscard]] double export_tail_seconds(ExportTailChoice c) noexcept;

// ---------------------------------------------------------------------------
// The settings file (export-settings.txt): `key=value` lines. Unknown keys
// and bad values are ignored (their defaults stay), so an older or newer
// file still reads.

[[nodiscard]] std::string export_choices_text(const ExportChoices& choices);
[[nodiscard]] ExportChoices parse_export_choices(std::string_view text);

// ---------------------------------------------------------------------------
// What is offered now

struct ExportRangeOptions {
    std::array<bool, export_range_count> offered{};
    std::array<std::string, export_range_count> reasons{}; // why not: "NO CHAIN", "NO STEP", "NO SCENE"
    ExportRangeChoice effective = ExportRangeChoice::song;  // what RENDER exports
    bool can_render = false;
    std::string render_reason; // why RENDER is greyed ("NOTHING TO EXPORT", "EXPORTING")
    friend bool operator==(const ExportRangeOptions&, const ExportRangeOptions&) = default;
};
// `chosen`: the panel's choice; `selected`: a selected chain step (at 400);
// `has_scene`: there is a selected or playing scene; `running`: an export runs.
[[nodiscard]] ExportRangeOptions export_range_options(ExportRangeChoice chosen, bool chain_empty, bool selected,
                                                      bool has_scene, bool running);

// The range's music in seconds (SONG all the steps, bars x repeat; FROM SEL
// from the selected step to the end; STEP the selected one; SCENE
// `scene_bars`), at its scenes' tempos and ramps (issue #339),
// as the export renders it; 0 for a range with nothing in it.
[[nodiscard]] double export_range_seconds(ExportRangeChoice effective, const ViewModel& model,
                                          std::optional<std::size_t> selected, engine::SceneId scene,
                                          std::uint32_t scene_bars);

// The length: "3:24" (the music, plus a fixed tail), "3:24 + TAIL" (until
// silence: up to 30 s more).
[[nodiscard]] std::string export_length_text(double music_seconds, ExportTailChoice tail);
// The size: "820 KB", "41 MB", "1.2 GB" (1024-based); "~" before it when
// it is an estimate (FLAC, Opus, or a tail until silence).
[[nodiscard]] std::string export_size_text(std::uint64_t bytes, bool approximate);
// The seconds the size is estimated for: the music, the fixed tail, and
// for UNTIL SILENCE its shortest (0.5 s).
[[nodiscard]] double export_estimate_seconds(double music_seconds, ExportTailChoice tail) noexcept;
// The scene's bars: "8 BARS", "1 BAR".
[[nodiscard]] std::string export_bars_text(std::uint32_t bars);
// - / + on the scene's bars: 1..256.
[[nodiscard]] std::uint32_t export_bars_after(std::uint32_t bars, int delta) noexcept;
inline constexpr std::uint32_t export_max_bars = 256;

// The folder, shortened to `max_chars` (UTF-8 characters): the root, "...",
// and as many of the last folders as fit (at least the last, cut).
[[nodiscard]] std::string shorten_folder(std::string_view folder, std::size_t max_chars);

// The note when stems are on and the master COMP or LIMIT is on (0182: the
// stems then add up to the master's input, not the master file). Not for MP3
// or Opus (`lossy`), whose stems add up only roughly.
[[nodiscard]] std::string export_stems_note(bool stems, bool master_comp_on, bool master_limit_on, bool lossy = false);
// Issue #177 (ADR 0203): the export renders the set as captured, solo
// included; while any track is soloed the length line says so: "SOLO ON"
// ("" otherwise).
[[nodiscard]] std::string export_solo_note(bool any_solo);

// ---------------------------------------------------------------------------
// The render

// What the engine renders (range, tail, the rate, stems). `scene`: SCENE's
// scene; `scene_bars`: its bars.
[[nodiscard]] engine::ExportSettings export_render_settings(const ExportChoices& choices, ExportRangeChoice effective,
                                                            std::optional<std::size_t> selected, engine::SceneId scene,
                                                            std::uint32_t scene_bars, double set_rate);

// Each engine track's stem name and number, as the TRACKS row shows them
// (its position from 1, its name or "TRACK NN"); a track not on the row
// gets its engine number and "TRACK NN".
struct ExportTrackName {
    int number = 1;
    std::string name;
    friend bool operator==(const ExportTrackName&, const ExportTrackName&) = default;
};
[[nodiscard]] std::vector<ExportTrackName> export_track_names(const engine::SetRow& row, std::size_t tracks);

// Where an export is (the worker's, read on the message thread).
enum class ExportJobPhase : std::uint8_t { idle, preparing, rendering, writing, finished };
struct ExportRunProgress {
    ExportJobPhase phase = ExportJobPhase::idle;
    std::uint64_t prepare_done = 0;
    std::uint64_t prepare_total = 0;
    std::int64_t frames_done = 0;
    std::int64_t frames_total = 0;
    float write_fraction = 0.0f; // the writer's second pass (normalize)
    bool two_pass = false;       // normalize: the render is 80%, the second pass 20%
    friend bool operator==(const ExportRunProgress&, const ExportRunProgress&) = default;
};
// 0..100 over the render (and the second pass).
[[nodiscard]] int export_percent(const ExportRunProgress& p) noexcept;
// How much of the RENDER key is filled, 0..1: PREPARING's n/N, then the percent.
[[nodiscard]] float export_fill(const ExportRunProgress& p) noexcept;
// The key's word: "RENDER", "PREPARING 3/10", "RENDER 42%".
[[nodiscard]] std::string export_render_text(const ExportRunProgress& p);

// The message slot: "EXPORTED <name> (3:24)", "EXPORT FAILED: <reason>",
// "EXPORT CANCELLED".
[[nodiscard]] std::string export_done_text(std::string_view name, double seconds);
[[nodiscard]] std::string export_failed_text(std::string_view reason);
inline constexpr const char* export_cancelled_text = "EXPORT CANCELLED";

// ---------------------------------------------------------------------------
// Layout (the panel's own coordinates; it opens upward from the chain)

namespace export_panel {
inline constexpr int pad = 8;
inline constexpr int line_h = 44;
inline constexpr int gap = 4;
inline constexpr int group_gap = 16;
inline constexpr int label_w = 96;
inline constexpr int lines = 5; // issue #383: the rate has its own line under the formats
inline constexpr int height = pad + lines * line_h + (lines - 1) * pad + pad; // 268
inline constexpr int render_w = 256;
inline constexpr int close_w = 88;
inline constexpr int change_w = 112;
inline constexpr int cancel_w = 120;
inline constexpr int step_button_w = 44;
inline constexpr int bars_w = 112;
inline constexpr int stems_w = 112;
inline constexpr int normalize_w = 152;
inline constexpr int format_w = 100;
} // namespace export_panel

struct ExportPanelLayout {
    int width = 0;
    Rect range_label;
    std::array<Rect, export_range_count> range{};
    Rect bars_minus, bars, bars_plus;
    Rect info; // the length and size; the stems note under them
    Rect close;
    Rect format_label;
    std::array<Rect, export_format_count> format{};
    Rect rate_label;
    std::array<Rect, export_rate_count> rate{};
    Rect tail_label;
    std::array<Rect, export_tail_count> tail{};
    Rect stems, normalize;
    Rect folder_label, folder, change, cancel;
    Rect render; // lines 4 and 5, at the right
};
[[nodiscard]] ExportPanelLayout layout_export_panel(int width) noexcept;

} // namespace pun::ui
