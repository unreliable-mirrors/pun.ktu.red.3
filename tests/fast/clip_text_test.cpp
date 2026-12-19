// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A clip's TEXT (issue #354, ADR 0374), the plain part: whose words, the
// syllables on the notes through edits, chords and wrapping, the line about
// their count, Japanese cut by kana (and against the speech library), the
// CLIP BAR's layout, and the text staying with its clip.

#include "SpeechKit.h"

#include "support/test_speech.hpp"

#include <pun/engine/clip_edit.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/clip_text.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace pun::ui;
using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::SoundSlot;
using pun::engine::SpeechWords;
using Strings = std::vector<std::string>;

namespace {

pun::engine::SamplerZone speech_zone(std::string text, SpeechWords words = SpeechWords::syllables)
{
    auto z = with_speech({}, SoundSlot::a);
    z.speech = pun::engine::SpeechSound::make(pun::test::speech_settings(std::move(text), words));
    return z;
}

ClipNote at(std::uint8_t pitch, std::uint32_t step, std::uint32_t steps = 1)
{
    return {pitch, step * 240, steps * 240, 100, false};
}

// "0.2." : the syllables of a row's cells, "." none.
std::string row(const ClipContents& c, std::uint8_t pitch, std::size_t syllables, std::uint32_t first = 0,
                std::size_t cells = 8)
{
    std::string out;
    for (const int i : row_syllables(c, pitch, first, cells, syllables)) {
        out += i < 0 ? "." : std::to_string(i);
    }
    return out;
}

} // namespace

TEST_CASE("clip text: a clip's own words, else the sound's; the sound that sings syllables shows", "[speech][clip_bar]")
{
    auto z = speech_zone("the sound");
    CHECK(clip_words({}, "mine").sound == nullptr);
    CHECK(clip_words(z, "mine").text == "mine");
    CHECK(clip_words(z, "mine").own);
    for (const char* empty : {"", "  "}) {
        CHECK(clip_words(z, empty).text == "the sound");
        CHECK_FALSE(clip_words(z, empty).own);
    }
    // A says phrases, B sings: B's.
    z = with_speech(speech_zone("a", SpeechWords::phrase), SoundSlot::b);
    z.b.speech = speech_zone("b").speech;
    CHECK(clip_words(z, "").text == "b");
    z.b.speech = speech_zone("b", SpeechWords::phrase).speech;
    CHECK(clip_words(z, "").text == "a");
    z.speech = speech_zone("a", SpeechWords::phrase_loop).speech; // issue #409: PHRASE LOOP says phrases too
    z.b.speech = speech_zone("b").speech;
    CHECK(clip_words(z, "").text == "b");
    // Only B is SPEECH.
    z.speech = nullptr;
    CHECK(clip_words(z, "").text == "b");
}

TEST_CASE("clip text: each note's syllable follows the notes: moved, added, deleted, chords, wrapping, pages",
          "[speech][clip_bar]")
{
    using pun::engine::apply_edit;
    using pun::engine::ClipEdit;
    ClipContents c;
    c.beats = 4;
    c.notes = {at(60, 0), at(64, 2, 2), at(60, 6)};
    c = pun::engine::normalize(c);
    CHECK(row(c, 60, 9) == "0.....2.");
    CHECK(row(c, 64, 9) == "..1....."); // not on the tie
    CHECK(row(c, 61, 9) == "........");
    CHECK(row(c, 60, 0) == "........"); // nothing rendered
    // One added between: the later ones move on.
    c = apply_edit(c, ClipEdit::toggle(60, 1));
    CHECK(row(c, 60, 9) == "01....3.");
    CHECK(row(c, 64, 9) == "..2.....");
    // Deleted: back.
    c = apply_edit(c, ClipEdit::toggle(60, 0));
    CHECK(row(c, 60, 9) == ".0....2.");
    // A chord shares one, a little late too.
    c = apply_edit(c, ClipEdit::toggle(64, 6));
    c.notes.push_back({67, 6 * 240 + 30, 240, 100, false});
    c = pun::engine::normalize(c);
    CHECK(row(c, 60, 9) == ".0....2.");
    CHECK(row(c, 64, 9) == "..1...2.");
    CHECK(row(c, 67, 9) == "......2.");
    CHECK(sung_places(c.notes).count == 3);
    CHECK(sung_places(c.notes).chords);
    // Moved by a step, and round.
    c = apply_edit(c, ClipEdit::shift_by(1));
    CHECK(row(c, 60, 9) == "..0....2");
    // Past the last syllable: from the first again.
    CHECK(row(c, 60, 2) == "..0....0");
    CHECK(row(c, 60, 1) == "..0....0");
    // A view that starts inside a note says what it sings.
    CHECK(row(c, 64, 9) == "...1...2"); // steps 3-4
    CHECK(row(c, 64, 9, 4) == "1..2....");
    CHECK(row(c, 64, 9, 5) == "..2.....");
    CHECK(sung_places({}).count == 0);
}

