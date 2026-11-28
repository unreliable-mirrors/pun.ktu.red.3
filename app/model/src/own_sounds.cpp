// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/own_sounds.hpp>

#include <pun/ui/factory_sounds.hpp>

#include <algorithm>
#include <fstream>
#include <system_error>

namespace pun::ui {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view extension = ".punk3sound";
constexpr std::string_view not_a_zip = "NOT A ZIP"; // platform::set_reason's word

std::string u8text(const fs::path& p)
{
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

fs::path u8path(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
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

bool is_sound_file(const fs::path& p)
{
    return upper(u8text(p.extension())) == upper(std::string(extension));
}

// A zip starts "PK": a local file header (PK 3 4), or an empty zip's end (PK 5 6).
bool looks_like_zip(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    char b[4]{};
    if (!in.read(b, 4)) {
        return false;
    }
    return b[0] == 'P' && b[1] == 'K' && ((b[2] == 3 && b[3] == 4) || (b[2] == 5 && b[3] == 6));
}

bool by_category_then_name(const OwnSound& a, const OwnSound& b)
{
    if (a.category != b.category) {
        return a.category < b.category;
    }
    return a.name < b.name;
}

} // namespace

OwnSoundListing list_own_sounds(const fs::path& folder)
{
    OwnSoundListing out;
    out.folder = folder;
    out.categories = sound_categories(folder);
    for (const auto& cat : out.categories) {
        std::error_code ec;
        const fs::path dir = folder / u8path(cat);
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2) || !is_sound_file(it->path())) {
                continue;
            }
            OwnSound s;
            s.name = upper(u8text(it->path().stem()));
            s.category = cat;
            s.path = it->path();
            if (!looks_like_zip(s.path)) {
                s.reason = std::string(not_a_zip);
            }
            out.sounds.push_back(std::move(s));
        }
    }
    std::sort(out.sounds.begin(), out.sounds.end(), by_category_then_name);
    return out;
}

OwnFileResult rename_own_sound(const fs::path& path, std::string_view name)
{
    OwnFileResult r;
    const auto clean = sanitize_sound_name(name);
    if (clean.empty()) {
        r.reason = std::string(own_reason::no_name);
        return r;
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        r.reason = std::string(own_reason::not_found);
        return r;
    }
    const fs::path to = path.parent_path() / u8path(clean + std::string(extension));
    if (to == path) {
        r.ok = true;
        r.path = path;
        return r;
    }
    // Another file of that name (on Windows a name differing only in case is
    // the same file: that is a rename).
    if (fs::exists(to, ec) && !fs::equivalent(to, path, ec)) {
        r.reason = std::string(own_reason::name_taken);
        return r;
    }
    fs::rename(path, to, ec);
    if (ec) {
        r.reason = std::string(own_reason::cant_rename);
        return r;
    }
    r.ok = true;
    r.path = to;
    return r;
}

OwnFileResult delete_own_sound(const fs::path& path)
{
    OwnFileResult r;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        r.reason = std::string(own_reason::not_found);
        return r;
    }
    if (!fs::remove(path, ec) || ec) {
        r.reason = std::string(own_reason::cant_delete);
        return r;
    }
    r.ok = true;
    return r;
}

// ---------------------------------------------------------------------------

void OwnSounds::set_listing(OwnSoundListing listing)
{
    const std::optional<std::string> cat =
        category_ && *category_ < listing_.categories.size() ? std::optional(listing_.categories[*category_]) : std::nullopt;
    const std::optional<fs::path> was =
        chosen_ && *chosen_ < listing_.sounds.size() ? std::optional(listing_.sounds[*chosen_].path) : std::nullopt;
    // Reasons found on a tap stay with a file that is still there.
    for (auto& s : listing.sounds) {
        if (s.reason.empty()) {
            for (const auto& o : listing_.sounds) {
                if (o.path == s.path && o.broken()) {
                    s.reason = o.reason;
                    break;
                }
            }
        }
    }
    listing_ = std::move(listing);
    category_.reset();
    if (cat) {
        const auto it = std::find(listing_.categories.begin(), listing_.categories.end(), *cat);
        if (it != listing_.categories.end()) {
            category_ = static_cast<std::size_t>(it - listing_.categories.begin());
        }
    }
    chosen_.reset();
    if (was) {
        for (std::size_t i = 0; i < listing_.sounds.size(); ++i) {
            if (listing_.sounds[i].path == *was) {
                chosen_ = i;
            }
        }
    }
    page_ = 0;
}

