// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Autosave and recovery in the app (issue #142, ADR 0166): SetSession with a
// real engine and the set thread, no window, the recovery folder in a temp
// folder (never the real %APPDATA%). The clock is the test's: frames are
// ticked with whatever time the test says.
//
// - Autosave writes recovery.punk3 and recovery.json 2 minutes after the
//   dot, the dot stays; a simulated crash (no clean quit) leaves them; the
//   next start offers RECOVER <name> (<time>); RECOVER restores the set at
//   its own path, dirty, and OPEN RECENT gets the set's path.
// - A save, DON'T SAVE, NEW, an opened set and a clean quit delete it.
// - DISCARD deletes it; a broken file offers only DISCARD; opening another
//   set takes the offer away and keeps the file for the next start.
// - A failed autosave says AUTOSAVE FAILED once, in lavender; an autosave
//   waits for a save.
// - An older recovery.punset (before ADR 0189) is offered, recovered and
//   deleted alike; an autosave replaces it with recovery.punk3.
// - The top bar's offer strip: RECOVER and DISCARD in the message slot.

#include "SetSession.h"
#include "TopBar.h"

#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/recovery.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/track_row_edits.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace u = pun::ui;
namespace p = pun::platform;
using pun::app::SetSession;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("recovery");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir temp;
    fs::path recovery = p::RecoveryFiles::folder(temp.dir / "settings");
    e::Engine engine;
    u::ViewModel model{engine, [this](const e::Command& c) { return engine.push_command(c); }};
    juce::Component host;
    u::TrackList row{u::max_tracks, 1};
    std::vector<std::pair<std::string, u::MessageKind>> messages;
    std::string offer;      // what the slot offers ("" when hidden)
    bool offer_can = false; // with RECOVER
    int offers_hidden = 0;
    fs::path next_choice;
    double now = 1000.0;
    std::unique_ptr<SetSession> session;

    Rig() { start(); }

    // The app starting (after a crash or a clean quit).
    void start(double interval_ms = u::autosave_interval_ms)
    {
        SetSession::Hooks hooks;
        hooks.row = [this]() -> u::TrackList& { return row; };
        hooks.opened = [this](u::TrackList r) { row.replace(std::move(r)); };
        hooks.post_message = [this](const juce::String& t, u::MessageKind k) {
            messages.emplace_back(t.toStdString(), k);
        };
        hooks.choose = [this](bool, const juce::File&, std::function<void(const juce::File&)> done) {
            done(next_choice.empty() ? juce::File() : juce::File(juce::String(next_choice.wstring().c_str())));
        };
        hooks.show_offer = [this](const juce::String& t, bool can) {
            offer = t.toStdString();
            offer_can = can;
        };
        hooks.hide_offer = [this] {
            offer.clear();
            ++offers_hidden;
        };
        SetSession::Recovery rec;
        rec.folder = recovery;
        rec.interval_ms = interval_ms;
        session = std::make_unique<SetSession>(engine, model, host, std::move(hooks), temp.dir / "sets",
                                               temp.dir / "settings" / "recent-sets.txt", std::move(rec));
    }
    // A crash: the session goes without end_cleanly(), and the engine
    // starts again with an empty set.
    void crash_and_restart(double interval_ms = u::autosave_interval_ms)
    {
        session.reset();
        REQUIRE(engine.restore_set(e::SetState{}));
        row.replace(u::TrackList(u::max_tracks, 1));
        offer.clear();
        start(interval_ms);
    }

    void frame(double advance_ms = 10.0)
    {
        now += advance_ms;
        (void)model.update(now);
        session->tick(now);
    }
    template <typename F>
    bool frames_until(F done, int max_frames = 400)
    {
        for (int i = 0; i < max_frames; ++i) {
            frame();
            if (done()) {
                return true;
            }
            // The set thread's jobs finish before the next frame (issue #156:
            // a 20 ms wait per frame ran out of frames under load).
            if (!session->io().wait_idle(std::chrono::seconds(30))) {
                return false;
            }
        }
        return false;
    }
    bool settle()
    {
        return frames_until([this] {
            return !session->saving() && !session->opening() && session->io().outstanding() == 0;
        });
    }
    // Two minutes on, then the autosave written.
    bool autosave()
    {
        frame();
        frame(u::autosave_interval_ms + 10.0);
        if (!session->autosave().writing()) {
            return false;
        }
        return settle();
    }
    [[nodiscard]] bool file_there() const { return fs::is_regular_file(p::RecoveryFiles::set_file(recovery)); }
    [[nodiscard]] bool info_there() const { return fs::is_regular_file(p::RecoveryFiles::info_file(recovery)); }
    [[nodiscard]] double tempo() const { return engine.capture_set().transport.tempo_bpm; }
    [[nodiscard]] std::string last() const { return messages.empty() ? std::string() : messages.back().first; }
};

} // namespace