TEST_CASE("clip text: the line says how many there are and where they don't fit", "[speech][clip_bar]")
{
    using Kind = SpeechLine::Kind;
    auto s = pun::test::speech_settings("");
    SpeechLineInput in;
    in.settings = &s;
    in.text = "words";
    const auto line = [&](std::size_t syllables, std::size_t notes, bool chords = false, bool locked = false) {
        in.syllables = syllables;
        return clip_text_line(in, {notes, chords}, locked);
    };
    CHECK(line(18, 16) == ClipTextLine{{"18 SYLLABLES, 16 NOTES: THE LAST 2 AREN'T SUNG", Kind::hint}, "LAST 2 AREN'T SUNG"});
    CHECK(line(2, 1) == ClipTextLine{{"2 SYLLABLES, 1 NOTE: THE LAST ONE ISN'T SUNG", Kind::hint}, "LAST ONE ISN'T SUNG"});
    CHECK(line(5, 16) == ClipTextLine{{"5 SYLLABLES, 16 NOTES: THEY START AGAIN AT NOTE 6", Kind::hint}, "AGAIN FROM NOTE 6"});
    CHECK(line(16, 16) == ClipTextLine{{"16 SYLLABLES, 16 NOTES: ONE EACH", Kind::info}, "ONE EACH"});
    CHECK(line(9, 8, true).line.text == "9 SYLLABLES, 8 NOTES AND CHORDS: THE LAST ONE ISN'T SUNG");
    CHECK(line(9, 0) == ClipTextLine{{"9 SYLLABLES, NO NOTES YET", Kind::info}, "NO NOTES YET"});
    CHECK(line(9, 8, false, true).line.text == "REC PASS INTO THIS CLIP: ITS TEXT WAITS");
    // PHRASE: no counting.
    s.words = SpeechWords::phrase;
    CHECK(line(9, 8) == ClipTextLine{{"PHRASE: EACH NOTE SAYS ALL THE WORDS", Kind::info}, "ALL ON EACH NOTE"});
    s.words = SpeechWords::phrase_loop; // issue #409
    CHECK(line(9, 8) == ClipTextLine{{"PHRASE LOOP: EACH NOTE SAYS ALL THE WORDS, OVER AND OVER", Kind::info}, "ALL ON EACH NOTE"});
    s.words = SpeechWords::syllables;
    // Made, failed, nothing: as a sound's panel says it.
    in.wait = SpeechWait::making;
    CHECK(line(0, 8).line.kind == Kind::busy);
    in.wait = SpeechWait::cannot;
    CHECK(line(0, 8).line.kind == Kind::error);
    in.wait = SpeechWait::none;
    in.text = " ";
    CHECK(line(0, 8).line.text == "TYPE THE WORDS TO SING");
}