void OwnSounds::show_category(std::optional<std::size_t> category)
{
    if (category && *category >= listing_.categories.size()) {
        category.reset();
    }
    category_ = category;
    page_ = 0;
}

std::vector<std::size_t> OwnSounds::shown() const
{
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < listing_.sounds.size(); ++i) {
        if (!category_ || listing_.sounds[i].category == listing_.categories[*category_]) {
            out.push_back(i);
        }
    }
    return out;
}

std::optional<std::size_t> OwnSounds::pick(std::size_t index)
{
    if (index >= listing_.sounds.size()) {
        return std::nullopt;
    }
    chosen_ = index;
    if (listing_.sounds[index].broken()) {
        return std::nullopt;
    }
    return index;
}

std::optional<std::size_t> OwnSounds::step(int direction)
{
    const auto list = shown();
    if (list.empty() || direction == 0) {
        return std::nullopt;
    }
    const auto n = static_cast<std::ptrdiff_t>(list.size());
    const auto at = chosen_ ? std::find(list.begin(), list.end(), *chosen_) : list.end();
    std::ptrdiff_t pos = at == list.end() ? (direction > 0 ? -1 : n) : at - list.begin();
    for (std::ptrdiff_t k = 0; k < n; ++k) {
        pos = ((pos + (direction > 0 ? 1 : -1)) % n + n) % n;
        const std::size_t i = list[static_cast<std::size_t>(pos)];
        if (!listing_.sounds[i].broken()) {
            chosen_ = i;
            return i;
        }
    }
    return std::nullopt; // every one known broken
}

void OwnSounds::mark_broken(std::size_t index, std::string reason)
{
    if (index < listing_.sounds.size()) {
        listing_.sounds[index].reason = reason.empty() ? std::string("BROKEN") : std::move(reason);
    }
}

void OwnSounds::sort()
{
    const std::optional<fs::path> was =
        chosen_ && *chosen_ < listing_.sounds.size() ? std::optional(listing_.sounds[*chosen_].path) : std::nullopt;
    std::stable_sort(listing_.sounds.begin(), listing_.sounds.end(), by_category_then_name);
    chosen_.reset();
    for (std::size_t i = 0; was && i < listing_.sounds.size(); ++i) {
        if (listing_.sounds[i].path == *was) {
            chosen_ = i;
        }
    }
}

void OwnSounds::renamed(std::size_t index, const fs::path& path)
{
    if (index >= listing_.sounds.size()) {
        return;
    }
    auto& s = listing_.sounds[index];
    s.path = path;
    s.name = upper(u8text(path.stem()));
    chosen_ = index;
    sort();
}

void OwnSounds::removed(std::size_t index)
{
    if (index >= listing_.sounds.size()) {
        return;
    }
    listing_.sounds.erase(listing_.sounds.begin() + static_cast<std::ptrdiff_t>(index));
    if (chosen_) {
        if (*chosen_ == index) {
            chosen_.reset();
        } else if (*chosen_ > index) {
            --*chosen_;
        }
    }
}

std::size_t OwnSounds::pages(std::size_t per_page) const
{
    const auto n = shown().size();
    return per_page == 0 || n == 0 ? 1 : (n + per_page - 1) / per_page;
}

void OwnSounds::next_page(std::size_t per_page)
{
    page_ = (std::min(page_, pages(per_page) - 1) + 1) % pages(per_page);
}

void OwnSounds::follow(std::size_t per_page)
{
    if (!chosen_ || per_page == 0) {
        return;
    }
    const auto list = shown();
    const auto at = std::find(list.begin(), list.end(), *chosen_);
    if (at != list.end()) {
        page_ = static_cast<std::size_t>(at - list.begin()) / per_page;
    }
}

std::vector<std::size_t> OwnSounds::on_page(std::size_t per_page) const
{
    const auto list = shown();
    if (per_page == 0) {
        return {};
    }
    const std::size_t from = std::min(page_, pages(per_page) - 1) * per_page;
    const std::size_t to = std::min(list.size(), from + per_page);
    return {list.begin() + static_cast<std::ptrdiff_t>(from), list.begin() + static_cast<std::ptrdiff_t>(to)};
}

} // namespace pun::ui
