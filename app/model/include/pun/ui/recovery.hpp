// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Autosave and recovery (issue #142, ADR 0166): the plain logic, unit tested
// without a window or files. The app's SetSession runs it with the set
// thread (platform::SetIo) and the recovery files (platform/recovery_file).
//
// - AutosaveTimer: while the set has unsaved changes, an autosave is due
//   every interval (2 minutes), counted from when the dot appeared or the
//   last autosave started. Never while a save or open is queued or running
//   (it waits for them), never for a state the recovery file already holds.
//   The clock is the caller's: every call takes `now_ms` (the frame's clock
//   in the app, any numbers in tests).
// - RecoveryRules: when the recovery file goes (a save, DON'T SAVE, NEW, an
//   opened set, a clean quit) and the offer at start. A file left by an
//   earlier session is the player's until they answer RECOVER or DISCARD:
//   until then no event deletes it and no autosave overwrites it, and a
//   clean quit leaves it for the next start.
// - The texts: RECOVER <NAME> (<time>), CAN'T RECOVER: <reason>, AUTOSAVE
//   FAILED: <reason>.
//
// An autosave is not a save: it never touches the clean mark (SetDirty).
// Message thread only.

#include <pun/ui/set_session.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace pun::ui {

inline constexpr double autosave_interval_ms = 120'000.0;

class AutosaveTimer {
public:
    explicit AutosaveTimer(double interval_ms = autosave_interval_ms) noexcept : interval_ms_(interval_ms) {}

    // Each frame. `dirty`: the dot shows; `mark`: the set's mark now; `busy`:
    // a save or open is asked for, being written or read, or the unsaved box
    // or a chooser is up. True when an autosave should start now.
    [[nodiscard]] bool due(double now_ms, bool dirty, SetMark mark, bool busy) noexcept;
    // An autosave of `mark` went to the set thread.
    void started(SetMark mark, double now_ms) noexcept;
    // It finished. True when a failure should be shown: the first one since
    // the last success (AUTOSAVE FAILED shows once).
    [[nodiscard]] bool finished(bool ok) noexcept;
    // The recovery file holds `mark` (a recovered set: the file is its state).
    void holds(SetMark mark) noexcept;
    // The recovery file was deleted: it holds nothing, and the count starts
    // again from the next change (an autosave in flight doesn't count).
    void forget() noexcept;

    [[nodiscard]] bool writing() const noexcept { return writing_; }
    [[nodiscard]] double interval_ms() const noexcept { return interval_ms_; }
    // When the next one is due (-1: not counting, the set is clean).
    [[nodiscard]] double due_at_ms() const noexcept { return since_ms_ < 0.0 ? -1.0 : since_ms_ + interval_ms_; }

private:
    double interval_ms_;
    double since_ms_ = -1.0; // dirty since, or the last autosave's start
    bool writing_ = false;
    bool writing_counts_ = false; // false once forget() came during the write
    SetMark writing_mark_;
    bool holds_ = false;
    SetMark held_;
    bool failed_ = false; // shown since the last success
};

enum class RecoveryEvent : std::uint8_t {
    saved,      // a save of the current set succeeded
    dont_save,  // DON'T SAVE in the unsaved box
    new_set,    // NEW replaced the set
    opened,     // another set was opened
    clean_quit, // the app quits normally
};

class RecoveryRules {
public:
    enum class Offer : std::uint8_t {
        none,      // no file from an earlier session (or answered)
        reading,   // found at start, being read on the set thread
        offered,   // RECOVER / DISCARD in the message slot
        broken,    // CAN'T RECOVER: only DISCARD
        withdrawn, // the player opened or made another set: no offer, the file kept
    };

    // At start: a recovery file is there.
    void found() noexcept { offer_ = Offer::reading; }
    // Its read finished.
    void read(bool ok) noexcept;
    // RECOVER opened it (the file now holds this session's set) or DISCARD
    // deleted it.
    void answered() noexcept { offer_ = Offer::none; }
    // Another set replaced this one before the player answered.
    void withdraw() noexcept;

    // The recovery file is deleted on `event` (false: an unanswered file of
    // an earlier session stays).
    [[nodiscard]] bool deletes(RecoveryEvent event) const noexcept;
    // This session may write the recovery file.
    [[nodiscard]] bool may_autosave() const noexcept { return offer_ == Offer::none; }
    // The offer shows in the message slot.
    [[nodiscard]] bool showing() const noexcept { return offer_ == Offer::offered || offer_ == Offer::broken; }
    [[nodiscard]] bool can_recover() const noexcept { return offer_ == Offer::offered; }
    [[nodiscard]] Offer offer() const noexcept { return offer_; }

private:
    Offer offer_ = Offer::none;
};

// "RECOVER FRIDAY GIG (14:32)"; `time` as the app formats it.
[[nodiscard]] std::string recovery_offer_text(std::string_view name, std::string_view time);
// "CAN'T RECOVER: NOT A ZIP" (the reason in capitals).
[[nodiscard]] std::string recovery_broken_text(std::string_view reason);
// "AUTOSAVE FAILED: DISK FULL".
[[nodiscard]] std::string autosave_failed_text(std::string_view reason);

} // namespace pun::ui
