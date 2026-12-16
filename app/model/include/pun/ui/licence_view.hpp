// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// LICENCE (issue #210, ADR 0241): the AGPLv3's Appropriate Legal Notices in
// the app. Plain code behind the ABOUT... panel (issue #401, ADR 0421: it
// grew out of the set menu's LICENCE panel), unit tested without a window.
//
// - The header: the name and version, the copyright, free software under
//   the AGPLv3 with NO WARRANTY, the source link and the release's tag.
// - The tabs: THIRD-PARTY NOTICES, CONTENT LICENCE and the AGPLv3 itself,
//   each a text compiled into the exe (the panel's), shown as lines wrapped
//   to the panel's width (OCR A is monospaced: a width in characters).
// - The app action that opens it, learnable by its name in the mapping.
//
// Message thread only.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// The source of this program (AGPLv3 section 13), and the app action that
// opens the panel on its AGPLv3 tab (a mapping's "licence"; ADR 0421).
inline constexpr std::string_view licence_source_url = "https://github.com/unreliable-mirrors/pun.ktu.red.3";
inline constexpr std::string_view licence_action = "licence";

// The header's lines, in order: "pun.ktu.red/3 <version>", the copyright,
// the AGPLv3 / NO WARRANTY line, "SOURCE <url>", "TAG v<version>".
struct LicenceHeader {
    std::string title;
    std::string copyright;
    std::string terms;
    std::string source;
    std::string tag;
};
[[nodiscard]] LicenceHeader licence_header(std::string_view version);

// ABOUT... (issue #401, ADR 0421): ABOUT and VOICES first (their texts are
// about_view.hpp's), then the three licence tabs.
enum class LicenceTab { about, voices, notices, content, agpl };
inline constexpr std::size_t licence_tab_count = 5;
// "ABOUT", "VOICES", "THIRD-PARTY NOTICES", "CONTENT LICENCE", "AGPLv3".
[[nodiscard]] std::string_view licence_tab_label(LicenceTab tab) noexcept;
// The next / previous tab, wrapping round.
[[nodiscard]] LicenceTab next_licence_tab(LicenceTab tab, int step) noexcept;

// A text's lines wrapped to `columns` characters (UTF-8 code points; an East
// Asian wide one, kana or kanji, counts two, issue #403): CR LF
// and CR are line ends, a tab goes to the next multiple of 8, a line too long
// breaks at its last space within `columns` (the rest keeps the line's
// indent, when the indent leaves room), else hard at `columns`. Blank lines
// stay; a final line end adds no line. `columns` under 8 counts as 8.
[[nodiscard]] std::vector<std::string> wrap_licence_text(std::string_view text, std::size_t columns);

// The lines a list of `line_count` lines of `line_h` px shows in `view_h` px
// scrolled `scroll` px down: [first, end), the partly shown ones included.
struct LineRange {
    std::size_t first = 0;
    std::size_t end = 0;
};
[[nodiscard]] LineRange visible_licence_lines(std::size_t line_count, int line_h, int view_h, int scroll) noexcept;

} // namespace pun::ui
