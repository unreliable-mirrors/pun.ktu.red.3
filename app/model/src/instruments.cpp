// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/instruments.hpp>

#include <algorithm>

namespace pun::ui {

namespace {

constexpr std::string_view dot = " \xc2\xb7 ";

std::string upper(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    return out;
}

std::string lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return out;
}

std::string u8text(const std::filesystem::path& p)
{
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}

} // namespace

std::string instrument_group_title(std::string_view group)
{
    return group.empty() ? std::string("MORE") : upper(group);
}

std::vector<InstrumentRow> instrument_rows(const std::vector<FactorySound>& library,
                                           const std::vector<PackSoundEntry>& pack)
{
    // The five known groups first, then the others in the order met (the
    // packs' first, then the library's).
    std::vector<std::string> groups(instrument_groups.begin(), instrument_groups.end());
    const auto meet = [&groups](const std::string& g) {
        if (std::find(groups.begin(), groups.end(), g) == groups.end()) {
            groups.push_back(g);
        }
    };
    for (const auto& s : pack) {
        meet(lower(s.group));
    }
    for (const auto& s : library) {
        if (s.family == SoundFamily::instruments) {
            meet(lower(s.group));
        }
    }
    std::vector<InstrumentRow> rows;
    for (const auto& g : groups) {
        InstrumentRow row;
        row.group = g;
        row.title = instrument_group_title(g);
        for (std::size_t i = 0; i < pack.size(); ++i) {
            if (lower(pack[i].group) == g) {
                row.items.push_back({true, i});
            }
        }
        for (std::size_t i = 0; i < library.size(); ++i) {
            if (library[i].family == SoundFamily::instruments && lower(library[i].group) == g) {
                row.items.push_back({false, i});
            }
        }
        if (!row.items.empty()) {
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

std::vector<InstrumentItem> instrument_order(const std::vector<InstrumentRow>& rows)
{
    std::vector<InstrumentItem> out;
    for (const auto& r : rows) {
        out.insert(out.end(), r.items.begin(), r.items.end());
    }
    return out;
}

std::vector<std::size_t> instrument_row_sizes(const std::vector<InstrumentRow>& rows)
{
    std::vector<std::size_t> out;
    out.reserve(rows.size());
    for (const auto& r : rows) {
        out.push_back(r.items.size());
    }
    return out;
}

std::optional<std::size_t> instrument_place(const std::vector<InstrumentItem>& order, InstrumentItem item)
{
    const auto at = std::find(order.begin(), order.end(), item);
    if (at == order.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(at - order.begin());
}

std::optional<InstrumentItem> step_instrument(const std::vector<InstrumentItem>& order,
                                              std::optional<InstrumentItem> current, int direction)
{
    if (order.empty() || direction == 0) {
        return std::nullopt;
    }
    const auto at = current ? instrument_place(order, *current) : std::nullopt;
    if (!at) {
        return direction > 0 ? order.front() : order.back();
    }
    const auto n = static_cast<std::ptrdiff_t>(order.size());
    const auto pos = (static_cast<std::ptrdiff_t>(*at) + (direction > 0 ? 1 : -1) + n) % n;
    return order[static_cast<std::size_t>(pos)];
}

// ---------------------------------------------------------------------------
// The pack's texts

bool is_pack_file(const std::filesystem::path& path)
{
    return lower(u8text(path.extension())) == ".punk3pack";
}

std::string pack_version_text(std::string_view version)
{
    std::string v(version);
    // Drop ".0" parts from the end while more than two parts are left.
    while (std::count(v.begin(), v.end(), '.') >= 2 && v.size() >= 2 && v.ends_with(".0")) {
        v.resize(v.size() - 2);
    }
    return v;
}

std::string pack_title_text(std::string_view name, std::string_view version)
{
    const auto v = pack_version_text(version);
    return v.empty() ? upper(name) : upper(name) + " " + v;
}

std::string pack_installed_text(std::string_view name, std::string_view version, std::size_t sounds)
{
    return pack_title_text(name, version) + " INSTALLED" + std::string(dot) + std::to_string(sounds) +
           (sounds == 1 ? " SOUND" : " SOUNDS");
}

std::string pack_installing_text(const std::filesystem::path& path)
{
    return "INSTALLING " + upper(u8text(path.filename())) + "...";
}

std::string pack_checking_text(std::size_t done, std::size_t total)
{
    return "INSTALLING PACK: CHECKED " + std::to_string(done) + "/" + std::to_string(total) +
           (total == 1 ? " SOUND" : " SOUNDS");
}

std::string pack_not_installed_text(std::string_view reason, std::string_view detail)
{
    std::string out = "PACK NOT INSTALLED: " + upper(reason.empty() ? std::string_view("UNKNOWN") : reason);
    if (!detail.empty()) {
        out += std::string(dot) + upper(detail);
    }
    return out;
}

} // namespace pun::ui
