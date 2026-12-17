// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GET VOICES... (issue #394, ADR 0416), the plain part: the panel's layout
// at the SOUND block's sizes, a row's texts (size, voices, the NC / RES /
// ARR / ? counts, GET / INSTALLED / UPDATE), the download's texts, the
// disclaimer (SPEECH's own line), the VOICE list's GET VOICES... key, the
// INSTRUMENTS tab's GET VOICES... and its learnable action.

#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/get_voices.hpp>
#include <pun/ui/instruments.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/speech_panel.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <vector>

namespace u = pun::ui;
namespace gv = pun::ui::get_voices;

namespace {

bool inside(const u::Rect& r, const u::Rect& area)
{
    return r.x >= area.x && r.y >= area.y && r.right() <= area.right() && r.bottom() <= area.bottom();
}

bool overlap(const u::Rect& a, const u::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("get voices: the layout at the SOUND block's sizes: keys, disclaimer, rows, the line", "[ui][voices]")
{
    for (const auto& area : {u::Rect{8, 8, 944, 356}, u::Rect{8, 8, 944, 276}, u::Rect{8, 8, 1424, 636}}) {
        const auto l = u::layout_get_voices(area);
        for (const auto& r : {l.title, l.cancel, l.up, l.down, l.close, l.disclaimer, l.line}) {
            CHECK(inside(r, area));
        }
        CHECK(l.close.right() == area.right());
        CHECK(l.down.right() < l.close.x);
        CHECK(l.up.right() < l.down.x);
        CHECK(l.cancel.right() < l.up.x);
        CHECK(l.title.right() <= l.cancel.x);
        CHECK(l.close.h >= 44); // big hit targets
        CHECK(l.cancel.w >= 100);
        CHECK(l.disclaimer.y >= l.close.bottom());
        REQUIRE_FALSE(l.rows.empty());
        CHECK(l.rows.front().y >= l.disclaimer.bottom());
        for (std::size_t i = 0; i < l.rows.size(); ++i) {
            CHECK(inside(l.rows[i], area));
            CHECK(l.rows[i].h == gv::row_h);
            CHECK_FALSE(overlap(l.rows[i], l.line));
            if (i > 0) {
                CHECK(l.rows[i].y >= l.rows[i - 1].bottom());
            }
        }
        CHECK(l.rows.front().w > gv::state_w * 2); // the name and detail, then the key
    }
    // 1280 x 720, the bottom row at 220: four rows a page; 1920 x 1080: eight.
    CHECK(u::layout_get_voices({8, 8, 944, 356}).rows.size() == 4);
    CHECK(u::layout_get_voices({8, 8, 1424, 636}).rows.size() == 8);
    CHECK(u::get_voices_pages(0, 4) == 1);
    CHECK(u::get_voices_pages(4, 4) == 1);
    CHECK(u::get_voices_pages(53, 4) == 14);
    CHECK(u::layout_get_voices({}).rows.empty());
}

TEST_CASE("get voices: a row's texts: size, voices, the licence marks' counts, GET / INSTALLED / UPDATE",
          "[ui][voices]")
{
    CHECK(u::download_size_text(0) == "0 BYTES");
    CHECK(u::download_size_text(850000) == "850 KB");
    CHECK(u::download_size_text(64000000) == "64 MB");
    CHECK(u::download_size_text(63600000) == "64 MB");
    CHECK(u::download_size_text(6360000) == "6.4 MB");
    CHECK(u::download_size_text(2100000000) == "2.1 GB");
    CHECK(u::download_size_text(12000000000ull) == "12 GB");

    u::VoicePackRow row;
    row.name = "VOICES ENGLISH";
    row.size = 2100000000;
    row.voices = 12;
    CHECK(u::voice_pack_row_detail(row) == "2.1 GB \xc2\xb7 12 VOICES");
    row.nc = 2;
    row.research = 3;
    row.reserved = 1;
    row.unknown = 4;
    CHECK(u::voice_pack_row_detail(row) ==
          "2.1 GB \xc2\xb7 12 VOICES \xc2\xb7 NC 2 \xc2\xb7 RES 3 \xc2\xb7 ARR 1 \xc2\xb7 ? 4");
    row.voices = 1;
    row.nc = row.research = row.reserved = row.unknown = 0;
    row.size = 120000000;
    CHECK(u::voice_pack_row_detail(row) == "120 MB \xc2\xb7 1 VOICE");

    CHECK(u::voice_pack_state_text(u::VoicePackRowState::get) == "GET");
    CHECK(u::voice_pack_state_text(u::VoicePackRowState::installed) == "INSTALLED");
    CHECK(u::voice_pack_state_text(u::VoicePackRowState::update) == "UPDATE");

    CHECK(u::download_percent_text(0, 0) == "0 %");
    CHECK(u::download_percent_text(420, 1000) == "42 %");
    CHECK(u::download_percent_text(2000, 1000) == "100 %");
    CHECK(u::downloading_text("voices english", 1200000000, 2100000000) ==
          "DOWNLOADING VOICES ENGLISH \xc2\xb7 1.2 GB OF 2.1 GB");
    CHECK(u::download_failed_text("VOICES ENGLISH", "CAN'T REACH THE VOICES", "http 404") ==
          "VOICES ENGLISH NOT DOWNLOADED: CAN'T REACH THE VOICES \xc2\xb7 HTTP 404");
    CHECK(u::download_failed_text("VOICES ENGLISH", "THE DOWNLOAD IS DAMAGED", "") ==
          "VOICES ENGLISH NOT DOWNLOADED: THE DOWNLOAD IS DAMAGED");
    CHECK(u::download_cancelled_text("VOICES ENGLISH") == "VOICES ENGLISH: DOWNLOAD CANCELLED");
    // The disclaimer is SPEECH's line under a NEURAL voice, word for word.
    CHECK(u::get_voices_disclaimer() == u::neural_licence_note);
}

TEST_CASE("get voices: the VOICE list's GET VOICES... key; the INSTRUMENTS tab's, learnable", "[ui][voices]")
{
    const u::Rect area{8, 8, 944, 356};
    const auto plain = u::layout_pick_list(area);
    CHECK(plain.extra.empty());
    const auto with = u::layout_pick_list(area, true);
    REQUIRE_FALSE(with.extra.empty());
    CHECK(with.extra.w == u::pick_list::extra_w);
    CHECK(with.extra.right() < with.close.x);
    CHECK(with.down.right() < with.extra.x);
    CHECK(with.search.right() < with.up.x);
    CHECK(with.search.w >= 200);
    CHECK(with.cells.size() == plain.cells.size());

    // The INSTRUMENTS tab: left of INSTALL PACK..., at 1280 and 1920 wide windows.
    for (const int w : {960, 1440}) {
        const auto l = u::layout_instruments(w, 372, {2, 2}, false, 0);
        REQUIRE_FALSE(l.get_voices.empty());
        CHECK(l.get_voices.w == u::sound_picker::get_voices_w);
        CHECK(l.get_voices.right() < l.install_pack.x);
        CHECK(l.get_voices.y == l.install_pack.y);
        CHECK(l.header.right() < l.get_voices.x);
        CHECK(l.header.w >= 200);
    }
    // Not on the other tabs.
    CHECK(u::layout_pack_tab(960, 372, {2, 2}, 0).get_voices.empty());
    CHECK(u::layout_sound_picker(960, 372, 8).get_voices.empty());

    const u::SoundAction get{u::SoundActionKind::sounds_get_voices, 0};
    CHECK(u::sound_action_name(get) == "sound_sounds_get_voices");
    CHECK(u::parse_sound_action("sound_sounds_get_voices") == std::optional<u::SoundAction>(get));
    const auto words = u::app_action_words("sound_sounds_get_voices");
    CHECK(words.known);
    CHECK(words.text == "SOUND IN SOUNDS GET VOICES");
}

TEST_CASE("get voices: REMOVE on an installed pack's row; SURE? for 3 s; the line's texts", "[ui][voices]")
{
    // Issue #426 (ADR 0451).
    CHECK(u::voice_pack_removable(u::VoicePackRowState::installed));
    CHECK(u::voice_pack_removable(u::VoicePackRowState::update));
    CHECK_FALSE(u::voice_pack_removable(u::VoicePackRowState::get));

    u::VoicePackRow row;
    row.name = "Voices English";
    row.size = 2'200'000'000u;
    row.voices = 34;
    CHECK(u::remove_pack_question(row) == "REMOVE VOICES ENGLISH: 34 VOICES, 2.2 GB?");
    row.voices = 1;
    row.size = 64'000'000u;
    CHECK(u::remove_pack_question(row) == "REMOVE VOICES ENGLISH: 1 VOICE, 64 MB?");
    CHECK(u::pack_removed_text("VOICES ENGLISH") == "VOICES ENGLISH REMOVED");
    CHECK(u::pack_not_removed_text("VOICES ENGLISH", "CAN'T REMOVE THE FOLDER", "voices-english") ==
          "VOICES ENGLISH NOT REMOVED: CAN'T REMOVE THE FOLDER \xc2\xb7 VOICES-ENGLISH");
    CHECK(u::get_voices_remove == "REMOVE");
    CHECK(u::get_voices_sure == "SURE?");

    // The first tap asks, the second within 3 s removes.
    u::RemoveConfirm c;
    CHECK_FALSE(c.asking().has_value());
    CHECK(c.tap(2, 1000.0) == u::RemoveConfirm::Tap::ask);
    CHECK(c.asking() == std::optional<std::size_t>(2));
    CHECK_FALSE(c.tick(3999.0));
    CHECK(c.tap(2, 3999.0) == u::RemoveConfirm::Tap::remove);
    CHECK_FALSE(c.asking().has_value());
    // Later than 3 s: REMOVE again; the next tap asks once more.
    CHECK(c.tap(2, 10000.0) == u::RemoveConfirm::Tap::ask);
    CHECK_FALSE(c.tick(12999.0));
    CHECK(c.tick(13000.0));
    CHECK_FALSE(c.asking().has_value());
    CHECK_FALSE(c.tick(13001.0)); // once
    CHECK(c.tap(2, 14000.0) == u::RemoveConfirm::Tap::ask);
    CHECK(c.tap(2, 17500.0) == u::RemoveConfirm::Tap::ask); // ran out on the way
    // A tap on another pack asks about that one.
    CHECK(c.tap(3, 17600.0) == u::RemoveConfirm::Tap::ask);
    CHECK(c.asking() == std::optional<std::size_t>(3));
    CHECK(c.tap(2, 17700.0) == u::RemoveConfirm::Tap::ask);
    CHECK(c.tap(2, 17800.0) == u::RemoveConfirm::Tap::remove);

    // A row's parts: the name, REMOVE, the key at the right, side by side.
    for (const int w : {640, 960, 1600}) {
        const u::Rect r{8, 100, w, gv::row_h};
        const auto p = u::layout_get_voices_row(r);
        CHECK(p.key.right() == r.right());
        CHECK(p.key.w == gv::state_w);
        CHECK(p.remove.w == gv::remove_w);
        CHECK(p.remove.right() + gv::gap == p.key.x);
        CHECK(p.info.x == r.x);
        CHECK(p.info.right() + gv::gap == p.remove.x);
        CHECK_FALSE(overlap(p.info, p.remove));
        CHECK_FALSE(overlap(p.remove, p.key));
        CHECK(inside(p.info, r));
    }
}
