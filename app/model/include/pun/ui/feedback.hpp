// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Getting help and giving feedback (issue #382, ADR 0408): the logo menu's
// and the `?` long-press menu's five items, the same in both:
//
// - MANUAL: the manual PDF from its start (help_url with no topic).
// - ASK A QUESTION, SUGGEST AN IDEA: a new GitHub discussion in Q&A, Ideas.
// - REPORT A BUG: a new discussion in Bug reports; the app copies the system
//   block (below) to the clipboard first, and the link prefills the form's
//   System field with it where GitHub takes it (one line in feedback_url).
// - OPEN LOG FOLDER: the log file shown in the file manager.
//
// Each is a learnable app action (manual, ask, idea, report_bug, open_log).
// The system block is plain text from a plain struct: the app version, the
// OS, the audio driver TYPE ("Windows Audio (Exclusive Mode)", "ASIO",
// "CoreAudio"), the rate, the buffer and the CPU ALARMs this session; never
// a device name or a path. Plain code, unit tested without a window.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pun::ui {

enum class FeedbackItem : std::uint8_t { manual, ask, idea, report_bug, open_log };

struct FeedbackEntry {
    FeedbackItem item;
    std::string_view label;  // "REPORT A BUG"
    std::string_view action; // "report_bug": the learnable app action
};

// The five, in the menus' order.
[[nodiscard]] std::span<const FeedbackEntry> feedback_entries() noexcept;
[[nodiscard]] const FeedbackEntry& feedback_entry(FeedbackItem item) noexcept;
// An app action name to its item (nullopt: not one of them).
[[nodiscard]] std::optional<FeedbackItem> parse_feedback_action(std::string_view action) noexcept;

// The repository's new-discussion form; + the category's slug.
inline constexpr std::string_view discussions_new_url =
    "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=";
// A prefilled link stays under this many characters (browsers and GitHub
// take more, but some mail and chat clients cut longer links).
inline constexpr std::size_t feedback_url_max = 2000;
// The bar's line after REPORT A BUG: the link filled the form's System
// field (and the clipboard has it too), or the block was too long for the
// link and is only on the clipboard.
inline constexpr std::string_view system_filled_message = "SYSTEM INFO FILLED IN AND COPIED";
inline constexpr std::string_view system_copied_message = "SYSTEM INFO COPIED: PASTE IT IN THE FORM";
// The line for the URL REPORT A BUG opened.
[[nodiscard]] std::string_view report_bug_message(std::string_view url) noexcept;

// Percent-encoding for a query value (RFC 3986: A-Z a-z 0-9 - . _ ~ stay;
// every other byte, UTF-8 included, as %XX).
[[nodiscard]] std::string url_encode(std::string_view text);

// What the system block says.
struct SystemInfo {
    std::string app_version;    // "3.0.3"
    std::string os;             // "Windows 11", "Mac OSX 14.5", "Linux"
    std::string driver_type;    // the audio driver type, never the device; empty: no device
    double sample_rate = 0.0;   // 0: no device open
    int buffer_size = 0;        // frames
    std::uint64_t cpu_alarms = 0; // CPU ALARMs raised this session
};

// The block, one "Name: value" per line, with a newline at the end:
//   pun.ktu.red.3: 3.0.3
//   OS: Windows 11
//   Audio driver: ASIO
//   Sample rate: 48000 Hz
//   Buffer: 128 frames (2.7 ms)
//   CPU ALARMs this session: 0
[[nodiscard]] std::string system_block(const SystemInfo& info);

// "&system=<the block, encoded>" for a link of `url_size` characters so
// far; "" when `system` is empty or the link would pass feedback_url_max.
[[nodiscard]] std::string system_prefill(std::string_view system, std::size_t url_size);

// The URL an item opens: MANUAL the version's manual from its start, the
// discussions in their categories; REPORT A BUG with `system` prefilled
// into the form's System field (dropped if the link would pass
// feedback_url_max). OPEN LOG FOLDER opens no URL: "".
[[nodiscard]] std::string feedback_url(FeedbackItem item, std::string_view version, std::string_view system = {});

} // namespace pun::ui
