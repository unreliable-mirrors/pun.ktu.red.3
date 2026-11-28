// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/recovery.hpp>

#include <cctype>

namespace pun::ui {

namespace {

std::string upper(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// AutosaveTimer

bool AutosaveTimer::due(double now_ms, bool dirty, SetMark mark, bool busy) noexcept
{
    if (writing_) {
        return false;
    }
    if (!dirty || (holds_ && held_ == mark)) {
        since_ms_ = -1.0; // clean, or the file already holds this state: counts from the next change
        return false;
    }
    if (since_ms_ < 0.0) {
        since_ms_ = now_ms;
    }
    // Due, but a save or open first: it waits for them.
    return !busy && now_ms - since_ms_ >= interval_ms_;
}

void AutosaveTimer::started(SetMark mark, double now_ms) noexcept
{
    writing_ = true;
    writing_counts_ = true;
    writing_mark_ = mark;
    since_ms_ = now_ms; // the next one an interval after this one
}

bool AutosaveTimer::finished(bool ok) noexcept
{
    writing_ = false;
    if (ok) {
        if (writing_counts_) {
            holds_ = true;
            held_ = writing_mark_;
        }
        failed_ = false;
        return false;
    }
    const bool show = !failed_;
    failed_ = true;
    return show; // tried again an interval after this one's start
}

void AutosaveTimer::holds(SetMark mark) noexcept
{
    holds_ = true;
    held_ = mark;
    since_ms_ = -1.0;
}

void AutosaveTimer::forget() noexcept
{
    holds_ = false;
    since_ms_ = -1.0;
    writing_counts_ = false;
}

// ---------------------------------------------------------------------------
// RecoveryRules

void RecoveryRules::read(bool ok) noexcept
{
    if (offer_ == Offer::reading) {
        offer_ = ok ? Offer::offered : Offer::broken;
    }
}

void RecoveryRules::withdraw() noexcept
{
    if (offer_ != Offer::none) {
        offer_ = Offer::withdrawn;
    }
}

bool RecoveryRules::deletes(RecoveryEvent) const noexcept
{
    // Every event deletes this session's file; an earlier session's waits
    // for RECOVER or DISCARD (also through a clean quit: the next start
    // offers it again).
    return offer_ == Offer::none;
}

// ---------------------------------------------------------------------------
// Texts

std::string recovery_offer_text(std::string_view name, std::string_view time)
{
    std::string t = "RECOVER " + upper(name);
    if (!time.empty()) {
        t += " (" + upper(time) + ")";
    }
    return t;
}

std::string recovery_broken_text(std::string_view reason) { return "CAN'T RECOVER: " + upper(reason); }

std::string autosave_failed_text(std::string_view reason) { return "AUTOSAVE FAILED: " + upper(reason); }

} // namespace pun::ui
