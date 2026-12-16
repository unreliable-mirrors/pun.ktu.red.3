// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/licence_view.hpp>

#include <algorithm>

namespace pun::ui {

namespace {

bool continuation(char c) noexcept
{
    return (static_cast<unsigned char>(c) & 0xc0u) == 0x80u;
}

std::size_t code_points(std::string_view s) noexcept
{
    return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) { return !continuation(c); }));
}

// The byte offset after the first `n` code points (s.size() if it has fewer).
std::size_t offset_of(std::string_view s, std::size_t n) noexcept
{
    std::size_t i = 0;
    for (std::size_t seen = 0; i < s.size(); ++i) {
        if (!continuation(s[i])) {
            if (seen == n) {
                return i;
            }
            ++seen;
        }
    }
    return s.size();
}

std::string expand_tabs(std::string_view line)
{
    std::string out;
    out.reserve(line.size());
    std::size_t column = 0;
    for (const char c : line) {
        if (c == '\t') {
            const std::size_t to = (column / 8 + 1) * 8;
            out.append(to - column, ' ');
            column = to;
            continue;
        }
        out.push_back(c);
        if (!continuation(c)) {
            ++column;
        }
    }
    return out;
}

void wrap_line(std::string line, std::size_t columns, std::vector<std::string>& out)
{
    const std::size_t indent = std::min(line.find_first_not_of(' '), line.size());
    // The rest of a broken line keeps the indent while it leaves room.
    const std::string prefix(indent <= columns / 2 ? indent : 0, ' ');
    for (bool first = true; code_points(line) > columns; first = false) {
        const std::size_t lead = first ? indent : prefix.size();
        const std::size_t cut = offset_of(line, columns);
        // The last space within the width, past the indent: a break there.
        std::size_t space = std::string::npos;
        for (std::size_t p = cut + 1; p-- > lead + 1;) {
            if (line[p] == ' ') {
                space = p;
                break;
            }
        }
        std::string rest;
        if (space != std::string::npos) {
            std::size_t end = space;
            while (end > lead && line[end - 1] == ' ') {
                --end;
            }
            out.push_back(line.substr(0, end));
            const std::size_t from = std::min(line.find_first_not_of(' ', space), line.size());
            rest = line.substr(from);
        } else {
            out.push_back(line.substr(0, cut));
            rest = line.substr(cut);
        }
        line = rest.empty() ? std::string() : prefix + rest;
        if (line.empty()) {
            return;
        }
    }
    out.push_back(std::move(line));
}

} // namespace

LicenceHeader licence_header(std::string_view version)
{
    const std::string v(version);
    return {
        "pun.ktu.red/3 " + v,
        "Copyright (C) 2026 unreliable-mirrors",
        "Free software under the GNU Affero General Public License v3, with NO WARRANTY.",
        "SOURCE " + std::string(licence_source_url),
        "TAG v" + v,
    };
}

std::string_view licence_tab_label(LicenceTab tab) noexcept
{
    switch (tab) {
    case LicenceTab::about: return "ABOUT";
    case LicenceTab::voices: return "VOICES";
    case LicenceTab::notices: return "THIRD-PARTY NOTICES";
    case LicenceTab::content: return "CONTENT LICENCE";
    case LicenceTab::agpl: return "AGPLv3";
    }
    return {};
}

LicenceTab next_licence_tab(LicenceTab tab, int step) noexcept
{
    const int n = static_cast<int>(licence_tab_count);
    const int i = ((static_cast<int>(tab) + step) % n + n) % n;
    return static_cast<LicenceTab>(i);
}

std::vector<std::string> wrap_licence_text(std::string_view text, std::size_t columns)
{
    columns = std::max<std::size_t>(columns, 8);
    std::vector<std::string> out;
    while (!text.empty()) {
        const std::size_t end = text.find_first_of("\r\n");
        wrap_line(expand_tabs(text.substr(0, end)), columns, out);
        if (end == std::string_view::npos) {
            break;
        }
        const std::size_t skip = text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n' ? 2 : 1;
        text.remove_prefix(end + skip);
    }
    return out;
}

LineRange visible_licence_lines(std::size_t line_count, int line_h, int view_h, int scroll) noexcept
{
    if (line_count == 0 || line_h <= 0 || view_h <= 0) {
        return {};
    }
    const int top = std::max(0, scroll);
    const auto first = std::min(line_count, static_cast<std::size_t>(top / line_h));
    const auto end = std::min(line_count, static_cast<std::size_t>((top + view_h + line_h - 1) / line_h));
    return {first, std::max(first, end)};
}

} // namespace pun::ui
