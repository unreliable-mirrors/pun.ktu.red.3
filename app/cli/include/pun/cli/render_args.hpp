// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// punk-render's plain part (issue #469, ADR 0492): the command line read
// into options, the range and the output's name worked out for a set, the
// warnings and the progress text. No JUCE, no files: unit tested in
// tests_app_fast; the program (app/cli/src/punk_render_main.cpp) reads the
// set, runs EXPORT's job and writes the files.
//
//   punk-render [options] <set.punk3> [<set.punk3> ...]
//
// The options are EXPORT's choices (ui::ExportChoices), so the render is
// EXPORT's: --range, --bars, --format, --rate, --tail, --stems, --normalize;
// and the program's own: -o / --out, --out-dir, --overwrite, -q / --quiet,
// -h / --help, --version. `--name value` and `--name=value` both work; `--`
// ends the options. Values are case-insensitive. An option given twice
// keeps the last value.
//
// --bpm <tempo> (issue #470): the set at another tempo, its scenes' TEMPOs
// scaled with it (apply_tempo); the default name gets " <tempo> BPM".
//
// --mute / --solo (issue #471): track lists, comma-separated, repeatable
// (apply_mute_solo).
//
// Several sets (issue #472): `punk-render a.punk3 b.punk3 ...` renders them
// one after another with the same options; a set that fails doesn't stop
// the others. -o names one file: with several sets it is an argument error.
// The same path given twice is rendered twice (the second file numbered
// " 2", as EXPORT names it; or replaced with --overwrite). At the end, with
// more than one set and unless --quiet, summary_text() on stderr; the exit
// code is the worst one (worst_exit).
//
// --info (issue #473, set_info.hpp): each set as a line of JSON, nothing
// rendered. With it the render-only options (-o, --out-dir, --range,
// --bars, --format, --rate, --tail, --stems, --normalize, --overwrite) are
// an argument error; --bpm, --mute and --solo are applied and shown.

#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/export_panel.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::cli {

// Exit codes (ADR 0492).
inline constexpr int exit_done = 0;
inline constexpr int exit_failed = 1;    // a render or a write failed
inline constexpr int exit_usage = 2;     // bad arguments, or a set that can't be read
inline constexpr int exit_cancelled = 130; // Ctrl+C

// The rate `--rate set` renders at. A set holds no rate: the app's SET is
// its audio device's. Without a device, punk-render renders at 48 kHz, the
// engine's own default (and the app's when no device runs).
inline constexpr double set_rate_hz = 48000.0;

enum class RangeKind : std::uint8_t { unset, song, from, step, scene };

struct RangeArg {
    RangeKind kind = RangeKind::unset; // unset: SONG, or SCENE 1 when the chain is empty
    std::size_t number = 0;            // from, step, scene: counted from 1
    friend bool operator==(const RangeArg&, const RangeArg&) = default;
};

struct RenderArgs {
    std::vector<std::string> sets; // the set paths, UTF-8, in order
    std::string out;               // -o: the mix's file (UTF-8); empty: named as EXPORT names it
    std::string out_dir;           // --out-dir (UTF-8); empty: `exports` beside the set
    RangeArg range;
    std::uint32_t bars = 0;   // --bars: 1..256; 0: the scene's length
    std::optional<double> bpm; // --bpm: the set's tempo for this render (set_tempo_min_bpm..max)
    ui::ExportChoices choices; // format, rate, tail, stems, normalize (its `range` is not used)
    // --mute / --solo (issue #471): track numbers from 1, as the row shows
    // them, in the order given (repeats accumulate).
    std::vector<std::size_t> mute;
    std::vector<std::size_t> solo;
    bool overwrite = false;
    bool quiet = false;
    // --info (issue #473): print each set as JSON, render nothing.
    bool info = false;
    // The render-only options given (-o, --format, ...), as typed: refused
    // with --info.
    std::vector<std::string> render_only;
    bool help = false;
    bool version = false;
};

