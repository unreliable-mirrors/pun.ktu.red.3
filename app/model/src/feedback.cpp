// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/feedback.hpp>

#include <pun/ui/help_topics.hpp>

#include <array>
#include <cmath>
#include <cstdio>

namespace pun::ui {

namespace {

constexpr std::array<FeedbackEntry, 5> entries{{
    {FeedbackItem::manual, "MANUAL", "manual"},
    {FeedbackItem::ask, "ASK A QUESTION", "ask"},
    {FeedbackItem::idea, "SUGGEST AN IDEA", "idea"},
    {FeedbackItem::report_bug, "REPORT A BUG", "report_bug"},
    {FeedbackItem::open_log, "OPEN LOG FOLDER", "open_log"},
}};

std::string number(double value, int decimals)
{
    std::array<char, 32> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%.*f", decimals, value);
    return buffer.data();
}

} // namespace

std::string_view report_bug_message(std::string_view url) noexcept
{
    return url.find("&system=") != std::string_view::npos ? system_filled_message : system_copied_message;
}

std::string system_prefill(std::string_view system, std::size_t url_size)
{
    if (system.empty()) {
        return {};
    }
    std::string p = "&system=" + url_encode(system);
    return url_size + p.size() > feedback_url_max ? std::string() : p;
}

std::span<const FeedbackEntry> feedback_entries() noexcept
{
    return entries;
}

const FeedbackEntry& feedback_entry(FeedbackItem item) noexcept
{
    for (const auto& e : entries) {
        if (e.item == item) {
            return e;
        }
    }
    return entries[0];
}

std::optional<FeedbackItem> parse_feedback_action(std::string_view action) noexcept
{
    for (const auto& e : entries) {
        if (e.action == action) {
            return e.item;
        }
    }
    return std::nullopt;
}

std::string url_encode(std::string_view text)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'
                        || c == '.' || c == '_' || c == '~';
        if (plain) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

std::string system_block(const SystemInfo& info)
{
    std::string s;
    s += "pun.ktu.red.3: " + (info.app_version.empty() ? std::string("unknown") : info.app_version) + "\n";
    s += "OS: " + (info.os.empty() ? std::string("unknown") : info.os) + "\n";
    const bool open = !info.driver_type.empty() && info.sample_rate > 0.0;
    s += "Audio driver: " + (open ? info.driver_type : std::string("none open")) + "\n";
    if (open) {
        const bool whole = std::abs(info.sample_rate - std::round(info.sample_rate)) < 0.001;
        s += "Sample rate: " + number(info.sample_rate, whole ? 0 : 1) + " Hz\n";
        s += "Buffer: " + std::to_string(info.buffer_size) + " frames ("
           + number(1000.0 * info.buffer_size / info.sample_rate, 1) + " ms)\n";
    }
    s += "CPU ALARMs this session: " + std::to_string(info.cpu_alarms) + "\n";
    return s;
}

std::string feedback_url(FeedbackItem item, std::string_view version, std::string_view system)
{
    switch (item) {
    case FeedbackItem::manual: return help_url(HelpTopic::contents, version);
    case FeedbackItem::ask: return std::string(discussions_new_url) + "q-a";
    case FeedbackItem::idea: return std::string(discussions_new_url) + "ideas";
    case FeedbackItem::report_bug: {
        std::string url = std::string(discussions_new_url) + "bug-reports";
        // The form's System field from the link (ADR 0408); drop this line if
        // GitHub stops taking it: the block is on the clipboard as well.
        url += system_prefill(system, url.size());
        return url;
    }
    case FeedbackItem::open_log: return {};
    }
    return {};
}

} // namespace pun::ui
