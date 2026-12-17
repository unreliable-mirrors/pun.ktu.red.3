// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/get_voices.hpp>

#include <pun/ui/speech_panel.hpp>

#include <algorithm>
#include <cctype>

namespace pun::ui {

namespace {

constexpr std::string_view dot = " \xc2\xb7 ";

std::string upper(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    });
    return out;
}

} // namespace

GetVoicesLayout layout_get_voices(const Rect& area)
{
    using namespace get_voices;
    GetVoicesLayout l;
    if (area.empty()) {
        return l;
    }
    int right = area.right();
    const auto key = [&](int w) {
        const Rect r{right - w, area.y, w, key_h};
        right = r.x - gap;
        return r;
    };
    l.close = key(close_w);
    l.down = key(page_w);
    l.up = key(page_w);
    l.cancel = key(cancel_w);
    l.title = {area.x, area.y, std::max(0, std::min(title_w * 2, right - area.x)), key_h};
    l.disclaimer = {area.x, area.y + key_h + gap, area.w, line_h};
    l.line = {area.x, area.bottom() - line_h, area.w, line_h};
    const int top = l.disclaimer.bottom() + gap;
    const int room = l.line.y - gap - top;
    const int rows = std::max(1, (room + gap) / (row_h + gap));
    for (int r = 0; r < rows; ++r) {
        l.rows.push_back({area.x, top + r * (row_h + gap), area.w, row_h});
    }
    return l;
}

std::string_view get_voices_disclaimer() noexcept
{
    return neural_licence_note;
}

std::string download_size_text(std::uint64_t bytes)
{
    struct Unit {
        std::uint64_t size;
        const char* name;
    };
    static constexpr Unit units[] = {{1000000000u, " GB"}, {1000000u, " MB"}, {1000u, " KB"}};
    for (const auto& u : units) {
        if (bytes >= u.size) {
            const std::uint64_t tenths = (bytes * 10u + u.size / 2u) / u.size;
            if (tenths < 100u) {
                return std::to_string(tenths / 10u) + "." + std::to_string(tenths % 10u) + u.name;
            }
            return std::to_string((bytes + u.size / 2u) / u.size) + u.name;
        }
    }
    return std::to_string(bytes) + " BYTES";
}

std::string voice_pack_row_detail(const VoicePackRow& row)
{
    std::string out = download_size_text(row.size) + std::string(dot) + std::to_string(row.voices) +
                      (row.voices == 1 ? " VOICE" : " VOICES");
    const auto add = [&out](std::string_view mark, std::size_t n) {
        if (n > 0) {
            out += std::string(dot) + std::string(mark) + " " + std::to_string(n);
        }
    };
    add("NC", row.nc);
    add("RES", row.research);
    add("ARR", row.reserved);
    add("?", row.unknown);
    return out;
}

std::string_view voice_pack_state_text(VoicePackRowState state) noexcept
{
    switch (state) {
    case VoicePackRowState::installed: return "INSTALLED";
    case VoicePackRowState::update: return "UPDATE";
    case VoicePackRowState::get: break;
    }
    return "GET";
}

std::string download_percent_text(std::uint64_t done, std::uint64_t total)
{
    const std::uint64_t pct = total == 0 ? 0u : std::min<std::uint64_t>(100u, done * 100u / total);
    return std::to_string(pct) + " %";
}

std::string downloading_text(std::string_view name, std::uint64_t done, std::uint64_t total)
{
    return "DOWNLOADING " + upper(name) + std::string(dot) + download_size_text(done) + " OF " +
           download_size_text(total);
}

std::string download_failed_text(std::string_view name, std::string_view reason, std::string_view detail)
{
    std::string out = upper(name) + " NOT DOWNLOADED: " + upper(reason.empty() ? std::string_view("UNKNOWN") : reason);
    if (!detail.empty()) {
        out += std::string(dot) + upper(detail);
    }
    return out;
}

std::string download_cancelled_text(std::string_view name)
{
    return upper(name) + ": DOWNLOAD CANCELLED";
}

std::size_t get_voices_pages(std::size_t count, std::size_t rows) noexcept
{
    rows = std::max<std::size_t>(1, rows);
    return std::max<std::size_t>(1, (count + rows - 1) / rows);
}

GetVoicesRowParts layout_get_voices_row(const Rect& row)
{
    using namespace get_voices;
    GetVoicesRowParts p;
    p.key = {row.right() - state_w, row.y, state_w, row.h};
    p.remove = {p.key.x - gap - remove_w, row.y, remove_w, row.h};
    p.info = {row.x, row.y, std::max(0, p.remove.x - gap - row.x), row.h};
    return p;
}

bool voice_pack_removable(VoicePackRowState state) noexcept
{
    return state == VoicePackRowState::installed || state == VoicePackRowState::update;
}

std::string remove_pack_question(const VoicePackRow& row)
{
    return "REMOVE " + upper(row.name) + ": " + std::to_string(row.voices) + (row.voices == 1 ? " VOICE, " : " VOICES, ") +
           download_size_text(row.size) + "?";
}

std::string pack_removed_text(std::string_view name)
{
    return upper(name) + " REMOVED";
}

std::string pack_not_removed_text(std::string_view name, std::string_view reason, std::string_view detail)
{
    std::string out = upper(name) + " NOT REMOVED: " + upper(reason.empty() ? std::string_view("UNKNOWN") : reason);
    if (!detail.empty()) {
        out += std::string(dot) + upper(detail);
    }
    return out;
}

RemoveConfirm::Tap RemoveConfirm::tap(std::size_t pack, double now_ms) noexcept
{
    (void)tick(now_ms);
    if (asking_ == pack) {
        asking_.reset();
        return Tap::remove;
    }
    asking_ = pack;
    since_ = now_ms;
    return Tap::ask;
}

bool RemoveConfirm::tick(double now_ms) noexcept
{
    if (asking_.has_value() && now_ms - since_ >= get_voices::sure_ms) {
        asking_.reset();
        return true;
    }
    return false;
}

} // namespace pun::ui
