// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/import_sound.hpp>

#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iterator>
#include <utility>

namespace pun::ui {

namespace {

std::string upper(std::string s)
{
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

constexpr const char* dot = " \xc2\xb7 "; // " · "

} // namespace

ImportKind import_kind(const std::filesystem::path& path)
{
    const std::string ext = upper(path.extension().string());
    if (ext == ".SFZ") {
        return ImportKind::sfz;
    }
    if (ext == ".DSPRESET") {
        return ImportKind::dspreset;
    }
    return ImportKind::none;
}

bool is_import_folder_file(std::string_view name)
{
    const std::string ext = upper(std::filesystem::path(std::string(name)).extension().string());
    for (const char* e : {".SFZ", ".SFZH", ".DSPRESET", ".WAV", ".WAVE", ".BWF", ".AIF", ".AIFF", ".AIFC", ".FLAC",
                          ".OGG", ".OGA", ".MP3"}) {
        if (ext == e) {
            return true;
        }
    }
    return false;
}

std::optional<std::filesystem::path> import_file_in(const std::filesystem::path& folder,
                                                    std::vector<std::filesystem::path> files)
{
    const auto depth = [&folder](const std::filesystem::path& p) {
        const auto rel = p.lexically_relative(folder);
        return static_cast<std::size_t>(std::distance(rel.begin(), rel.end()));
    };
    files.erase(std::remove_if(files.begin(), files.end(), [](const auto& p) { return !is_import_file(p); }),
                files.end());
    if (files.empty()) {
        return std::nullopt;
    }
    std::sort(files.begin(), files.end(), [&](const auto& a, const auto& b) {
        const auto da = depth(a);
        const auto db = depth(b);
        return da != db ? da < db : a < b;
    });
    return files.front();
}

std::string import_track_name(std::string_view name)
{
    std::string out = sanitize_sound_name(name);
    return out.empty() ? std::string("IMPORT") : out;
}

std::string audio_size_text(std::uint64_t bytes)
{
    char t[32];
    constexpr double kb = 1024.0;
    const auto b = static_cast<double>(bytes);
    if (b >= kb * kb * kb) {
        std::snprintf(t, sizeof t, "%.1f GB", b / (kb * kb * kb));
    } else if (b >= kb * kb) {
        std::snprintf(t, sizeof t, "%.0f MB", b / (kb * kb));
    } else {
        std::snprintf(t, sizeof t, "%.0f KB", std::max(1.0, b / kb));
    }
    return t;
}

std::string importing_text(const std::filesystem::path& path)
{
    return "IMPORTING " + upper(path.filename().string()) + "...";
}

std::string imported_text(std::string_view name, std::size_t zones)
{
    return "IMPORTED " + import_track_name(name) + dot + std::to_string(zones) + (zones == 1 ? " ZONE" : " ZONES");
}

std::string cant_import_text(std::string_view reason)
{
    return "CAN'T IMPORT: " + upper(std::string(reason.empty() ? std::string_view("UNKNOWN") : reason));
}

std::string ask_title_text(std::string_view name, std::uint64_t audio_bytes)
{
    return import_track_name(name) + " HAS " + audio_size_text(audio_bytes) + " OF AUDIO";
}

TrackSound plan_import(const TrackSound& base, const ImportedSound& sound)
{
    TrackSound out = base;
    if (sound.zones.empty()) {
        return out;
    }
    // A becomes the keymap alone: no sample, shape, loop, root, slices or
    // oscillator of its own (the set's form of a keymap sound, ADR 0228).
    engine::SetSound a;
    a.keymap = sound.zones;
    out.track.a = std::move(a);
    if (sound.envelope) {
        out.track.amp = *sound.envelope;
    }
    return out;
}

// ---------------------------------------------------------------------------
// The flow

bool ImportFlow::begin(std::filesystem::path path)
{
    if (busy()) {
        return false;
    }
    stage_ = Stage::parsing;
    path_ = std::move(path);
    sound_ = {};
    reason_.clear();
    zones_ = 0;
    page_ = 0;
    return true;
}

ImportFlow::Next ImportFlow::parsed(ImportedSound sound, std::uint64_t budget)
{
    sound_ = std::move(sound);
    if (!sound_.ok || sound_.zones.empty()) {
        reason_ = sound_.error.empty() ? std::string("NO PLAYABLE SAMPLES") : sound_.error;
        stage_ = Stage::idle;
        return Next::fail;
    }
    if (sound_.audio_bytes > budget) {
        stage_ = Stage::asking;
        return Next::ask;
    }
    return Next::apply;
}

bool ImportFlow::answer(bool ok)
{
    if (stage_ != Stage::asking) {
        return false;
    }
    if (!ok) {
        stage_ = Stage::idle;
        return false;
    }
    return true;
}

void ImportFlow::applied(std::size_t zones)
{
    zones_ = zones;
    page_ = 0;
    stage_ = sound_.report.empty() ? Stage::idle : Stage::report;
}

void ImportFlow::cancel() noexcept
{
    stage_ = Stage::idle;
}

std::size_t ImportFlow::report_pages(std::size_t per_page) const noexcept
{
    per_page = std::max<std::size_t>(1, per_page);
    return std::max<std::size_t>(1, (sound_.report.size() + per_page - 1) / per_page);
}

void ImportFlow::next_report_page(std::size_t per_page) noexcept
{
    page_ = (page_ + 1) % report_pages(per_page);
}

std::size_t ImportFlow::first_line(std::size_t per_page) const noexcept
{
    per_page = std::max<std::size_t>(1, per_page);
    return std::min(page_, report_pages(per_page) - 1) * per_page;
}

void ImportFlow::dismiss() noexcept
{
    if (stage_ == Stage::report) {
        stage_ = Stage::idle;
    }
}

// ---------------------------------------------------------------------------
// The box

ImportBoxLayout layout_import_box(const Rect& body, bool asking, std::size_t lines)
{
    using namespace import_box;
    ImportBoxLayout l;
    l.box = body;
    if (body.empty()) {
        return l;
    }
    const int x = body.x + pad;
    const int w = std::max(0, body.w - 2 * pad);
    const int top = body.y + pad;
    // The buttons at the bottom right (as high as the box lets them), the
    // text to their left: a low box (1280 x 720) still shows its lines.
    const int bh = std::max(0, std::min(button_h, body.h - 2 * pad));
    const int buttons_y = std::max(top, body.bottom() - pad - bh);
    l.ok = {x + std::max(0, w - button_w), buttons_y, std::min(w, button_w), bh};
    // The report pages when its lines don't fit at the text's height.
    const int text_top = top + title_h + gap;
    const auto fit = static_cast<std::size_t>(std::max(1, (body.bottom() - pad - text_top) / line_h));
    const bool second = asking || lines > fit;
    Rect other;
    if (second) {
        const int ow = asking ? button_w : more_w;
        other = {std::max(x, l.ok.x - gap - ow), buttons_y, std::min(w, ow), bh};
    }
    const int text_w = std::max(0, (second ? other.x : l.ok.x) - gap - x);
    l.title = {x, top, text_w, title_h};
    if (asking) {
        l.cancel = other;
        l.lines.push_back({x, text_top, text_w, line_h});
        l.per_page = 1;
        return l;
    }
    l.more = other;
    l.per_page = fit;
    for (std::size_t i = 0; i < std::min(lines, fit); ++i) {
        l.lines.push_back({x, text_top + static_cast<int>(i) * line_h, text_w, line_h});
    }
    return l;
}

// ---------------------------------------------------------------------------
// SHAPE's keymap view

KeymapSpan keymap_span(const engine::Keymap& keymap) noexcept
{
    KeymapSpan s;
    s.zones = keymap.size();
    if (s.zones == 0) {
        return s;
    }
    s.key_lo = 127;
    s.key_hi = 0;
    for (const auto& z : keymap.zones()) {
        s.key_lo = std::min<int>(s.key_lo, z.key_lo);
        s.key_hi = std::max<int>(s.key_hi, z.key_hi);
    }
    return s;
}

std::string keymap_text(const engine::Keymap& keymap)
{
    const auto s = keymap_span(keymap);
    std::string out = std::string("KEYMAP") + dot + std::to_string(s.zones) + (s.zones == 1 ? " ZONE" : " ZONES");
    if (s.zones > 0) {
        out += dot + note_name(s.key_lo);
        if (s.key_hi != s.key_lo) {
            out += " TO " + note_name(s.key_hi);
        }
    }
    return out;
}

KeymapBars keymap_bars(const engine::Keymap& keymap, int max_lanes)
{
    KeymapBars out;
    const auto span = keymap_span(keymap);
    if (span.zones == 0) {
        return out;
    }
    out.first_key = span.key_lo / 12 * 12;
    out.last_key = std::min(127, span.key_hi / 12 * 12 + 11);
    max_lanes = std::max(1, max_lanes);
    // Greedy: each zone in the first lane whose last range ends before it
    // starts (in key order), so layers stack and neighbours share a lane.
    std::vector<std::size_t> order(keymap.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    const auto zones = keymap.zones();
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return zones[a].key_lo < zones[b].key_lo; });
    std::vector<int> lane_end; // the last key used in each lane
    out.zones.resize(zones.size());
    for (const std::size_t i : order) {
        const auto& z = zones[i];
        int lane = -1;
        for (std::size_t l = 0; l < lane_end.size(); ++l) {
            if (lane_end[l] < z.key_lo) {
                lane = static_cast<int>(l);
                break;
            }
        }
        if (lane < 0) {
            if (static_cast<int>(lane_end.size()) < max_lanes) {
                lane = static_cast<int>(lane_end.size());
                lane_end.push_back(-1);
            } else {
                lane = max_lanes - 1; // the rest share the last
            }
        }
        lane_end[static_cast<std::size_t>(lane)] = std::max<int>(lane_end[static_cast<std::size_t>(lane)], z.key_hi);
        out.zones[i] = {z.key_lo, z.key_hi, lane};
    }
    out.lanes = static_cast<int>(lane_end.size());
    return out;
}

} // namespace pun::ui
