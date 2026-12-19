// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// IMPORT... (issue #199, ADR 0223): an SFZ or Decent Sampler instrument as
// the track's sound A KEYMAP, the plain part, unit tested without a window.
// The parsers are the platform's (import_sfz, import_dspreset: an
// ImportResult); the app's SoundPickerPanel runs them off the message
// thread and draws the flow from this.
//
// - The file filter (the chooser's) and the drop's test: .sfz or .dspreset,
//   any case.
// - ImportedSound: what a parse gave, in the model's terms (the app copies
//   the ImportResult into it).
// - ImportFlow: IDLE -> PARSING (IMPORTING... in the message slot) ->
//   ASKING (over the 1 GB budget: OK / CANCEL) -> applied -> REPORT (the
//   report's lines, a page at a time, OK), or back to IDLE (failed,
//   cancelled, or nothing to report).
// - plan_import(): the TrackSound an import makes of the track: A the
//   keymap (published through Keymap::make by the engine's restore), the
//   AMP envelope when the file sets one; B, the filter, FM, the chains and
//   the modulators stay. Applied, it is a step of the set's UNDO (issue #456).
// - The words: IMPORTED <NAME> · N ZONES, CAN'T IMPORT: <reason>, the
//   question and its sizes.
// - SHAPE's keymap view: the zone count and key span ("KEYMAP · 120 ZONES ·
//   A-1 TO C7"), and the zones' ranges in lanes for the key-span bar.
//
// Message thread only.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/frame_layout.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// The system chooser's filter, and what a drop imports.
inline constexpr std::string_view import_file_patterns = "*.sfz;*.dspreset";
enum class ImportKind : std::uint8_t { none, sfz, dspreset };
[[nodiscard]] ImportKind import_kind(const std::filesystem::path& path);
[[nodiscard]] inline bool is_import_file(const std::filesystem::path& path) { return import_kind(path) != ImportKind::none; }

// Issue #274 (Android): IMPORT... picks the instrument's folder, since
// Android's picker gives a picked file but not the samples beside it. The
// files copied in: instruments (.sfz, .dspreset), SFZ includes (.sfzh) and
// audio.
[[nodiscard]] bool is_import_folder_file(std::string_view name);
// The instrument to import among a copied folder's files (paths under
// `folder`): the least deep, then the first by name; nullopt when none.
[[nodiscard]] std::optional<std::filesystem::path> import_file_in(const std::filesystem::path& folder,
                                                                  std::vector<std::filesystem::path> files);

// Past this much audio an import asks first (ADR 0223; the platform's
// import_audio_budget_bytes, checked equal in the app).
inline constexpr std::uint64_t import_budget_bytes = std::uint64_t{1} << 30;

struct ImportedSound {
    bool ok = false;
    std::string error;                // not ok: why
    std::string name;                 // the instrument's (the file's stem)
    std::vector<engine::KeymapZone> zones;
    std::optional<engine::AmpEnvelopeSettings> envelope;
    std::vector<std::string> report;  // what wasn't mapped, a line each
    std::uint64_t audio_bytes = 0;
};

// The track's name for an import: the name as a sound's (sanitize_sound_name:
// upper case, at most 16); "IMPORT" when nothing is left of it.
[[nodiscard]] std::string import_track_name(std::string_view name);

// "1.4 GB", "820 MB", "12 KB".
[[nodiscard]] std::string audio_size_text(std::uint64_t bytes);
// The message slot's words.
[[nodiscard]] std::string importing_text(const std::filesystem::path& path); // "IMPORTING GRAND.SFZ..."
[[nodiscard]] std::string imported_text(std::string_view name, std::size_t zones); // "IMPORTED GRAND · 120 ZONES"
[[nodiscard]] std::string cant_import_text(std::string_view reason);           // "CAN'T IMPORT: <REASON>"
// The question's lines: "GRAND HAS 1.4 GB OF AUDIO", "MORE THAN 1 GB: IMPORT IT ANYWAY?".
[[nodiscard]] std::string ask_title_text(std::string_view name, std::uint64_t audio_bytes);
inline constexpr std::string_view ask_line_text = "MORE THAN 1 GB: IMPORT IT ANYWAY?";

// The TrackSound `sound` makes of `base` (the track as it is): sound A the
// keymap of its zones (none: `base` as is), the AMP envelope the file's
// when it has one. Everything else stays.
[[nodiscard]] TrackSound plan_import(const TrackSound& base, const ImportedSound& sound);

