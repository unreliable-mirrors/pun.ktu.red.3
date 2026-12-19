// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A clip's TEXT on the CLIP BAR through a window (issue #354, ADR 0374): the
// tile comes and goes with SPEECH, the field takes the keys (no note, no
// shortcut), a visit is one undo step, the sound's own words when empty, the
// syllables on the notes, the sounding one lit, PHRASE, shared clips, another
// track, REC, learn and every height.

#include "ClipBar.h"

#include "support/headless_window.hpp"
#include "support/pump_messages.hpp"
#include "support/test_speech.hpp"
#include "support/ui_clock.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <set>
#include <string>
#include <vector>

using pun::app::ClipBarComponent;
using pun::app::ClipPart;
using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::SoundSlot;
using pun::engine::SpeechWords;
using pun::ui::BottomHeight;

namespace {

struct Host final : public juce::Component {
    Host() { setWantsKeyboardFocus(true); }
    bool keyPressed(const juce::KeyPress&) override
    {
        ++keys;
        return false;
    }
    int keys = 0;
};

ClipNote at(std::uint8_t pitch, std::uint32_t step, std::uint32_t steps = 1)
{
    return {pitch, step * 240, steps * 240, 100, false};
}

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    pun::ui::ViewModel model{engine, [this](const pun::engine::Command& c) { return engine.push_command(c); }};
    pun::ui::SpeechWork work{[](const pun::engine::SpeechRequest& q) { // a syllable a letter
        if (q.text.find("bad") != std::string::npos) {
            return pun::ui::SpeechWork::Result{nullptr, "eSpeak NG: 1"};
        }
        return pun::ui::SpeechWork::Result{pun::test::tone_speech(static_cast<int>(q.text.size())), ""};
    }};
    pun::ui::LearnSession learn;
    pun::test::HeadlessWindow window;
    Host host;
    ClipBarComponent bar{model};
    juce::ComponentPeer* peer = nullptr;
    juce::int64 time = juce::Time::currentTimeMillis();
    int unfolds = 0;

    std::vector<pun::engine::Command> played;
    std::set<int> down;
    pun::platform::InputManager manager{[this](const pun::engine::Command& c) {
        played.push_back(c);
        return true;
    }};

    Rig()
    {
        engine.prepare(48000.0, 512);
        window.setSize(1096, 400);
        host.setBounds(0, 0, 1096, 400);
        window.addAndMakeVisible(host);
        host.addAndMakeVisible(bar);
        window.show();
        peer = window.getPeer();
        REQUIRE(peer != nullptr);
        pun::platform::ComputerKeyboardSource::Hooks hooks;
        hooks.is_key_down = [this](int code) { return down.count(code) > 0; };
        hooks.app_in_foreground = [] { return true; };
        manager.register_factory(
            "keyboard", [this, hooks] { return std::make_unique<pun::platform::ComputerKeyboardSource>(&window, hooks); });
        REQUIRE(manager.add_source("keyboard") != nullptr);
        bar.return_focus = [this] { host.grabKeyboardFocus(); };
        bar.set_speech(&work);
        bar.set_learn(&learn);
        bar.on_unfold = [this] {
            ++unfolds;
            height(BottomHeight::normal);
        };
        height(BottomHeight::normal);
        host.grabKeyboardFocus();
        frame();
    }

    void height(BottomHeight h, int width = 1096)
    {
        window.setSize(width, 400);
        host.setBounds(0, 0, width, 400);
        bar.setBounds(0, 0, width, static_cast<int>(h));
        bar.set_height(h);
    }
    void speech(std::size_t track, std::string text, SpeechWords words = SpeechWords::syllables)
    {
        auto z = pun::ui::with_speech(engine.track_zone(track).value_or(pun::engine::SamplerZone{}), SoundSlot::a);
        z.speech = pun::engine::SpeechSound::make(pun::test::speech_settings(std::move(text), words));
        REQUIRE(model.publish_zone(track, z));
        frame();
    }
    pun::engine::ClipId clip(std::vector<ClipNote> notes)
    {
        ClipContents c;
        c.beats = 4;
        c.notes = std::move(notes);
        const auto id = model.add_clip(c);
        REQUIRE(id != pun::engine::no_clip);
        frame();
        return id;
    }
    std::string text() { return model.clip_bar().shown->contents().text; }
    pun::app::TextField& field() { return bar.text_strip().field(); }
    const ClipBarComponent::TextView& view() { return bar.text_view(); }
    // The syllables of a row's first cells, "." none.
    std::string sung(std::size_t row, std::size_t cells = 8)
    {
        std::string out;
        for (std::size_t i = 0; i < cells; ++i) {
            const auto s = bar.cell_syllable(row, i).text;
            out += s.isEmpty() ? "." : s.substring(1).toStdString(); // "s3": 3
        }
        return out;
    }