struct ParseResult {
    RenderArgs args;
    std::string error; // empty when the command line is good
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// The arguments after the program's name, UTF-8. --help and --version need
// no set; otherwise at least one set is needed (-o: exactly one; --info:
// none of the render's options).
[[nodiscard]] ParseResult parse_render_args(const std::vector<std::string>& arguments);

// The exit code of a run of several sets: the worst one, 130 > 2 > 1 > 0.
[[nodiscard]] int worst_exit(int a, int b) noexcept;

// A set that failed, for the summary: its path as given, and why.
struct SetFailure {
    std::string set;    // UTF-8, as given
    std::string reason; // "not found", "EXPORT FAILED: ...", ...
};

// The summary of several sets, on stderr: "3 RENDERED" when all were;
// "2 RENDERED, 1 FAILED: <set>: <reason>", the failures in order, joined
// with "; "; after Ctrl+C, the sets not started: ", 2 NOT RENDERED
// (CANCELLED)".
[[nodiscard]] std::string summary_text(std::size_t rendered, const std::vector<SetFailure>& failures,
                                       std::size_t not_rendered = 0);

// --help's text.
[[nodiscard]] std::string usage_text();
// --version's line: "punk-render 3.0.3".
[[nodiscard]] std::string version_text(std::string_view version);

// "song", "from:3", "step:2", "scene:1"; "" when unset.
[[nodiscard]] std::string range_text(const RangeArg& range);
// "wav24", ... as --format takes them.
[[nodiscard]] std::string_view format_name(ui::ExportFormatChoice format) noexcept;

// What the range is for a set: EXPORT's effective range, the chain step
// (0-based) or the scene and its bars. An error when the set doesn't have
// the step or scene, when --bars is given without a scene, or when the set
// has nothing to render.
struct ResolvedRange {
    ui::ExportRangeChoice effective = ui::ExportRangeChoice::song;
    std::optional<std::size_t> step; // from, step: 0-based
    engine::SceneId scene = engine::no_scene;
    std::uint32_t bars = 0; // scene: 0, its own length
    std::string error;
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};
[[nodiscard]] ResolvedRange resolve_range(const RenderArgs& args, const engine::SetState& set);

// --mute / --solo applied to the set read (issue #471, ADR 0492), as
// tapping the track's MUTE/SOLO button would (ADR 0332): --solo n puts
// track n in SOLO (solo on, mute off), --mute n in MUTE (mute on, solo
// off); the solos first, then the mutes, so a track in both is muted. Other
// tracks keep the set's own MUTE and SOLO. Track n is the row's n-th track
// (the stems' numbers); a set without a row: engine track n. An error, the
// set unchanged, when the set doesn't have a track.
[[nodiscard]] std::string apply_mute_solo(const RenderArgs& args, engine::SetState& set);

// The tracks as the row numbers them (the stems' numbers, --mute/--solo's,
// --info's, the SPEECH warning's): track n (from 1) is engine track
// row_tracks(set)[n - 1]. A set without a row: the engine's tracks up to
// the last that holds anything (as the app shows it: at least one).
[[nodiscard]] std::vector<std::size_t> row_tracks(const engine::SetState& set);

// Engine track `engine_track`'s number on the row (from 1); none when the
// row doesn't show it.
[[nodiscard]] std::optional<std::size_t> row_number(const std::vector<std::size_t>& row, std::size_t engine_track);

// Where the mix goes: the folder, and its name without the extension (empty:
// EXPORT's `<set> <yyyy-mm-dd hhmm>`). `default_folder`: EXPORT's (`exports`
// beside the set); `extension`: the format's (".wav"). With -o, the file's
// extension must be the format's (it is added when the name has none).
struct OutputTarget {
    std::filesystem::path folder;
    std::string base_name; // UTF-8
    std::string error;
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};
[[nodiscard]] OutputTarget output_target(const RenderArgs& args, const std::filesystem::path& default_folder,
                                         std::string_view extension);

// A UTF-8 string as a path, and back.
[[nodiscard]] std::filesystem::path utf8_path(std::string_view s);
[[nodiscard]] std::string path_utf8(const std::filesystem::path& p);

// A tempo as the file name and messages show it: no trailing zeros, at
// most 3 decimals ("128", "92.5").
[[nodiscard]] std::string tempo_text(double bpm);

// --bpm on the set read, before the render (the file is not changed): the
// set's tempo becomes `bpm`, and each scene's TEMPO is scaled by the same
// ratio (new / old), so jumps and ramps keep their shape; RAMP's bars stay.
// The rest follows the tempo as in the app (KEEP PITCH sounds take it on
// restore, synced LFOs and delays from the clock). A scaled TEMPO outside
// the set's range (20-300) is clamped to it; the returned warnings name
// each one: "SCENE 2 TEMPO 450 BPM: PLAYED AT 300".
[[nodiscard]] std::vector<std::string> apply_tempo(engine::SetState& set, double bpm);

// The warnings for a set (on stderr; the render goes on): each SPEECH sound
// with a text it has no saved render of (its own, or a clip's on its track
// in some scene), silent as in the app until it is sung again:
//   "SPEECH: T03 A HAS WORDS NOT SUNG YET: SILENT"
// (the track as the row numbers it, row_tracks; "T--" for a track the row
// doesn't show; the sound A or B).
[[nodiscard]] std::vector<std::string> speech_warnings(const engine::SetState& set);

// The progress line: "PREPARING 3/10" ("PREPARING" before its count is
// known), then "42%"; "" while idle.
[[nodiscard]] std::string progress_text(const ui::ExportRunProgress& progress);

} // namespace pun::cli
