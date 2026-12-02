// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/recent_sets.hpp>

#include <pun/ui/set_session.hpp>

#include <algorithm>
#include <cwctype>

namespace pun::ui {

namespace {

std::wstring folded(const std::filesystem::path& p)
{
    std::filesystem::path n = p.lexically_normal();
    n.make_preferred();
    std::wstring s = n.wstring();
    // A trailing separator (a folder written either way) is the same path.
    while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) {
        s.pop_back();
    }
#if defined(_WIN32) || defined(__APPLE__)
    // Their file systems ignore case (by default on a Mac); Linux's don't.
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(static_cast<std::wint_t>(c)));
    }
#endif
    return s;
}

std::string utf8(const std::filesystem::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::filesystem::path from_utf8(std::string_view s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string upper(std::string s)
{
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return s;
}

} // namespace

bool same_set_path(const std::filesystem::path& a, const std::filesystem::path& b) { return folded(a) == folded(b); }

bool RecentSets::push(const std::filesystem::path& path)
{
    if (path.empty()) {
        return false;
    }
    std::filesystem::path p = path.lexically_normal();
    p.make_preferred();
    if (!paths_.empty() && paths_.front() == p) {
        return false; // already the newest, spelt the same
    }
    const auto key = folded(p);
    std::erase_if(paths_, [&](const std::filesystem::path& q) { return folded(q) == key; });
    paths_.insert(paths_.begin(), std::move(p));
    if (paths_.size() > recent_sets_max) {
        paths_.resize(recent_sets_max);
    }
    return true;
}

bool RecentSets::clear() noexcept
{
    if (paths_.empty()) {
        return false;
    }
    paths_.clear();
    return true;
}

RecentSetMenu recent_set_menu(const RecentSets& recent, const SetExists& exists)
{
    RecentSetMenu menu;
    menu.clear_enabled = !recent.empty();
    const auto& paths = recent.paths();
    std::vector<std::string> names;
    std::vector<std::string> folders;
    for (const auto& p : paths) {
        names.push_back(set_display_name(p));
        folders.push_back(upper(utf8(p.parent_path().filename())));
    }
    for (std::size_t i = 0; i < paths.size(); ++i) {
        RecentSetItem item;
        item.path = paths[i];
        item.missing = exists ? !exists(paths[i]) : false;
        item.label = names[i];
        bool name_clash = false;
        bool folder_clash = false;
        for (std::size_t j = 0; j < paths.size(); ++j) {
            if (j != i && names[j] == names[i]) {
                name_clash = true;
                folder_clash = folder_clash || folders[j] == folders[i];
            }
        }
        if (name_clash) {
            // The folder's name; its whole path when that clashes too.
            item.label += "  (" + (folder_clash || folders[i].empty() ? utf8(paths[i].parent_path()) : folders[i]) +
                          ")";
        }
        menu.items.push_back(std::move(item));
    }
    return menu;
}

std::string recent_sets_text(const RecentSets& recent)
{
    std::string text(recent_sets_header);
    text += '\n';
    for (const auto& p : recent.paths()) {
        text += utf8(p);
        text += '\n';
    }
    return text;
}

RecentSets parse_recent_sets(std::string_view text)
{
    RecentSets recent;
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        lines.push_back(line);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    }
    if (lines.empty() || lines.front() != recent_sets_header) {
        return recent; // not the settings form: an empty list
    }
    // Pushed oldest first, so the newest ends on top; past the cap, the
    // oldest are dropped.
    std::vector<std::string_view> paths;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].empty() || lines[i].find('\0') != std::string_view::npos) {
            continue;
        }
        paths.push_back(lines[i]);
    }
    for (auto it = paths.rbegin(); it != paths.rend(); ++it) {
        try {
            (void)recent.push(from_utf8(*it));
        } catch (const std::exception&) {
            // Not UTF-8: that line is skipped.
        }
    }
    return recent;
}

} // namespace pun::ui