    void frame()
    {
        pun::test::advance_ui_clock(20.0);
        const double now = pun::test::ui_clock_ms();
        float l[512];
        float r[512];
        float* out[] = {l, r};
        engine.render(nullptr, 0, out, 2, 512);
        const auto dirty = model.update(now);
        work.update(
            now, [this] { return model.missing_speech(); },
            [this](const auto& q, const auto& s) { model.add_speech(q, s); });
        bar.tick(dirty, now);
    }
    void wait(double ms)
    {
        for (double t = 0.0; t < ms; t += 20.0) {
            frame();
        }
    }
    bool until(const std::function<bool()>& done)
    {
        return pun::test::pump_messages_until(
            [&] {
                frame();
                return done();
            },
            std::chrono::seconds(5));
    }
    bool made() // the words shown are the clip's
    {
        return until([&] { return view().speech != nullptr && !view().old; });
    }
    void press(juce::Point<int> p)
    {
        time += 1000;
        for (const bool is_down : {true, false}) {
            time += 30;
            peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                                   is_down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                                   juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        }
        frame();
        frame();
    }
    void click(juce::Component& c)
    {
        REQUIRE(c.isShowing());
        press(window.getLocalPoint(&c, c.getLocalBounds().getCentre()));
    }
    void click_cell(std::size_t row, std::size_t cell)
    {
        const auto r = bar.bar_layout().cell(row, cell);
        press(window.getLocalPoint(&bar, juce::Point<int>(r.x + r.w / 2, r.y + r.h / 2)));
    }
    void key(const juce::KeyPress& k)
    {
        down.insert(k.getKeyCode());
        peer->handleKeyPress(k);
        down.erase(k.getKeyCode());
    }
    void type(const juce::String& s)
    {
        for (auto p = s.getCharPointer(); !p.isEmpty();) {
            const auto c = p.getAndAdvance();
            key(juce::KeyPress(juce::CharacterFunctions::toUpperCase(c), {}, c));
        }
        (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    }
    ClipPart& tile() { return *bar.part(ClipPart::Kind::text); }
};

} // namespace

