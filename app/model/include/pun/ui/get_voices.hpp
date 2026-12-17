// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// GET VOICES... (issue #394, ADR 0416): the plain part of the list of VOICES
// packs to download, unit tested without a window. The app's GetVoicesPanel
// draws it over the SOUND block; platform/voice_downloads.hpp reads the index
// and downloads.
//
// - layout_get_voices(): the title, CANCEL (while a download runs), the page
//   keys, CLOSE; the disclaimer under them; a row per pack; the line at the
//   bottom (what is happening, or why the list is empty).
// - VoicePackRow and its texts: the pack's name, its size, its voices and
//   how many of them are NC / RES / ARR / ? (ADR 0415's marks), and GET,
//   INSTALLED or UPDATE.

#include <pun/ui/frame_layout.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

namespace get_voices {
inline constexpr int pad = 8;
inline constexpr int gap = 6;
inline constexpr int key_h = 44;
inline constexpr int row_h = 56;
inline constexpr int line_h = 24;
inline constexpr int title_w = 200;
inline constexpr int close_w = 88;
inline constexpr int cancel_w = 120;
inline constexpr int page_w = 56;
inline constexpr int state_w = 160; // GET / INSTALLED / UPDATE / the progress, at a row's right
inline constexpr int remove_w = 120; // REMOVE / SURE?, left of it (issue #426)
// SURE? waits this long for the second tap, then is REMOVE again.
inline constexpr double sure_ms = 3000.0;
} // namespace get_voices

struct GetVoicesLayout {
    Rect title;
    Rect cancel; // CANCEL, left of the page keys (shown while a download runs)
    Rect up;
    Rect down;
    Rect close;
    Rect disclaimer;
    std::vector<Rect> rows; // a page's
    Rect line;
};
[[nodiscard]] GetVoicesLayout layout_get_voices(const Rect& area);

// The same words as SPEECH's line under a NEURAL voice (ADR 0415).
[[nodiscard]] std::string_view get_voices_disclaimer() noexcept;
inline constexpr std::string_view get_voices_title = "GET VOICES";
inline constexpr std::string_view get_voices_reading = "READING THE VOICES LIST...";
// The index unreachable (offline): one line; INSTALL PACK... still works.
inline constexpr std::string_view get_voices_offline =
    "OFFLINE OR THE VOICES LIST CAN'T BE REACHED: INSTALL PACK... STILL TAKES A PACK YOU DOWNLOADED";
inline constexpr std::string_view get_voices_empty = "NO VOICE PACKS IN THE LIST";
inline constexpr std::string_view get_voices_busy = "ONE DOWNLOAD AT A TIME: CANCEL THIS ONE FIRST";

enum class VoicePackRowState : std::uint8_t { get, installed, update };

struct VoicePackRow {
    std::string name; // "VOICES ENGLISH"
    std::uint64_t size = 0;
    std::size_t voices = 0;
    std::size_t nc = 0;      // non-commercial
    std::size_t research = 0; // RES
    std::size_t reserved = 0; // ARR
    std::size_t unknown = 0;  // ?
    VoicePackRowState state = VoicePackRowState::get;
    friend bool operator==(const VoicePackRow&, const VoicePackRow&) = default;
};

// "850 KB", "64 MB", "2.1 GB" (1000s; one decimal under 10).
[[nodiscard]] std::string download_size_text(std::uint64_t bytes);
// "64 MB · 12 VOICES · NC 2 · RES 3 · ARR 1 · ? 4" (a count of 0 left out).
[[nodiscard]] std::string voice_pack_row_detail(const VoicePackRow& row);
// "GET", "INSTALLED", "UPDATE".
[[nodiscard]] std::string_view voice_pack_state_text(VoicePackRowState state) noexcept;
// A row's place while it downloads: "42 %"; then "CHECKING", "INSTALLING".
[[nodiscard]] std::string download_percent_text(std::uint64_t done, std::uint64_t total);
// The line: "DOWNLOADING VOICES ENGLISH · 1.2 GB OF 2.1 GB".
[[nodiscard]] std::string downloading_text(std::string_view name, std::uint64_t done, std::uint64_t total);
// "VOICES ENGLISH NOT DOWNLOADED: CAN'T REACH THE VOICES · HTTP 404"; and
// "VOICES ENGLISH: DOWNLOAD CANCELLED".
[[nodiscard]] std::string download_failed_text(std::string_view name, std::string_view reason, std::string_view detail);
[[nodiscard]] std::string download_cancelled_text(std::string_view name);

// The page with `rows` rows of `count` and how many pages.
[[nodiscard]] std::size_t get_voices_pages(std::size_t count, std::size_t rows) noexcept;

// ---- REMOVE (issue #426, ADR 0451) ----------------------------------------------
//
// An installed pack's row (INSTALLED or UPDATE) has REMOVE left of its key;
// the first tap makes it SURE? for 3 s with the line saying what goes, a
// second tap within that time removes it (to the system's trash, else
// deleted). Not offered on the row of the pack downloading or installing.

// A row's parts: its name and detail, REMOVE, and its key at the right.
struct GetVoicesRowParts {
    Rect info;
    Rect remove;
    Rect key;
};
[[nodiscard]] GetVoicesRowParts layout_get_voices_row(const Rect& row);

inline constexpr std::string_view get_voices_remove = "REMOVE";
inline constexpr std::string_view get_voices_sure = "SURE?";
inline constexpr std::string_view get_voices_removing = "REMOVING";
// A REMOVE tapped while a download (or a removal) runs.
inline constexpr std::string_view get_voices_wait = "ONE THING AT A TIME: WAIT FOR THIS ONE TO FINISH";

// Whether a row in this state has REMOVE: INSTALLED and UPDATE.
[[nodiscard]] bool voice_pack_removable(VoicePackRowState state) noexcept;
// "REMOVE VOICES ENGLISH: 34 VOICES, 2.2 GB?"
[[nodiscard]] std::string remove_pack_question(const VoicePackRow& row);
// "VOICES ENGLISH REMOVED"
[[nodiscard]] std::string pack_removed_text(std::string_view name);
// "VOICES ENGLISH NOT REMOVED: CAN'T REMOVE THE FOLDER · VOICES-ENGLISH"
[[nodiscard]] std::string pack_not_removed_text(std::string_view name, std::string_view reason,
                                                std::string_view detail);

// The two taps: the first asks (SURE?), the second on the same pack within
// get_voices::sure_ms removes. A tap on another pack asks about that one.
class RemoveConfirm {
public:
    enum class Tap : std::uint8_t { ask, remove };
    Tap tap(std::size_t pack, double now_ms) noexcept;
    // True when SURE? just ran out (it is REMOVE again).
    bool tick(double now_ms) noexcept;
    [[nodiscard]] std::optional<std::size_t> asking() const noexcept { return asking_; }
    void clear() noexcept { asking_.reset(); }

private:
    std::optional<std::size_t> asking_;
    double since_ = 0.0;
};

} // namespace pun::ui
