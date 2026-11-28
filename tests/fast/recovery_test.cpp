// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Autosave and recovery (issue #142, ADR 0166): the plain rules. The timer
// (driven by the caller's clock): due 120 s after the dot appeared, never
// while clean, waiting for a save or open, not again for a state the file
// holds, a failure shown once. The deletes: every event deletes this
// session's file; an earlier session's file waits for RECOVER or DISCARD.
// The texts.

#include <pun/ui/recovery.hpp>

#include <catch2/catch_test_macros.hpp>

namespace u = pun::ui;
using Offer = u::RecoveryRules::Offer;

TEST_CASE("recovery: an autosave is due 2 minutes after the dot, never while clean", "[sets][recovery]")
{
    u::AutosaveTimer t;
    CHECK(t.interval_ms() == 120'000.0);
    const u::SetMark clean{1, 1};
    const u::SetMark changed{2, 1};

    // Clean: never, however long.
    CHECK_FALSE(t.due(0.0, false, clean, false));
    CHECK_FALSE(t.due(1'000'000.0, false, clean, false));
    CHECK(t.due_at_ms() < 0.0);

    // The dot at 1000 s: due at 1120 s.
    CHECK_FALSE(t.due(1'000'000.0, true, changed, false));
    CHECK(t.due_at_ms() == 1'120'000.0);
    CHECK_FALSE(t.due(1'119'999.0, true, changed, false));
    // Due, but a save or open is asked for or running: it waits for them.
    CHECK_FALSE(t.due(1'120'000.0, true, changed, true));
    CHECK_FALSE(t.due(1'130'000.0, true, changed, true));
    CHECK(t.due(1'130'010.0, true, changed, false));

    // Started: not again while it writes, then the file holds that state.
    t.started(changed, 1'130'010.0);
    CHECK(t.writing());
    CHECK_FALSE(t.due(2'000'000.0, true, changed, false));
    CHECK_FALSE(t.finished(true));
    CHECK_FALSE(t.writing());
    CHECK_FALSE(t.due(2'000'000.0, true, changed, false)); // nothing new to write
    CHECK_FALSE(t.due(9'000'000.0, true, changed, false));

    // A change: counted from the change.
    const u::SetMark more{3, 1};
    CHECK_FALSE(t.due(9'000'000.0, true, more, false));
    CHECK_FALSE(t.due(9'119'999.0, true, more, false));
    CHECK(t.due(9'120'000.0, true, more, false));

    // Clean again (saved): the count stops; the next dot starts it over.
    CHECK_FALSE(t.due(9'120'010.0, false, more, false));
    CHECK(t.due_at_ms() < 0.0);
    const u::SetMark again{4, 1};
    CHECK_FALSE(t.due(9'200'000.0, true, again, false));
    CHECK(t.due(9'320'000.0, true, again, false));
}

TEST_CASE("recovery: a change during an autosave is due an interval after its start", "[sets][recovery]")
{
    u::AutosaveTimer t(10'000.0); // --autosave-seconds=10
    const u::SetMark a{2, 0};
    const u::SetMark b{3, 0};
    CHECK_FALSE(t.due(0.0, true, a, false));
    REQUIRE(t.due(10'000.0, true, a, false));
    t.started(a, 10'000.0);
    CHECK_FALSE(t.finished(true));
    CHECK_FALSE(t.due(15'000.0, true, b, false)); // changed while it wrote
    CHECK(t.due(20'000.0, true, b, false));
}

TEST_CASE("recovery: a failed autosave shows once, and is tried again", "[sets][recovery]")
{
    u::AutosaveTimer t;
    const u::SetMark m{2, 0};
    (void)t.due(0.0, true, m, false);
    REQUIRE(t.due(120'000.0, true, m, false));
    t.started(m, 120'000.0);
    CHECK(t.finished(false)); // the first failure shows
    CHECK_FALSE(t.due(239'999.0, true, m, false));
    REQUIRE(t.due(240'000.0, true, m, false)); // tried again an interval later
    t.started(m, 240'000.0);
    CHECK_FALSE(t.finished(false)); // not again
    REQUIRE(t.due(360'000.0, true, m, false));
    t.started(m, 360'000.0);
    CHECK_FALSE(t.finished(true));
    const u::SetMark n{3, 0};
    REQUIRE(t.due(480'000.0, true, n, false));
    t.started(n, 480'000.0);
    CHECK(t.finished(false)); // after a success, a failure shows again
}

TEST_CASE("recovery: a deleted file holds nothing; a recovered set's file holds it", "[sets][recovery]")
{
    u::AutosaveTimer t;
    const u::SetMark m{2, 0};
    (void)t.due(0.0, true, m, false);
    REQUIRE(t.due(120'000.0, true, m, false));
    t.started(m, 120'000.0);
    t.forget(); // deleted while it wrote: the write doesn't count
    CHECK_FALSE(t.finished(true));
    CHECK_FALSE(t.due(130'000.0, true, m, false));
    CHECK(t.due(250'000.0, true, m, false));

    // RECOVER: the set is dirty (forced) and the file is its state.
    u::AutosaveTimer r;
    r.holds(m);
    CHECK_FALSE(r.due(0.0, true, m, false));
    CHECK_FALSE(r.due(1'000'000.0, true, m, false));
    const u::SetMark changed{3, 0};
    CHECK_FALSE(r.due(1'000'000.0, true, changed, false));
    CHECK(r.due(1'120'000.0, true, changed, false));
}

TEST_CASE("recovery: what deletes the file, and the offer at start", "[sets][recovery]")
{
    const u::RecoveryEvent all[] = {u::RecoveryEvent::saved, u::RecoveryEvent::dont_save, u::RecoveryEvent::new_set,
                                    u::RecoveryEvent::opened, u::RecoveryEvent::clean_quit};
    // No file from an earlier session: every event deletes this session's.
    u::RecoveryRules none;
    CHECK(none.offer() == Offer::none);
    CHECK(none.may_autosave());
    CHECK_FALSE(none.showing());
    for (const auto e : all) {
        CHECK(none.deletes(e));
    }

    // A file found at start: read, then offered; until answered no event
    // deletes it and no autosave overwrites it.
    u::RecoveryRules r;
    r.found();
    CHECK(r.offer() == Offer::reading);
    CHECK_FALSE(r.showing());
    CHECK_FALSE(r.may_autosave());
    r.read(true);
    CHECK(r.offer() == Offer::offered);
    CHECK(r.showing());
    CHECK(r.can_recover());
    for (const auto e : all) {
        CHECK_FALSE(r.deletes(e));
    }
    // Another set opened or made: the offer goes, the file stays.
    r.withdraw();
    CHECK(r.offer() == Offer::withdrawn);
    CHECK_FALSE(r.showing());
    CHECK_FALSE(r.may_autosave());
    CHECK_FALSE(r.deletes(u::RecoveryEvent::clean_quit)); // offered again at the next start
    r.read(true); // a late read changes nothing
    CHECK(r.offer() == Offer::withdrawn);

    // A broken file: only DISCARD.
    u::RecoveryRules b;
    b.found();
    b.read(false);
    CHECK(b.offer() == Offer::broken);
    CHECK(b.showing());
    CHECK_FALSE(b.can_recover());
    // Answered (RECOVER or DISCARD): this session's file from now on.
    b.answered();
    CHECK(b.may_autosave());
    for (const auto e : all) {
        CHECK(b.deletes(e));
    }
}

TEST_CASE("recovery: the offer's and the failure's texts", "[sets][recovery]")
{
    CHECK(u::recovery_offer_text("Friday Gig", "14:32") == "RECOVER FRIDAY GIG (14:32)");
    CHECK(u::recovery_offer_text("UNTITLED", "25 Nov 09:05") == "RECOVER UNTITLED (25 NOV 09:05)");
    CHECK(u::recovery_offer_text("GIG", "") == "RECOVER GIG");
    CHECK(u::recovery_broken_text("not a zip") == "CAN'T RECOVER: NOT A ZIP");
    CHECK(u::autosave_failed_text("Disk full") == "AUTOSAVE FAILED: DISK FULL");
}