TEST_CASE("clip text: Japanese is cut by kana, to the count the voice says", "[speech]")
{
    CHECK(split_kana("きょう", 2) == Strings{"きょ", "う"});
    CHECK(split_kana("きっと", 2) == Strings{"きっ", "と"});
    CHECK(split_kana("コーヒー", 2) == Strings{"コー", "ヒー"});
    CHECK(split_kana("らーめん", 2) == Strings{"らー", "めん"});
    CHECK(split_kana("そんな", 2) == Strings{"そん", "な"});
    CHECK(split_kana("ほんや", 3) == Strings{"ほ", "ん", "や"});
    CHECK(split_kana("ティーファ", 2) == Strings{"ティー", "ファ"});
    CHECK(split_kana("さん", 1) == Strings{"さん"});
    CHECK(split_kana("っと", 1) == Strings{"っと"});
    // Another count than the rules give: never more or fewer parts.
    CHECK(split_kana("りょ", 2) == Strings{"り", "ょ"});
    CHECK(split_kana("りょこう", 4) == Strings{"り", "ょ", "こ", "う"});
    CHECK(split_kana("ほんや", 2) == Strings{"ほん", "や"});
    CHECK(split_kana("さくら", 2) == Strings{"さ", "くら"});
    CHECK(split_kana("か", 3) == Strings{"か", "", ""});
    // Not all kana: left as it is.
    for (const char* other : {"", "abc", "世界", "かa", "か世"}) {
        CHECK(split_kana(other, 2).empty());
    }

    std::vector<pun::engine::SpeechSyllable> s(5);
    const Strings given{"き", "ょう", "の", "", "世界"};
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i].text = given[i];
        s[i].word = i < 2 ? 0 : i < 4 ? 1 : 2;
    }
    CHECK(syllable_labels(s, "ja") == Strings{"きょ", "う", "の", "-", "世界"});
    CHECK(syllable_labels(s, "en-us") == Strings{"き", "ょう", "の", "-", "世界"});
    CHECK(syllable_labels({}, "ja").empty());
    // A word that isn't sung stays beside its neighbour.
    s.resize(2);
    s[0].text = "世 き";
    s[1].text = "ょう 界";
    s[1].word = 0;
    CHECK(syllable_labels(s, "ja") == Strings{"世 きょ", "う 界"});
}

TEST_CASE("clip text: the kana of real speech, with as many syllables as before", "[speech]")
{
    const auto kit = pun::app::speech_kit();
    if (kit.render == nullptr) {
        SKIP("built without speech_render");
    }
    struct Case {
        const char* text;
        Strings cut;
    };
    for (const Case& c : {Case{"きょうの よるわ", {"きょ", "う", "の", "よ", "る", "わ"}},
                          Case{"きっと まって", {"きっ", "と", "まっ", "て"}},
                          Case{"コーヒー がっこー", {"コー", "ヒー", "がっ", "こー"}},
                          Case{"にゃんこ せんせい", {"にゃん", "こ", "せ", "ん", "せ", "い"}},
                          Case{"ちゅ しゃ じゃ ほんや", {"ちゅ", "しゃ", "じゃ", "ほ", "ん", "や"}},
                          Case{"こんにちわ ありがとう", {"こん", "に", "ち", "わ", "あ", "り", "が", "と", "う"}}}) {
        CAPTURE(c.text);
        const auto r = kit.render({pun::engine::SpeechSettings::default_voice, "ja", 150, c.text});
        REQUIRE(r.speech != nullptr);
        CHECK(syllable_labels(r.speech->syllables(), "ja") == c.cut);
    }
}