TEST_CASE("clip text ui: TEXT comes and goes with a SPEECH sound, at the heights with notes; all in reach",
          "[ui][clip_bar][speech]")
{
    Rig rig;
    rig.clip({at(60, 0)});
    CHECK_FALSE(rig.tile().isVisible());
    REQUIRE(rig.model.publish_zone(0, pun::ui::with_osc({}, SoundSlot::a)));
    rig.frame();
    CHECK_FALSE(rig.tile().isVisible());
    rig.bar.perform(pun::ui::ClipBarAction::text, true); // nothing to open
    CHECK_FALSE(rig.bar.text_open());

    rig.speech(0, "sound");
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            rig.height(h, width);
            rig.frame();
            CAPTURE(width, static_cast<int>(h));
            CHECK(rig.tile().isShowing());
            CHECK(rig.bar.part(ClipPart::Kind::text_line)->isVisible() == (h == BottomHeight::grown));
            for (const auto kind : {ClipPart::Kind::share, ClipPart::Kind::hum, ClipPart::Kind::keep, ClipPart::Kind::recent,
                                    ClipPart::Kind::undo_line}) {
                CHECK(rig.bar.part(kind)->isShowing());
                CHECK_FALSE(rig.bar.part(kind)->getBounds().intersects(rig.tile().getBounds()));
            }
            rig.click(rig.tile());
            REQUIRE(rig.bar.text_open());
            CHECK(rig.field().isShowing());
            CHECK_FALSE(rig.bar.text_strip().getBounds().intersects(rig.bar.part(ClipPart::Kind::grid)->getBounds()));
            rig.click(rig.bar.text_strip().done());
            CHECK_FALSE(rig.bar.text_open());
            CHECK(rig.host.hasKeyboardFocus(false));
        }
    }
    // 64: no notes, no tile; a learned press unfolds and opens it.
    rig.height(BottomHeight::folded);
    rig.frame();
    CHECK_FALSE(rig.tile().isVisible());
    rig.bar.perform(*pun::ui::parse_clip_bar_action("clip_text"), true);
    rig.frame();
    rig.frame();
    CHECK(rig.unfolds == 1);
    CHECK(rig.bar.text_open());
    CHECK(rig.field().hasKeyboardFocus(true));
    rig.bar.perform(pun::ui::ClipBarAction::text, true); // and again: shut
    CHECK_FALSE(rig.bar.text_open());

    // B alone counts; without SPEECH it goes, and the field with it.
    rig.click(rig.tile());
    REQUIRE(rig.bar.text_open());
    REQUIRE(rig.model.publish_zone(0, pun::ui::with_osc({}, SoundSlot::a)));
    rig.frame();
    rig.frame();
    CHECK_FALSE(rig.tile().isVisible());
    CHECK_FALSE(rig.bar.text_open());
    CHECK(rig.host.hasKeyboardFocus(false));
}

TEST_CASE("clip text ui: typed: no note, no shortcut; published after a pause; a visit is one undo step",
          "[ui][clip_bar][speech]")
{
    Rig rig;
    rig.speech(0, "wxyz");
    rig.clip({at(60, 0), at(60, 2), at(64, 4, 2), at(60, 7)});
    REQUIRE(rig.made());
    // No words of its own: the sound's, dim, on the notes too.
    CHECK_FALSE(rig.view().own);
    CHECK(rig.view().words == "wxyz");
    CHECK(rig.sung(0) == "....22.."); // E3, along its tie
    CHECK(rig.sung(1) == "0.1....3"); // C3

    rig.click(rig.tile());
    REQUIRE(rig.field().hasKeyboardFocus(true));
    CHECK(rig.field().isEmpty());
    CHECK(rig.field().getTextToShowWhenEmpty() == "wxyz");
    const auto steps = rig.model.history().size();
    rig.type("ad ");
    for (const auto& k : {juce::KeyPress(juce::KeyPress::F2Key), juce::KeyPress('s', juce::ModifierKeys::ctrlModifier, 0),
                          juce::KeyPress('y', juce::ModifierKeys::ctrlModifier, 0), juce::KeyPress(juce::KeyPress::spaceKey)}) {
        rig.key(k);
    }
    CHECK(rig.played.empty());
    CHECK(rig.host.keys == 0);
    rig.field().setText("ad");
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    rig.wait(300.0);
    CHECK(rig.text().empty()); // nothing while typing goes on
    CHECK(rig.view().old);
    rig.wait(500.0);
    CHECK(rig.text() == "ad");
    REQUIRE(rig.made());
    CHECK(rig.view().own);
    CHECK(rig.sung(1) == "0.1....1");
    CHECK(rig.sung(0) == "....00..");
    CHECK(rig.view().line.line.text == "2 SYLLABLES, 4 NOTES: THEY START AGAIN AT NOTE 3");
    // More in the same visit, then Enter: at once.
    rig.field().moveCaretToEnd();
    rig.type("gjk");
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    CHECK(rig.text() == "adgjk");
    CHECK_FALSE(rig.bar.text_open());
    CHECK(rig.host.hasKeyboardFocus(false));
    CHECK(rig.model.history().size() == steps + 1);
    REQUIRE(rig.made());
    CHECK(rig.view().line.line.text == "5 SYLLABLES, 4 NOTES: THE LAST ONE ISN'T SUNG");
    rig.key(juce::KeyPress('A', {}, 'a')); // the keys play again
    CHECK_FALSE(rig.played.empty());

    REQUIRE(rig.model.history().undo() == pun::ui::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.text().empty());
    CHECK_FALSE(rig.view().own);
    REQUIRE(rig.model.history().redo() == pun::ui::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.text() == "adgjk");

    // Notes edited with the field open: a step of their own, the words after
    // them another; UNDO while typing takes the last of them back.
    rig.click(rig.tile());
    const auto before = rig.model.history().size();
    rig.field().moveCaretToEnd();
    rig.type("l");
    rig.wait(800.0);
    rig.click_cell(1, 4);
    CHECK(rig.bar.text_open());
    CHECK(rig.model.clip_bar().shown->notes().size() == 5);
    rig.type("m");
    CHECK(rig.field().getText() == "adgjklm");
    rig.bar.flush_text(); // the frame's Ctrl+Z (issue #459)
    REQUIRE(rig.model.history().undo() == pun::ui::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.text() == "adgjkl");
    CHECK(rig.field().getText() == "adgjkl");
    CHECK(rig.model.clip_bar().shown->notes().size() == 5);
    CHECK(rig.model.history().size() == before + 2);
    rig.key(juce::KeyPress(juce::KeyPress::escapeKey));
    CHECK_FALSE(rig.bar.text_open());
    CHECK(rig.text() == "adgjkl");

    // Emptied: the sound's own again.
    rig.click(rig.tile());
    rig.field().setText("");
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    rig.frame();
    CHECK(rig.text().empty());
    CHECK(rig.view().words == "wxyz");
}