class ImportFlow {
public:
    enum class Stage : std::uint8_t { idle, parsing, asking, report };
    // What to do with a parse that came in.
    enum class Next : std::uint8_t { fail, ask, apply };

    [[nodiscard]] Stage stage() const noexcept { return stage_; }
    [[nodiscard]] bool busy() const noexcept { return stage_ == Stage::parsing || stage_ == Stage::asking; }

    // IMPORT... chose a file, or one was dropped: PARSING. False (nothing
    // changes) while another import is parsing or asking.
    bool begin(std::filesystem::path path);
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    // The parse is in: fail (IDLE; reason()), ask (over `budget`: ASKING),
    // or apply (the app applies, then calls applied()).
    Next parsed(ImportedSound sound, std::uint64_t budget = import_budget_bytes);
    [[nodiscard]] const ImportedSound& sound() const noexcept { return sound_; }
    [[nodiscard]] const std::string& reason() const noexcept { return reason_; }

    // ASKING: OK (true: the app applies, then applied()) or CANCEL (IDLE).
    bool answer(bool ok);

    // Applied with `zones` zones playing: REPORT when the report has lines,
    // else IDLE.
    void applied(std::size_t zones);
    [[nodiscard]] std::size_t zones() const noexcept { return zones_; }

    // Closed (the picker went, another track): IDLE, the parse's result
    // to be dropped.
    void cancel() noexcept;

    // REPORT: its lines, `per_page` at a time; MORE steps round; OK ends it.
    [[nodiscard]] const std::vector<std::string>& report() const noexcept { return sound_.report; }
    [[nodiscard]] std::size_t report_page() const noexcept { return page_; }
    [[nodiscard]] std::size_t report_pages(std::size_t per_page) const noexcept;
    void next_report_page(std::size_t per_page) noexcept;
    // The lines of the page shown: [first, first + count).
    [[nodiscard]] std::size_t first_line(std::size_t per_page) const noexcept;
    void dismiss() noexcept;

private:
    Stage stage_ = Stage::idle;
    std::filesystem::path path_;
    ImportedSound sound_;
    std::string reason_;
    std::size_t zones_ = 0;
    std::size_t page_ = 0;
};

// The box the question and the report show in, over the picker's tiles
// (`body`): the buttons at its bottom right (OK; asking: CANCEL left of it;
// a report of more lines than fit: MORE n/m), the title and the lines that
// fit (report: `lines` given) to their left.
namespace import_box {
inline constexpr int pad = 12;
inline constexpr int title_h = 32;
inline constexpr int line_h = 22;
inline constexpr int button_h = 56; // less in a low box, never under its room
inline constexpr int button_w = 160;
inline constexpr int more_w = 160;
inline constexpr int gap = 6;
} // namespace import_box

struct ImportBoxLayout {
    Rect box;
    Rect title;
    std::vector<Rect> lines; // the report lines' rows that fit (asking: one, the question)
    Rect ok;
    Rect cancel; // asking only
    Rect more;   // a report with more lines than fit
    std::size_t per_page = 1;
};
[[nodiscard]] ImportBoxLayout layout_import_box(const Rect& body, bool asking, std::size_t lines);

// ---------------------------------------------------------------------------
// SHAPE's keymap view (read-only until the keymap editor, issue #201)

struct KeymapSpan {
    std::size_t zones = 0;
    int key_lo = 0;
    int key_hi = 0;
};
[[nodiscard]] KeymapSpan keymap_span(const engine::Keymap& keymap) noexcept;
// "KEYMAP · 120 ZONES · A-1 TO C7" (note_name: C3 = 60); "KEYMAP · 1 ZONE · C3".
[[nodiscard]] std::string keymap_text(const engine::Keymap& keymap);

// The key-span bar: the keys drawn (from the span's C to its B, whole
// octaves), and each zone's key range in a lane: zones whose ranges overlap
// (velocity layers, round robins) stack, at most `max_lanes` (the rest share
// the last).
struct KeymapBar {
    int key_lo = 0;
    int key_hi = 0;
    int lane = 0;
};
struct KeymapBars {
    int first_key = 0; // a C
    int last_key = 0;  // a B
    int lanes = 0;
    std::vector<KeymapBar> zones; // in zone order
};
[[nodiscard]] KeymapBars keymap_bars(const engine::Keymap& keymap, int max_lanes = 8);

} // namespace pun::ui