TEST_CASE("clip text: its tile and field have room at 1280 and 1920, at 220 and 400; the tools stay", "[ui][clip_bar]")
{
    for (const int width : {1280 - 184, 1366 - 184, 1920 - 184, 2560 - 184}) {
        for (const auto height : {BottomHeight::normal, BottomHeight::grown}) {
            CAPTURE(width, static_cast<int>(height));
            const auto plain = layout_clip_bar(width, height);
            CHECK(plain.text.empty());
            CHECK(plain.text_field.empty());
            const auto l = layout_clip_bar(width, height, 16, true, true);
            CHECK(l.text.w >= min_target_px);
            CHECK(l.text.h >= min_target_px);
            CHECK(l.info.y >= l.name.bottom());
            CHECK(l.info.h >= 14);
            CHECK(l.text.y >= l.info.bottom());
            CHECK(l.text.bottom() <= l.share.y);
            CHECK(l.text_line.empty() == (height == BottomHeight::normal));
            if (!l.text_line.empty()) {
                CHECK(l.text_line.y >= l.info.bottom());
                CHECK(l.text_line.bottom() <= l.text.y);
            }
            // The field over the tools, above the ruler and the notes.
            CHECK(l.text_field.x == l.grid.x);
            CHECK(l.text_field.w >= 400);
            CHECK(l.text_field.h >= min_target_px);
            CHECK(l.text_field.right() <= l.text_field_line.x);
            CHECK(l.text_field_line.right() <= l.text_done.x);
            CHECK(l.text_done.right() == l.grid.right());
            CHECK(l.text_done.w >= min_target_px);
            CHECK(l.text_done.bottom() <= l.ruler.y);
            // Nothing else moved.
            const auto same = [](const Rect& a, const Rect& b) {
                return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
            };
            for (const auto& [a, b] : {std::pair{l.name, plain.name}, std::pair{l.share, plain.share},
                                       std::pair{l.hum, plain.hum}, std::pair{l.recent, plain.recent},
                                       std::pair{l.rec, plain.rec}, std::pair{l.lane, plain.lane},
                                       std::pair{l.cell(2, 15), plain.cell(2, 15)}, std::pair{l.header[14], plain.header[14]}}) {
                CHECK(same(a, b));
            }
        }
        CHECK(layout_clip_bar(width, BottomHeight::folded, 16, true, true).text.empty());
    }
}

TEST_CASE("clip text: the text stays with its clip: edits, copies, LINKED, undo; a clip shown only is rendered",
          "[speech][clip_bar]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.publish_zone(0, speech_zone("sound")));
    double now = 0.0;
    const auto frame = [&] {
        float l[512];
        float r[512];
        float* out[] = {l, r};
        engine.render(nullptr, 0, out, 2, 512);
        (void)model.update(now += 20.0);
    };
    ClipContents c;
    c.beats = 4;
    c.notes = {at(60, 0), at(60, 4)};
    const auto id = model.add_clip(c);
    frame();
    const auto text_of = [&](pun::engine::ClipId clip) { return model.clip(clip)->contents().text; };

    const auto steps = model.history().size();
    auto r = model.set_clip_text(0, id, "one two");
    REQUIRE(r);
    CHECK(model.clip_bar().shown->contents().text == "one two");
    r = model.set_clip_text(0, id, "one two three", true);
    REQUIRE(r);
    CHECK(model.history().size() == steps + 1); // a visit's, one step of the set's (issue #459)
    CHECK(model.history().undo_label() == "TEXT " + model.clip(id)->name());
    (void)model.edit_clip(pun::engine::ClipEdit::toggle(64, 8));
    (void)model.edit_clip(pun::engine::ClipEdit::times_two());
    CHECK(text_of(id) == "one two three");

    // Used by two tracks, LINKED: both; else the edit's track gets a copy.
    REQUIRE(model.launch_clip_on(1, id));
    frame();
    REQUIRE(model.set_clip_linked(true));
    r = model.set_clip_text(0, id, "linked");
    CHECK_FALSE(r.copied);
    CHECK(text_of(id) == "linked");
    REQUIRE(model.set_clip_linked(false));
    (void)model.edit_clip(pun::engine::ClipEdit::toggle(67, 2)); // a copy of the notes has the words
    const auto copy = model.clip_bar().clip;
    REQUIRE(copy != id);
    CHECK(text_of(copy) == "linked");
    r = model.set_clip_text(0, copy, "mine");
    CHECK_FALSE(r.copied);
    CHECK(text_of(id) == "linked");
    CHECK(text_of(copy) == "mine");
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(text_of(copy) == "linked");

    // From the other track, not selected: it gets a copy, the bar stays.
    REQUIRE(model.launch_clip_on(2, id));
    frame();
    r = model.set_clip_text(1, id, "theirs");
    CHECK(r.copied);
    CHECK(text_of(r.clip) == "theirs");
    CHECK(text_of(id) == "linked");
    CHECK(model.clip_bar().clip == copy);
    CHECK_FALSE(model.set_clip_text(0, 9999, "x"));

    // The clip shown is asked for though it plays nowhere.
    const auto asks = [&](const std::string& text) {
        const auto missing = model.missing_speech();
        return std::count_if(missing.begin(), missing.end(), [&](const auto& q) { return q.text == text; });
    };
    (void)model.set_clip_text(0, copy, "stopped");
    CHECK(asks("stopped") == 1);
    REQUIRE(model.stop_clip());
    for (int i = 0; i < 20; ++i) {
        frame();
    }
    CHECK(engine.current_track_clip(0).current() == pun::engine::no_clip);
    CHECK(model.clip_bar().clip == copy);
    CHECK(asks("stopped") == 1);
    model.add_speech(pun::engine::speech_request(model.shape().zone.speech->settings(), "stopped"), pun::test::tone_speech(2));
    frame();
    CHECK(asks("stopped") == 0);
}