TEST_CASE("clip text ui: the syllables follow the notes, chords share, the sounding one is lit; PHRASE has none",
          "[ui][clip_bar][speech]")
{
    Rig rig;
    rig.speech(0, "abcdefgh");
    const auto id = rig.clip({at(64, 0), at(60, 0), at(60, 4)});
    REQUIRE(rig.made());
    CHECK(rig.sung(0) == "0.......");
    CHECK(rig.sung(1) == "0...1...");
    rig.click_cell(1, 2); // one added
    CHECK(rig.sung(1) == "0.1.2...");
    rig.click_cell(1, 0); // deleted: E3 still sings the first
    CHECK(rig.sung(1) == "..1.2...");
    rig.bar.perform(pun::ui::ClipBarAction::shift_right, true);
    CHECK(rig.sung(0) == ".0......");
    CHECK(rig.sung(1) == "...1.2..");
    CHECK(rig.view().line.line.text == "8 SYLLABLES, 3 NOTES: THE LAST 5 AREN'T SUNG");

    // Each repaints on its own: the cell's look has the syllable. Playing,
    // the note's whole cell is lit.
    REQUIRE(rig.model.launch_clip_on(0, id));
    REQUIRE(rig.model.play());
    REQUIRE(rig.until([&] {
        const auto& t = rig.model.state().tracks[0];
        return t.clip_playing && t.clip_pitch_on(60);
    }));
    CHECK(rig.model.clip_bar().clip == id);

    rig.speech(0, "abcdefgh", SpeechWords::phrase);
    (void)rig.until([&] { return rig.view().line.brief == "ALL ON EACH NOTE"; });
    CHECK(rig.view().line.line.text == "PHRASE: EACH NOTE SAYS ALL THE WORDS");
    CHECK(rig.sung(0) == "........");
    CHECK(rig.sung(1) == "........");
    CHECK(rig.tile().isShowing()); // the words are still the clip's
}