TEST_CASE("recovery: autosave, a crash, the offer at the next start, RECOVER", "[ui][sets][recovery]")
{
    Rig r;
    auto& s = *r.session;
    CHECK_FALSE(s.offering());
    CHECK(r.offer.empty());

    // A titled set with unsaved changes.
    r.next_choice = r.temp.dir / "Friday Gig";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    const fs::path gig = r.temp.dir / "Friday Gig.punk3";
    REQUIRE(s.path() == gig);
    REQUIRE(r.model.set_tempo(123.0));
    (void)u::add_row_track(r.model, r.row); // a step (issue #458)
    u::rename_row_track(r.model, r.row, 1, "BASS");
    REQUIRE(s.dirty());

    // Not before 2 minutes; then written on the set thread, quietly.
    r.frame();
    r.frame(60'000.0);
    CHECK_FALSE(s.autosave().writing());
    CHECK_FALSE(r.file_there());
    const auto before = r.messages.size();
    r.frame(60'010.0);
    REQUIRE(s.autosave().writing());
    REQUIRE(r.settle());
    CHECK(r.file_there());
    CHECK(r.info_there());
    CHECK(r.messages.size() == before); // no message on success
    CHECK(s.dirty());                   // not a save: the dot stays
    CHECK(s.name() == "FRIDAY GIG");
    const auto info = p::RecoveryFiles::read_info(r.recovery);
    REQUIRE(info);
    CHECK(info->set_path == gig);
    CHECK(info->name == "FRIDAY GIG");
    CHECK(info->written_ms > 0);
    const auto file = p::SetFile::read(p::RecoveryFiles::set_file(r.recovery));
    REQUIRE(file.state);
    CHECK(file.state->transport.tempo_bpm == 123.0);
    // The set's own file is untouched.
    CHECK(p::SetFile::read(gig).state->transport.tempo_bpm == e::SetTransport{}.tempo_bpm);

    // Nothing new: no second write, however long.
    r.frame(500'000.0);
    CHECK_FALSE(s.autosave().writing());

    // A crash, and the next start: the offer, while the app stays usable.
    r.crash_and_restart();
    auto& s2 = *r.session;
    CHECK(s2.recovery_rules().offer() == u::RecoveryRules::Offer::reading);
    REQUIRE(r.frames_until([&] { return s2.offering(); }));
    CHECK(s2.offer_can_recover());
    CHECK(r.offer_can);
    const std::string expected =
        "RECOVER FRIDAY GIG (" + SetSession::recovery_time_text(info->written_ms).toStdString() + ")";
    CHECK(r.offer == expected);
    CHECK(s2.offer_text().toStdString() == expected);
    CHECK_FALSE(s2.prompt().asking()); // not a modal
    CHECK(s2.name() == "UNTITLED");
    REQUIRE(r.model.set_tempo(99.0)); // playing on meanwhile
    // The earlier session's file is not overwritten meanwhile.
    r.frame(200'000.0);
    CHECK_FALSE(s2.autosave().writing());

    // RECOVER: dirty now, so the box asks first; DON'T SAVE goes on (and
    // keeps the recovery file: it is the one being recovered).
    s2.recover();
    REQUIRE(s2.prompt().asking());
    s2.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(r.last() == "RECOVERED FRIDAY GIG");
    CHECK(r.offer.empty());
    CHECK_FALSE(s2.offering());
    CHECK(r.tempo() == 123.0);
    REQUIRE(r.row.count() == 2);
    CHECK(r.row.name(1) == "BASS");
    CHECK(s2.path() == gig); // its own path, not the recovery file's
    CHECK(s2.name() == "FRIDAY GIG");
    CHECK(s2.dirty());
    REQUIRE_FALSE(s2.recent().empty());
    CHECK(u::same_set_path(s2.recent().paths().front(), gig));
    for (const auto& path : s2.recent().paths()) {
        CHECK_FALSE(u::same_set_path(path, p::RecoveryFiles::set_file(r.recovery)));
    }
    CHECK(r.file_there()); // kept: it holds the recovered set

    // It holds that state: no autosave until a change; then one.
    r.frame(500'000.0);
    CHECK_FALSE(s2.autosave().writing());
    REQUIRE(r.model.set_tempo(124.0));
    REQUIRE(r.autosave());
    CHECK(p::SetFile::read(p::RecoveryFiles::set_file(r.recovery)).state->transport.tempo_bpm == 124.0);

    // SAVE: written to its own file, the dot goes, the recovery file too.
    s2.command(u::SetCommand::save);
    REQUIRE(r.settle());
    CHECK(r.last() == "SAVED FRIDAY GIG");
    CHECK_FALSE(s2.dirty());
    CHECK_FALSE(r.file_there());
    CHECK_FALSE(r.info_there());
    CHECK(p::SetFile::read(gig).state->transport.tempo_bpm == 124.0);
}

TEST_CASE("recovery: an untitled set recovers as UNTITLED", "[ui][sets][recovery]")
{
    Rig r;
    REQUIRE(r.model.set_tempo(141.0));
    REQUIRE(r.autosave());
    REQUIRE(r.file_there());
    CHECK(p::RecoveryFiles::read_info(r.recovery)->set_path.empty());
    r.crash_and_restart();
    auto& s = *r.session;
    REQUIRE(r.frames_until([&] { return s.offering(); }));
    CHECK(r.offer.rfind("RECOVER UNTITLED (", 0) == 0);
    s.recover(); // clean: no box
    CHECK_FALSE(s.prompt().asking());
    REQUIRE(r.settle());
    CHECK(r.tempo() == 141.0);
    CHECK(s.path().empty());
    CHECK(s.name() == "UNTITLED");
    CHECK(s.dirty());
    CHECK(s.recent().empty()); // nothing to remember
}

TEST_CASE("recovery: a save, DON'T SAVE, NEW, an opened set and a clean quit delete it", "[ui][sets][recovery]")
{
    Rig r;
    auto& s = *r.session;

    // A save.
    REQUIRE(r.model.set_tempo(101.0));
    REQUIRE(r.autosave());
    REQUIRE(r.file_there());
    s.save_to(r.temp.dir / "a");
    REQUIRE(r.settle());
    CHECK_FALSE(r.file_there());

    // DON'T SAVE before NEW (and NEW itself).
    REQUIRE(r.model.set_tempo(102.0));
    REQUIRE(r.autosave());
    REQUIRE(r.file_there());
    s.command(u::SetCommand::new_set);
    REQUIRE(s.prompt().asking());
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK_FALSE(r.file_there());
    CHECK(s.name() == "UNTITLED");

    // An opened set (through DON'T SAVE: an autosave needs the dot).
    REQUIRE(r.model.set_tempo(103.0));
    REQUIRE(r.autosave());
    REQUIRE(r.file_there());
    s.open_path(r.temp.dir / "a.punk3");
    REQUIRE(s.prompt().asking());
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(s.name() == "A");
    CHECK_FALSE(r.file_there());

    // CANCEL keeps it.
    REQUIRE(r.model.set_tempo(104.0));
    REQUIRE(r.autosave());
    s.command(u::SetCommand::new_set);
    s.prompt().press(2);
    REQUIRE(r.settle());
    CHECK(r.file_there());

    // A clean quit.
    s.end_cleanly();
    REQUIRE(r.settle());
    CHECK_FALSE(r.file_there());
    CHECK_FALSE(r.info_there());

    // A crash keeps it, and nothing is offered for a clean quit's start.
    REQUIRE(r.autosave()); // still dirty since the CANCEL
    REQUIRE(r.file_there());
    r.session->end_cleanly();
    r.crash_and_restart(); // after a clean quit's delete: nothing there
    REQUIRE(r.settle());
    CHECK_FALSE(r.session->offering());
    CHECK(r.session->recovery_rules().offer() == u::RecoveryRules::Offer::none);
}

TEST_CASE("recovery: DISCARD deletes it; opening another set keeps it for the next start", "[ui][sets][recovery]")
{
    Rig r;
    REQUIRE(r.model.set_tempo(111.0));
    REQUIRE(r.autosave());
    r.crash_and_restart();
    {
        auto& s = *r.session;
        REQUIRE(r.frames_until([&] { return s.offering(); }));
        // NEW before answering: the offer goes, the file stays, no autosave
        // overwrites it, and a clean quit leaves it.
        s.command(u::SetCommand::new_set);
        REQUIRE(r.settle());
        CHECK_FALSE(s.offering());
        CHECK(r.offer.empty());
        CHECK(s.recovery_rules().offer() == u::RecoveryRules::Offer::withdrawn);
        CHECK(r.file_there());
        REQUIRE(r.model.set_tempo(77.0));
        r.frame();
        r.frame(500'000.0);
        CHECK_FALSE(s.autosave().writing());
        s.end_cleanly();
        REQUIRE(r.settle());
        CHECK(r.file_there());
        CHECK(p::SetFile::read(p::RecoveryFiles::set_file(r.recovery)).state->transport.tempo_bpm == 111.0);
    }
    // Offered again; DISCARD deletes both files, and nothing comes back.
    r.crash_and_restart();
    auto& s = *r.session;
    REQUIRE(r.frames_until([&] { return s.offering(); }));
    s.discard_recovery();
    CHECK_FALSE(s.offering());
    CHECK(r.offer.empty());
    REQUIRE(r.settle());
    CHECK_FALSE(r.file_there());
    CHECK_FALSE(r.info_there());
    CHECK(r.tempo() == e::SetTransport{}.tempo_bpm); // the set as it was
    CHECK(s.recovery_rules().may_autosave());
    r.crash_and_restart();
    REQUIRE(r.settle());
    CHECK_FALSE(r.session->offering());
}

TEST_CASE("recovery: a broken recovery file offers only DISCARD", "[ui][sets][recovery]")
{
    Rig r;
    r.session.reset();
    fs::create_directories(r.recovery);
    { std::ofstream(p::RecoveryFiles::set_file(r.recovery), std::ios::binary) << "not a zip"; }
    r.start();
    auto& s = *r.session;
    REQUIRE(r.frames_until([&] { return s.offering(); }));
    CHECK(r.offer == "CAN'T RECOVER: NOT A ZIP");
    CHECK_FALSE(r.offer_can);
    CHECK_FALSE(s.offer_can_recover());
    s.recover(); // not offered: nothing happens
    CHECK_FALSE(s.opening());
    CHECK_FALSE(s.prompt().asking());
    CHECK(s.offering());
    s.discard_recovery();
    REQUIRE(r.settle());
    CHECK_FALSE(s.offering());
    CHECK_FALSE(r.file_there());
}

TEST_CASE("recovery: an older recovery.punset is offered, recovered and deleted alike", "[ui][sets][recovery]")
{
    Rig r;
    CHECK(p::RecoveryFiles::set_file(r.recovery).filename() == "recovery.punk3");
    CHECK(p::RecoveryFiles::old_set_file(r.recovery).filename() == "recovery.punset");
    // Left by a version before ADR 0189: recovery.punset and its info.
    const fs::path gig = r.temp.dir / "Old Gig.punset";
    auto leave_old = [&](double tempo) {
        r.session.reset();
        e::SetState state;
        state.transport.tempo_bpm = tempo;
        REQUIRE(p::SetFile::write(p::RecoveryFiles::old_set_file(r.recovery), state).ok);
        const p::RecoveryInfo info{gig, "OLD GIG", 1764150000000};
        std::ofstream(p::RecoveryFiles::info_file(r.recovery), std::ios::binary)
            << p::RecoveryFiles::info_json(info);
    };
    auto old_there = [&] { return fs::is_regular_file(p::RecoveryFiles::old_set_file(r.recovery)); };

    // Offered, and RECOVER restores it at its own (.punset) path.
    leave_old(131.0);
    CHECK(p::RecoveryFiles::exists(r.recovery));
    CHECK(p::RecoveryFiles::found_set_file(r.recovery) == p::RecoveryFiles::old_set_file(r.recovery));
    r.start();
    {
        auto& s = *r.session;
        REQUIRE(r.frames_until([&] { return s.offering(); }));
        CHECK(s.offer_can_recover());
        CHECK(r.offer.rfind("RECOVER OLD GIG (", 0) == 0);
        s.recover();
        REQUIRE(r.settle());
        CHECK(r.last() == "RECOVERED OLD GIG");
        CHECK(r.tempo() == 131.0);
        CHECK(s.path() == gig);
        CHECK(s.name() == "OLD GIG");
        CHECK(old_there()); // kept, as the new name would be
        // An autosave writes recovery.punk3 and the old file goes.
        REQUIRE(r.model.set_tempo(132.0));
        REQUIRE(r.autosave());
        CHECK(r.file_there());
        CHECK_FALSE(old_there());
        CHECK(p::RecoveryFiles::found_set_file(r.recovery) == p::RecoveryFiles::set_file(r.recovery));
        CHECK(p::SetFile::read(p::RecoveryFiles::set_file(r.recovery)).state->transport.tempo_bpm == 132.0);
        // A clean quit deletes it.
        s.end_cleanly();
        REQUIRE(r.settle());
        CHECK_FALSE(r.file_there());
        CHECK_FALSE(r.info_there());
    }

    // DISCARD deletes an old one; nothing comes back.
    leave_old(133.0);
    r.start();
    {
        auto& s = *r.session;
        REQUIRE(r.frames_until([&] { return s.offering(); }));
        s.discard_recovery();
        REQUIRE(r.settle());
        CHECK_FALSE(old_there());
        CHECK_FALSE(r.info_there());
        CHECK_FALSE(p::RecoveryFiles::exists(r.recovery));
    }

    // A clean quit with the offer unanswered keeps an old one, as it keeps
    // a new one: offered again at the next start.
    leave_old(134.0);
    r.start();
    {
        auto& s = *r.session;
        REQUIRE(r.frames_until([&] { return s.offering(); }));
        s.end_cleanly();
        REQUIRE(r.settle());
        CHECK(old_there());
    }
    r.start();
    REQUIRE(r.frames_until([&] { return r.session->offering(); }));
}

TEST_CASE("recovery: a failed autosave says so once, quietly; an autosave waits for a save", "[ui][sets][recovery]")
{
    Rig r;
    auto& s = *r.session;
    // The recovery folder can't be made: a file stands where it would be.
    fs::create_directories(r.recovery.parent_path());
    { std::ofstream(r.recovery) << "x"; }
    REQUIRE(r.model.set_tempo(90.0));
    REQUIRE(r.autosave());
    REQUIRE_FALSE(r.messages.empty());
    CHECK(r.last().rfind("AUTOSAVE FAILED: ", 0) == 0);
    CHECK(r.messages.back().second == u::MessageKind::info); // lavender, not red
    CHECK(s.dirty());
    const auto count = r.messages.size();
    REQUIRE(r.autosave()); // tried again, failing again: no second message
    CHECK(r.messages.size() == count);
    fs::remove(r.recovery);

    // Due while a save is asked for: it waits for the save.
    REQUIRE(r.model.set_tempo(91.0));
    r.frame();
    r.frame(u::autosave_interval_ms + 10.0);
    REQUIRE(s.autosave().writing()); // now it can be written
    REQUIRE(r.settle());
    CHECK(r.file_there());
    REQUIRE(r.model.set_tempo(92.0));
    s.save_to(r.temp.dir / "b");
    REQUIRE(r.model.set_tempo(93.0)); // after the save's capture: still dirty
    r.frame(u::autosave_interval_ms + 10.0);
    CHECK_FALSE(s.autosave().writing()); // due, but the save goes first
    REQUIRE(r.settle());
    CHECK(r.last() == "SAVED B");
    CHECK(s.dirty());
    CHECK_FALSE(r.file_there()); // the save deleted it; counting again from here
    REQUIRE(r.autosave());
    CHECK(r.file_there());
}

TEST_CASE("recovery: the offer in the top bar's message slot", "[ui][sets][recovery]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    pun::app::TopBarComponent bar(model);
    bar.setBounds(0, 0, 1920, 48);
    int recovers = 0;
    int discards = 0;
    bar.on_recover = [&] { ++recovers; };
    bar.on_discard = [&] { ++discards; };
    const auto& slot = bar.bar_layout()[u::BarPart::message];
    CHECK_FALSE(bar.offering());

    bar.show_offer("Recover Friday Gig (14:32)", true);
    CHECK(bar.offering());
    CHECK(bar.offer_text() == "RECOVER FRIDAY GIG (14:32)");
    const auto rec = bar.offer_button(true);
    const auto dis = bar.offer_button(false);
    CHECK(dis.getEnd() == slot.w);
    CHECK(rec.getEnd() == dis.getStart());
    CHECK(rec.getLength() >= 80); // big hit targets
    CHECK(bar.bar_layout()[u::BarPart::keys].w == 0); // it covers KEYS, at 1920 too
    CHECK(slot.w - 2 * rec.getLength() >= 200);       // room for the text
    bar.part_pressed(u::BarPart::message, static_cast<float>(rec.getStart() + 10));
    CHECK(recovers == 1);
    bar.part_pressed(u::BarPart::message, static_cast<float>(dis.getStart() + 10));
    CHECK(discards == 1);
    // A message over it takes the line; a tap on the text clears it, the
    // offer stays.
    bar.post_message("SAVED GIG", u::MessageKind::info);
    CHECK(bar.message().shown());
    bar.part_pressed(u::BarPart::message, 10.0f);
    CHECK_FALSE(bar.message().shown());
    CHECK(bar.offering());
    CHECK(recovers == 1);

    // Broken: only DISCARD; at 1280 the slot covers KEYS as a message does.
    bar.setBounds(0, 0, 1280, 48);
    bar.show_offer("CAN'T RECOVER: NOT A ZIP", false);
    CHECK(bar.offer_button(true).isEmpty());
    CHECK(bar.bar_layout()[u::BarPart::keys].w == 0);
    bar.part_pressed(u::BarPart::message, static_cast<float>(bar.offer_button(false).getStart() - 20));
    CHECK(recovers == 1);
    bar.part_pressed(u::BarPart::message, static_cast<float>(bar.offer_button(false).getStart() + 5));
    CHECK(discards == 2);
    bar.hide_offer();
    CHECK_FALSE(bar.offering());
    CHECK(bar.bar_layout()[u::BarPart::keys].w > 0);

    // A paint with the offer up (no window; into an image).
    bar.show_offer("RECOVER GIG (14:32)", true);
    juce::Image img(juce::Image::RGB, 1280, 48, true);
    juce::Graphics g(img);
    bar.paintEntireComponent(g, false);
}

TEST_CASE("recovery: a 3.0.1 recovery file's sends move into slots, and RECOVERED says so", "[ui][sets][recovery]")
{
    // Issue #222: left by 3.0.1, with a send into each return (both ON).
    Rig r;
    r.session.reset();
    const std::string json = R"({ "format": 1, "app": "pun.ktu.red.3", "transport": { "tempo_bpm": 133 },
        "channels": [ { "sends": [ { "amount_db": -6 }, { "amount_db": -10, "tap": "pre" } ] } ] })";
    {
        juce::ZipFile::Builder zip;
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 6, "set.json",
                     juce::Time::getCurrentTime());
        fs::create_directories(r.recovery);
        juce::FileOutputStream out(juce::File(juce::String(p::RecoveryFiles::set_file(r.recovery).wstring().c_str())));
        REQUIRE(out.openedOk());
        REQUIRE(zip.writeToStream(out, nullptr));
    }
    const p::RecoveryInfo info{r.temp.dir / "Old Gig.punk3", "OLD GIG", 1764150000000};
    std::ofstream(p::RecoveryFiles::info_file(r.recovery), std::ios::binary) << p::RecoveryFiles::info_json(info);
    r.start();
    auto& s = *r.session;
    REQUIRE(r.frames_until([&] { return s.offering(); }));
    CHECK(s.offer_can_recover());
    s.recover();
    REQUIRE(r.settle());
    CHECK(r.last() == "RECOVERED OLD GIG \xc2\xb7 SENDS MOVED INTO SLOTS ON 1 TRACK");
    CHECK(r.tempo() == 133.0);
    CHECK(r.engine.track_fx(0).slots[0].type == e::EffectType::delay);
    CHECK(r.engine.track_fx(0).slots[1].type == e::EffectType::reverb);
    CHECK(s.dirty()); // a recovered set is unsaved, as always
}