TEST_CASE("clip text: a quotation is one syllable: one box, its label shortened, counted once", "[speech]")
{
    // Labels: a long one shortened to its start and "…", a CJK character two wide.
    std::vector<pun::engine::SpeechSyllable> s(4);
    const Strings given{"car", "me to the silver water", "now", "\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB\xE3\x81\xBB\xE3\x81\x97"
                                                                   "\xE3\x81\x8C\xE3\x81\x8B"}; // そらにほしがか
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i].text = given[i];
        s[i].word = static_cast<std::uint32_t>(i);
    }
    CHECK(syllable_labels(s, "en-us") ==
          Strings{"car", "me to the s\xE2\x80\xA6", "now", "\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB\xE3\x81\xBB\xE3\x81\x97\xE2\x80\xA6"});
    s[1].text = "twelve chars";
    CHECK(syllable_labels(s, "en-us")[1] == "twelve chars"); // fits
    s[1].text = "thirteen char";
    CHECK(syllable_labels(s, "en-us")[1] == "thirteen ch\xE2\x80\xA6");

    const auto kit = pun::app::speech_kit();
    if (kit.render == nullptr) {
        SKIP("built without speech_render");
    }
    const auto plain = kit.render({pun::engine::SpeechSettings::default_voice, "en-us", 175, "carry me home now"});
    const auto r = kit.render({pun::engine::SpeechSettings::default_voice, "en-us", 175, R"(carry "me home" now)"});
    REQUIRE(plain.speech != nullptr);
    REQUIRE(r.speech != nullptr);
    CHECK(syllable_labels(r.speech->syllables(), "en-us") == Strings{"car", "ry", "me home", "now"});
    CHECK(r.speech->syllables().size() + 1 == plain.speech->syllables().size());
    // The line counts it once: 4 syllables on 4 notes, one each.
    auto settings = pun::test::speech_settings("");
    SpeechLineInput in;
    in.settings = &settings;
    in.text = R"(carry "me home" now)";
    in.syllables = r.speech->syllables().size();
    CHECK(clip_text_line(in, {4, false}, false).line.text == "4 SYLLABLES, 4 NOTES: ONE EACH");

    // Japanese: 「そらに」 ほしが, the quotation one box.
    const auto ja = kit.render({pun::engine::SpeechSettings::default_voice, "ja", 150,
                                "\xE3\x80\x8C\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB\xE3\x80\x8D \xE3\x81\xBB\xE3\x81\x97\xE3\x81\x8C"});
    REQUIRE(ja.speech != nullptr);
    CHECK(syllable_labels(ja.speech->syllables(), "ja") ==
          Strings{"\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB", "\xE3\x81\xBB", "\xE3\x81\x97", "\xE3\x81\x8C"});
}