TEST_CASE("clip text ui: words go to the clip they were typed for: another track, another clip, a copy, REC, another set",
          "[ui][clip_bar][speech]")
{
    Rig rig;
    rig.speech(0, "one");
    rig.speech(1, "two");
    const auto a = rig.clip({at(60, 0)});
    rig.model.select_track(1);
    rig.frame();
    const auto b = rig.clip({at(62, 0)});
    const auto text_of = [&](pun::engine::ClipId id) { return rig.model.clip(id)->contents().text; };

    rig.click(rig.tile());
    rig.type("bbb");
    rig.model.select_track(0);
    rig.frame();
    rig.frame();
    CHECK_FALSE(rig.bar.text_open());
    CHECK(rig.host.hasKeyboardFocus(false));
    CHECK(text_of(b) == "bbb");
    CHECK(text_of(a).empty());
    CHECK(rig.model.clip_bar().clip == a);

    // Another clip on the track.
    rig.click(rig.tile());
    rig.type("aaa");
    const auto c = rig.clip({at(65, 0)});
    rig.frame();
    CHECK_FALSE(rig.bar.text_open());
    CHECK(text_of(a) == "aaa");
    CHECK(text_of(c).empty());

    // A clip shared, not LINKED: this track's copy, and the visit goes on in it.
    REQUIRE(rig.model.launch_clip_on(1, c));
    rig.click(rig.tile());
    rig.type("x");
    rig.wait(800.0);
    const auto copy = rig.model.clip_bar().clip;
    CHECK(copy != c);
    CHECK(rig.bar.text_open());
    rig.type("y");
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    CHECK(rig.model.clip_bar().clip == copy);
    CHECK(text_of(copy) == "xy");
    CHECK(text_of(c).empty());
    REQUIRE(rig.model.history().undo() == pun::ui::SetHistory::Outcome::done); // one step: back to the original
    rig.frame();
    CHECK(rig.model.clip_bar().clip == c);

    // LINKED: every use.
    REQUIRE(rig.model.set_clip_linked(true));
    rig.click(rig.tile());
    rig.type("z");
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    CHECK(rig.model.clip_bar().clip == c);
    CHECK(text_of(c) == "z");

    // A REC pass holds the clip: the words wait for its end.
    REQUIRE(rig.model.press_rec({}));
    rig.frame();
    rig.frame();
    REQUIRE(rig.model.clip_bar().locked);
    const auto recorded = rig.model.clip_bar().clip;
    rig.click(rig.tile());
    rig.field().moveCaretToEnd();
    rig.type("q");
    rig.wait(800.0);
    CHECK(text_of(recorded) == "z");
    CHECK(rig.view().line.line.text == "REC PASS INTO THIS CLIP: ITS TEXT WAITS");
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    REQUIRE(rig.model.press_rec({})); // disarmed
    REQUIRE(rig.until([&] { return !rig.model.clip_bar().locked; }));
    rig.wait(800.0);
    CHECK(text_of(recorded) == "zq");

    // Another set: what is typed goes nowhere.
    rig.click(rig.tile());
    rig.type("lost");
    rig.bar.set_opened();
    CHECK_FALSE(rig.bar.text_open());
    rig.wait(1000.0);
    CHECK(text_of(recorded) == "zq");
}

TEST_CASE("clip text ui: learned, an input method composing, words that fail, hidden", "[ui][clip_bar][speech]")
{
    Rig rig;
    rig.speech(0, "one");
    rig.clip({at(60, 0)});
    rig.learn.start();
    rig.frame();
    rig.click(rig.tile());
    CHECK(rig.learn.target() == "clip_text");
    CHECK_FALSE(rig.bar.text_open());
    rig.learn.stop();
    rig.frame();

    rig.click(rig.tile());
    rig.field().setTemporaryUnderlining({juce::Range<int>(0, 2)});
    rig.field().insertTextAtCaret(juce::String(juce::CharPointer_UTF8("きょ")));
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    rig.wait(1500.0);
    CHECK(rig.text().empty());
    rig.field().setTemporaryUnderlining({});
    rig.wait(40.0);
    CHECK(rig.text() == "きょ");

    rig.field().setText("bad");
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    REQUIRE(rig.until([&] { return rig.view().line.line.kind == pun::ui::SpeechLine::Kind::error; }));
    CHECK(rig.view().line.brief == "CAN'T BE MADE");

    // Another tab over the bar: the field shuts, its words stay.
    rig.field().setText("last");
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    rig.bar.setVisible(false);
    CHECK_FALSE(rig.bar.text_open());
    CHECK(rig.text() == "last");
}
