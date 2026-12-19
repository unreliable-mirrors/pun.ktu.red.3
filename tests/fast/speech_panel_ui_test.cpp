// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH in SOUND IN and SHAPE through a window (issue #353, ADR 0374):
// chosen, typed without a note or a shortcut, published after the pause,
// made on a thread, its syllables shown; the way back; the lists, RATE, two
// sounds, learn, another track and another set; and the real library; a
// NEURAL voice's licence status marked (issue #392).

#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"
#include "SpeechKit.h"
#include "SpeechPanel.h"

#include "support/headless_window.hpp"
#include "support/pump_messages.hpp"
#include "support/test_speech.hpp"
#include "support/ui_clock.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <set>
#include <string>
#include <vector>

using pun::app::SoundInComponent;
using pun::engine::Command;
using pun::engine::SoundSlot;
using pun::engine::SpeechSettings;
using pun::ui::ShapeCtl;
using pun::ui::SpeechLine;

namespace {

// The frame's part: takes the keys the instrument and the shortcuts see.
struct Host final : public juce::Component {
    Host() { setWantsKeyboardFocus(true); }
    bool keyPressed(const juce::KeyPress&) override
    {
        ++keys;
        return false;
    }
    int keys = 0;
};

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    pun::ui::ViewModel model{engine, [this](const Command& c) { return engine.push_command(c); }};
    pun::ui::SpeechWork work;
    pun::test::HeadlessWindow window;
    Host host;
    SoundInComponent block{model};
    juce::ComponentPeer* peer = nullptr;
    juce::int64 time = juce::Time::currentTimeMillis();

    std::vector<Command> played;
    std::set<int> down;
    pun::platform::InputManager manager{[this](const Command& c) {
        played.push_back(c);
        return true;
    }};

    static pun::ui::SpeechWork::Result tones(const pun::engine::SpeechRequest& q)
    {
        if (q.text.find("bad") != std::string::npos) {
            return {nullptr, "eSpeak NG: 1"};
        }
        return {pun::test::tone_speech(static_cast<int>(q.text.size())), ""}; // a syllable a letter
    }

    explicit Rig(pun::ui::SpeechWork::Render render = tones, int w = 960, int h = 372) : work(std::move(render))
    {
        engine.prepare(48000.0, 512);
        REQUIRE(model.set_track_source(0, pun::engine::TrackSource::stereo(0)));
        window.setSize(w, h);
        host.setBounds(0, 0, w, h);
        block.setBounds(0, 0, w, h);
        window.addAndMakeVisible(host);
        host.addAndMakeVisible(block);
        window.show();
        peer = window.getPeer();
        REQUIRE(peer != nullptr);
        pun::platform::ComputerKeyboardSource::Hooks hooks;
        hooks.is_key_down = [this](int code) { return down.count(code) > 0; };
        hooks.app_in_foreground = [] { return true; };
        manager.register_factory(
            "keyboard", [this, hooks] { return std::make_unique<pun::platform::ComputerKeyboardSource>(&window, hooks); });
        REQUIRE(manager.add_source("keyboard") != nullptr);
        auto& speech = shape().speech();
        speech.return_focus = [this] { host.grabKeyboardFocus(); };
        speech.set_speech(&work, {{SpeechSettings::default_voice, "SILVER", "CLASSIC"}, {"classic/slate", "SLATE", "CLASSIC"}},
                          languages());
        host.grabKeyboardFocus();
        REQUIRE(host.hasKeyboardFocus(false));
        frame();
    }

    static std::vector<pun::ui::PickItem> languages()
    {
        std::vector<pun::ui::PickItem> l{{"en-us", "ENGLISH", "EN-US"}, {"ja", "JAPANESE", "JA"}};
        for (int i = 0; i < 50; ++i) {
            l.push_back({"x" + std::to_string(i), "LANGUAGE " + std::to_string(i), ""});
        }
        return l;
    }

    pun::app::ShapeComponent& shape() { return block.shape(); }
    pun::app::SpeechPanel& panel(SoundSlot slot = SoundSlot::a) { return shape().speech().panel(slot); }
    SpeechSettings settings(SoundSlot slot = SoundSlot::a)
    {
        const auto z = engine.track_zone(0);
        const auto* s = z ? pun::engine::speech_of(*z, slot) : nullptr;
        return s != nullptr ? s->settings() : SpeechSettings{};
    }

    void frame()
    {
        pun::test::advance_ui_clock(20.0);
        const double now = pun::test::ui_clock_ms();
        float l[512];
        float r[512];
        float* out[] = {l, r};
        (void)engine.render_shape_next();
        engine.render(nullptr, 0, out, 2, 512);
        const auto dirty = model.update(now);
        work.update(
            now, [this] { return model.missing_speech(); },
            [this](const auto& q, const auto& s) { model.add_speech(q, s); });
        block.tick(dirty, now);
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

    void mouse(juce::Point<int> at, bool is_down)
    {
        time += 30;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                               is_down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    }
    void click(juce::Component& c)
    {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    }
    // As the frame gets it: through the peer, to the focused component.
    void key(const juce::KeyPress& k)
    {
        down.insert(k.getKeyCode());
        peer->handleKeyPress(k);
        down.erase(k.getKeyCode());
    }
    void type(const juce::String& text)
    {
        for (auto p = text.getCharPointer(); !p.isEmpty();) {
            const auto c = p.getAndAdvance();
            key(juce::KeyPress(juce::CharacterFunctions::toUpperCase(c), {}, c));
        }
        (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20)); // onTextChange is posted
    }
    void sample_in_a()
    {
        REQUIRE(model.publish_zone(0, pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("a"), 48000.0)));
        REQUIRE(until([&] { return engine.playing_sound(0, SoundSlot::a) != nullptr && shape().isShowing(); }));
    }
    // The page of SHAPE a control is on (ADR 0466: 1280's fixed pages).
    void show(ShapeCtl ctl)
    {
        auto& c = shape().controls();
        for (int page = 0; page < 8 && (c.control(ctl) == nullptr || !c.control(ctl)->isShowing()); ++page) {
            c.set_page(page);
            frame();
        }
    }
    // OSC A or B (its page in SHAPE), then SPEECH in its strip.
    void choose(ShapeCtl osc)
    {
        auto& c = shape().controls();
        for (int page = 0; page < 8 && (c.control(osc) == nullptr || !c.control(osc)->isShowing()); ++page) {
            c.set_page(page);
            frame();
        }
        click(*c.control(osc));
        REQUIRE(c.osc_strip_open());
        click(c.osc_strip_speech());
    }
};

} // namespace

TEST_CASE("speech panel ui: SPEECH from SOUND IN, typed: no note, no shortcut; published after the pause, made, shown",
          "[ui][speech]")
{
    Rig rig;
    REQUIRE(rig.block.showing_sound_in());
    rig.click(rig.block.part(SoundInComponent::speech));
    REQUIRE(rig.engine.track_zone(0).has_value());
    CHECK(rig.settings().on);
    REQUIRE_FALSE(rig.block.showing_sound_in());
    REQUIRE(rig.panel().isShowing());
    CHECK_FALSE(rig.panel(SoundSlot::b).isVisible());
    CHECK(rig.panel().view().line.text == "TYPE THE WORDS TO SING");

    // The cursor is in TEXT: the keys of notes and shortcuts type.
    auto& text = rig.panel().text();
    REQUIRE(text.hasKeyboardFocus(true));
    rig.type("ad g");
    rig.key(juce::KeyPress(juce::KeyPress::F2Key));
    rig.key(juce::KeyPress('z', juce::ModifierKeys::ctrlModifier, 0));
    rig.key(juce::KeyPress('y', juce::ModifierKeys::ctrlModifier, 0));
    rig.key(juce::KeyPress('t', juce::ModifierKeys::ctrlModifier, 0));
    CHECK(rig.played.empty());
    CHECK(rig.host.keys == 0);
    rig.type("s");
    CHECK(text.getText().isNotEmpty());
    const auto said = text.getText().toStdString();
    CHECK(said.ends_with("s"));

    // Nothing yet while typing goes on; then, by itself.
    rig.wait(300.0);
    CHECK(rig.settings().text.empty());
    rig.wait(600.0);
    CHECK(rig.settings().text == said);
    CHECK(text.hasKeyboardFocus(true));
    REQUIRE(rig.until([&] { return rig.panel().syllables().count() == said.size(); }));
    CHECK(rig.panel().view().line.kind == SpeechLine::Kind::info);
    CHECK(rig.panel().view().line.text.find("SYLLABLES: ONE A NOTE") != std::string::npos);

    // A note says the first one: its box lit, then the next note's.
    REQUIRE(rig.model.play_note(0, 60, 1.0f, true));
    REQUIRE(rig.until([&] { return rig.panel().syllables().sounding() == std::vector<std::size_t>{0}; }));
    REQUIRE(rig.model.play_note(0, 60, 1.0f, false));
    rig.wait(400.0);
    REQUIRE(rig.model.play_note(0, 62, 1.0f, true));
    REQUIRE(rig.until([&] {
        const auto& s = rig.panel().syllables().sounding();
        return !s.empty() && s.back() == 1;
    }));
    REQUIRE(rig.model.play_note(0, 62, 1.0f, false));

    // Enter leaves it: the keys play again.
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    CHECK_FALSE(text.hasKeyboardFocus(true));
    CHECK(rig.host.hasKeyboardFocus(false));
    rig.key(juce::KeyPress('A', {}, 'a'));
    CHECK_FALSE(rig.played.empty());

    // Esc too, and what was typed goes out at once.
    rig.click(text);
    REQUIRE(text.hasKeyboardFocus(true));
    rig.key(juce::KeyPress(juce::KeyPress::endKey));
    rig.type("x");
    const auto keys = rig.host.keys;
    rig.key(juce::KeyPress(juce::KeyPress::escapeKey));
    CHECK(rig.host.keys == keys);
    CHECK_FALSE(text.hasKeyboardFocus(true));
    CHECK(rig.settings().text == said + "x");
}

TEST_CASE("speech panel ui: an input method composing in place: nothing goes out before its word is done", "[ui][speech]")
{
    Rig rig;
    rig.click(rig.block.part(SoundInComponent::speech));
    auto& text = rig.panel().text();
    REQUIRE(text.hasKeyboardFocus(true));
    // As the system's does: text put in with its underline.
    const auto kana = juce::String(juce::CharPointer_UTF8("\xe3\x81\x93\xe3\x82\x93"));
    text.setTemporaryUnderlining({juce::Range<int>(0, 2)});
    text.insertTextAtCaret(kana);
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(20));
    CHECK(text.composing());
    rig.wait(2000.0);
    CHECK(rig.settings().text.empty());
    text.setTemporaryUnderlining({});
    rig.wait(40.0);
    CHECK(rig.settings().text == kana.toStdString());
}

TEST_CASE("speech panel ui: over a sample: SPEECH and back with the set's UNDO, the sample, its marks and the filter "
          "as they were",
          "[ui][speech][undo]")
{
    Rig rig;
    rig.sample_in_a();
    const auto before = *rig.engine.track_zone(0);
    auto& controls = rig.shape().controls();
    rig.choose(ShapeCtl::osc_into_a);
    CHECK_FALSE(controls.osc_strip_open());
    CHECK(rig.settings().on);
    CHECK(rig.engine.track_zone(0)->sample == nullptr);
    CHECK(rig.panel().text().hasKeyboardFocus(true));
    rig.type("abc");
    rig.wait(1000.0); // the words published: a step of their own
    CHECK(rig.settings().text == "abc");
    // Issue #456: SPEECH has no UNDO of its own; the set's takes the words
    // back, then SPEECH.
    auto& history = rig.model.history();
    CHECK(history.undo_label() == "SPEECH 01 A");
    REQUIRE(history.undo() == pun::ui::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.settings().text.empty());
    REQUIRE(history.undo() == pun::ui::SetHistory::Outcome::done);
    rig.frame();
    rig.frame();
    const auto after = *rig.engine.track_zone(0);
    CHECK(after.sample == before.sample);
    CHECK(after.shape == before.shape);
    CHECK(after.loop.on == before.loop.on);
    CHECK_FALSE(rig.panel().isVisible());
    CHECK(rig.host.hasKeyboardFocus(false)); // the field is gone: the keys play
    rig.wait(1000.0);
    CHECK(rig.engine.track_zone(0)->sample == before.sample); // the words don't come back
    // The sample plays, so SHAPE shows, once its copy is made (a thread of the engine).
    REQUIRE(rig.until([&] { return rig.engine.playing_sound(0, SoundSlot::a) != nullptr && rig.shape().isShowing(); }));

    // OSC in the strip is the oscillator; CANCEL nothing.
    controls.set_page(0);
    rig.frame();
    for (int page = 0; page < 8 && !controls.control(ShapeCtl::osc_into_a)->isShowing(); ++page) {
        controls.set_page(page);
        rig.frame();
    }
    rig.click(*controls.control(ShapeCtl::osc_into_a));
    rig.click(controls.osc_strip_cancel());
    CHECK_FALSE(controls.osc_strip_open());
    CHECK(rig.engine.track_zone(0)->sample == before.sample);
    rig.click(*controls.control(ShapeCtl::osc_into_a));
    rig.click(controls.osc_strip_osc());
    CHECK(rig.engine.track_zone(0)->osc.on());
}

TEST_CASE("speech panel ui: VOICE and LANGUAGE from their lists, searched; a failure in words; the hint for kana",
          "[ui][speech]")
{
    Rig rig;
    rig.click(rig.block.part(SoundInComponent::speech));
    rig.type("bad");
    REQUIRE(rig.until([&] { return rig.panel().view().line.kind == SpeechLine::Kind::error; }));
    CHECK(rig.panel().view().line.text == "THESE WORDS COULDN'T BE MADE: TRY OTHERS");

    auto& list = rig.shape().speech().list();
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    CHECK_FALSE(rig.panel().text().hasKeyboardFocus(true)); // not typing behind the list
    CHECK(list.list().found() == 2);
    rig.click(list.cell(1));
    CHECK_FALSE(list.isVisible());
    CHECK(rig.settings().voice == "classic/slate");
    CHECK(rig.panel().view().voice == "SLATE");

    rig.click(rig.panel().language());
    REQUIRE(list.isShowing());
    CHECK(list.list().found() == 52);
    rig.click(list.search());
    REQUIRE(list.search().hasKeyboardFocus(true));
    rig.type("japan");
    CHECK(rig.played.empty());
    CHECK(list.list().found() == 1);
    rig.click(list.cell(0));
    CHECK(rig.settings().language == "ja");
    CHECK(rig.host.hasKeyboardFocus(false));
    rig.frame();
    CHECK(rig.panel().view().line.text == "WRITE JAPANESE IN KANA, WITH SPACES BETWEEN WORDS");
    CHECK(rig.panel().view().line.kind == SpeechLine::Kind::hint);

    // CLOSE and Esc leave it as it was.
    rig.click(rig.panel().language());
    rig.click(list.close_button());
    CHECK_FALSE(list.isVisible());
    rig.click(rig.panel().language());
    rig.click(list.search());
    rig.key(juce::KeyPress(juce::KeyPress::escapeKey));
    CHECK_FALSE(list.isVisible());
    CHECK(rig.settings().language == "ja");
}

TEST_CASE("speech panel ui: A and B both SPEECH, each with its words; ROBOT's carrier; another track's text stays its own",
          "[ui][speech]")
{
    // Issue #444 (ADR 0466): two lanes, so B's row shows with no B yet (one
    // lane or the pages show the edited sound's row only).
    Rig rig(Rig::tones, 1440, 652);
    rig.click(rig.block.part(SoundInComponent::speech));
    rig.type("ab");
    rig.key(juce::KeyPress(juce::KeyPress::returnKey));
    rig.choose(ShapeCtl::osc_into_b);
    REQUIRE(rig.panel(SoundSlot::b).isShowing());
    REQUIRE(rig.panel().isShowing());
    CHECK(rig.shape().controls().target() == SoundSlot::b);
    CHECK(rig.panel().getBottom() <= rig.panel(SoundSlot::b).getY());
    REQUIRE(rig.panel(SoundSlot::b).text().hasKeyboardFocus(true));
    rig.type("cde");
    REQUIRE(rig.until([&] { return rig.settings(SoundSlot::b).text == "cde"; }));
    CHECK(rig.settings().text == "ab");
    CHECK(rig.panel().view().name == "A");
    CHECK(rig.panel(SoundSlot::b).view().name == "B");

    // Another track, words waiting: they go to the first.
    rig.type("f");
    REQUIRE(rig.model.set_track_source(1, pun::engine::TrackSource::stereo(0)));
    rig.model.select_track(1);
    rig.frame();
    rig.frame();
    CHECK(rig.settings(SoundSlot::b).text == "cdef");
    CHECK(rig.host.hasKeyboardFocus(false));
}

TEST_CASE("speech panel ui: RATE goes out after a pause; MODE, WORDS and the next voice by learned presses; the tags",
          "[ui][speech]")
{
    Rig rig;
    rig.click(rig.block.part(SoundInComponent::speech));
    rig.key(juce::KeyPress(juce::KeyPress::escapeKey));
    auto& controls = rig.shape().controls();
    rig.show(ShapeCtl::speech_rate);
    auto* rate = controls.control(ShapeCtl::speech_rate);
    REQUIRE(rate != nullptr);
    REQUIRE(rate->isShowing());
    const auto from = rig.window.getLocalPoint(rate, rate->getLocalBounds().getCentre());
    rig.mouse(from, true);
    for (int k = 1; k <= 40; ++k) {
        rig.mouse(from - juce::Point<int>(0, k), true);
        rig.frame();
        CHECK(rig.settings().words_per_minute == SpeechSettings::default_words_per_minute);
    }
    rig.mouse(from - juce::Point<int>(0, 40), false);
    rig.wait(500.0);
    CHECK(rig.settings().words_per_minute > SpeechSettings::default_words_per_minute);

    rig.click(*controls.control(ShapeCtl::speech_mode));
    CHECK(rig.settings().mode == pun::engine::SpeechMode::robot);
    rig.click(*controls.control(ShapeCtl::speech_words));
    CHECK(rig.settings().words == pun::engine::SpeechWords::phrase);
    // Issue #409 (ADR 0434): one button that cycles, PHRASE LOOP third.
    rig.click(*controls.control(ShapeCtl::speech_words));
    CHECK(rig.settings().words == pun::engine::SpeechWords::phrase_loop);
    rig.click(*controls.control(ShapeCtl::speech_words));
    CHECK(rig.settings().words == pun::engine::SpeechWords::syllables);
    rig.click(*controls.control(ShapeCtl::speech_words));
    CHECK(rig.settings().words == pun::engine::SpeechWords::phrase);

    const auto press = [&](std::string_view name) {
        pun::engine::AppAction a;
        a.name = name;
        a.pressed = true;
        a.value = 1.0f;
        rig.shape().perform(a);
        rig.frame();
    };
    press("shape_speech_voice");
    CHECK(rig.settings().voice == "classic/slate");
    press("shape_speech_language");
    CHECK(rig.shape().speech().list().isShowing());
    press("shape_speech_language");
    CHECK_FALSE(rig.shape().speech().list().isShowing());
    press("shape_speech_into_b");
    CHECK(rig.settings(SoundSlot::b).on);
    CHECK_FALSE(rig.panel(SoundSlot::b).text().hasKeyboardFocus(true)); // a press on a knob box: the keys still play

    // Learn: a tap on VOICE picks it and changes nothing.
    pun::ui::LearnSession learn;
    learn.start();
    rig.shape().set_learn(&learn);
    rig.frame();
    const auto& voice = rig.panel().voice();
    const auto at = rig.window.getLocalPoint(&voice, voice.getLocalBounds().getCentre());
    rig.time += 1000;
    rig.mouse(at, true);
    rig.mouse(at, false);
    CHECK(learn.target() == "shape_speech_voice");
    CHECK(rig.settings().voice == "classic/slate");
    CHECK_FALSE(rig.shape().speech().list().isVisible());
    learn.stop();
    rig.frame();
    rig.shape().set_learn(nullptr);
}

TEST_CASE("speech panel ui: another set: the words typed for the old one are dropped", "[ui][speech]")
{
    Rig rig;
    rig.sample_in_a();
    rig.choose(ShapeCtl::osc_into_a);
    rig.type("old");
    auto next = pun::ui::with_speech({}, SoundSlot::a);
    auto s = next.speech->settings();
    s.text = "new";
    next.speech = pun::engine::SpeechSound::make(s);
    REQUIRE(rig.model.publish_zone(0, next));
    rig.shape().speech().set_opened();
    rig.work.forget();
    rig.wait(1000.0);
    CHECK(rig.settings().text == "new");
    CHECK(rig.panel().text().getText() == "new");
    CHECK(rig.host.hasKeyboardFocus(false));
    REQUIRE(rig.until([&] { return rig.panel().syllables().count() == 3; })); // opened without renders: made
}

TEST_CASE("speech panel ui: without a renderer the set's words play and new ones can't be made", "[ui][speech]")
{
    Rig rig(nullptr);
    auto z = pun::ui::with_speech({}, SoundSlot::a);
    auto s = z.speech->settings();
    s.text = "one two";
    z.speech = pun::engine::SpeechSound::make(s);
    REQUIRE(rig.model.publish_zone(0, z));
    rig.model.add_speech(pun::engine::speech_request(s, s.text), pun::test::tone_speech(2));
    rig.frame();
    rig.frame();
    CHECK(rig.panel().syllables().count() == 2);
    CHECK(rig.panel().view().line.kind == SpeechLine::Kind::info);
    rig.click(rig.panel().text());
    rig.type("x");
    rig.wait(800.0);
    CHECK(rig.panel().view().line == SpeechLine{"NEW WORDS CAN'T BE MADE ON THIS DEVICE", SpeechLine::Kind::error});
}

TEST_CASE("speech panel ui: the speech library's voices and languages, and words made by it", "[ui][speech]")
{
    const auto kit = pun::app::speech_kit();
    if (kit.render == nullptr) {
        SKIP("built without speech_render");
    }
    CHECK(kit.voices.size() >= 8);
    CHECK(kit.languages.size() >= 40);
    CHECK(pun::ui::item_name(kit.voices, SpeechSettings::default_voice) == "SILVER");
    CHECK(pun::ui::item_name(kit.languages, "en-us") == "ENGLISH (AMERICA)");
    // Issue #406: the CLASSIC voices first, by name.
    for (std::size_t i = 1; i < kit.voices.size(); ++i) {
        const auto& a = kit.voices[i - 1];
        const auto& b = kit.voices[i];
        CHECK((!a.language.empty() || !b.language.empty() || a.name <= b.name));
        CHECK((a.language.empty() || !b.language.empty())); // no CLASSIC after a NEURAL one
    }
    // Issue #425 (ADR 0449 decision 3): a CLASSIC voice is tagged CLASSIC and
    // its pitch range, never its gender; the VOICE button stays name · range.
    for (const auto& v : kit.voices) {
        INFO(v.id);
        if (v.language.empty()) {
            CHECK(v.detail == "CLASSIC");
            CHECK(pun::ui::pick_detail(v) == (v.range.empty() ? "CLASSIC" : "CLASSIC \xc2\xb7 " + v.range));
        }
        for (const char* gender : {"FEMININE", "MASCULINE", "FEMALE", "MALE", "WHISPER"}) {
            CHECK(pun::ui::pick_detail(v).find(gender) == std::string::npos);
        }
    }
    const auto silver = std::find_if(kit.voices.begin(), kit.voices.end(),
                                     [](const auto& v) { return v.id == SpeechSettings::default_voice; });
    REQUIRE(silver != kit.voices.end());
    CHECK(pun::ui::pick_detail(*silver) == "CLASSIC \xc2\xb7 HIGH");
    CHECK(pun::ui::voice_button_text(kit.voices, SpeechSettings::default_voice) == "SILVER \xc2\xb7 HIGH");
    auto r = kit.render({SpeechSettings::default_voice, "en-us", 175, "hello world"});
    INFO(r.error);
    REQUIRE(r.speech != nullptr);
    CHECK(r.speech->syllables().size() == 3);
    r = kit.render({"no/such", "en-us", 175, "hello"});
    CHECK(r.speech == nullptr);
    CHECK(pun::ui::speech_error_text(r.error) == "THIS VOICE ISN'T ON THIS MACHINE: CHOOSE ANOTHER");
}

TEST_CASE("speech panel ui: a NEURAL voice's licence status marks its name; one chosen shows the licence note",
          "[ui][speech]")
{
    // Issue #392 (ADR 0415): the mark comes from the voice's licence status.
    using pun::app::neural_voice_item;
    const auto free_voice = neural_voice_item("neural/en_US-ljspeech-medium", "Ljspeech", "en-gb", "FREE");
    CHECK(free_voice.name == "LJSPEECH");
    CHECK(free_voice.detail == "NEURAL EN-GB");
    CHECK(free_voice.language == "en-gb");
    CHECK(neural_voice_item("neural/a", "Credit", "en-us", "CREDIT").name == "CREDIT");
    CHECK(neural_voice_item("neural/a", "Hand", "en-us", "").name == "HAND"); // copied in by hand
    CHECK(neural_voice_item("neural/a", "Odd", "en-us", "MAYBE").name == "ODD");
    CHECK(neural_voice_item("neural/a", "Research", "en-us", "RESEARCH").name == "RESEARCH RES");
    CHECK(neural_voice_item("neural/a", "Alan", "en-gb", "RESERVED").name == "ALAN ARR");
    CHECK(neural_voice_item("neural/a", "Amy", "en-us", "UNKNOWN").name == "AMY ?");
    const auto nc = neural_voice_item("neural/en_US-ryan-high", "Ryan", "en-us", "NC");
    CHECK(nc.name == "RYAN NC");
    CHECK(nc.detail == "NEURAL EN-US");

    Rig rig;
    rig.shape().speech().set_speech(&rig.work, {{SpeechSettings::default_voice, "SILVER", "CLASSIC", ""}, nc},
                                    Rig::languages());
    rig.click(rig.block.part(SoundInComponent::speech));
    auto& list = rig.shape().speech().list();
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    rig.click(list.cell(1));
    CHECK(rig.settings().voice == "neural/en_US-ryan-high");
    rig.frame();
    CHECK(rig.panel().view().voice == "RYAN NC");
}

TEST_CASE("speech panel ui: a Japanese voice without the dictionary is listed, greyed, and can't be chosen",
          "[ui][speech]")
{
    // Issue #396 (ADR 0417): Voice::unavailable, on its cell.
    using pun::app::neural_voice_item;
    const auto captain = neural_voice_item("neural/ja_JP-hi_fi_captain-medium/female", "Hi Fi Captain Female", "ja", "NC",
                                           "NEEDS JAPANESE DICTIONARY");
    CHECK(captain.name == "HI FI CAPTAIN FEMALE NC");
    CHECK(captain.unavailable == "NEEDS JAPANESE DICTIONARY");
    CHECK(neural_voice_item("neural/a", "A", "en-us", "FREE").unavailable.empty());

    Rig rig;
    rig.shape().speech().set_speech(&rig.work, {{SpeechSettings::default_voice, "SILVER", "CLASSIC", ""}, captain},
                                    Rig::languages());
    rig.click(rig.block.part(SoundInComponent::speech));
    auto& list = rig.shape().speech().list();
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    CHECK(list.cell(1).unavailable());
    CHECK(list.cell(1).reason() == "NEEDS JAPANESE DICTIONARY");
    rig.click(list.cell(1));
    CHECK(rig.settings().voice == SpeechSettings::default_voice);
}

TEST_CASE("speech panel ui: a NEURAL voice sets its own language; one not installed plays the saved words and says so",
          "[ui][speech]")
{
    // Issue #348: the kit lists installed NEURAL voices after the CLASSIC ones.
    Rig rig;
    rig.shape().speech().set_speech(&rig.work,
                                    {{SpeechSettings::default_voice, "SILVER", "CLASSIC", ""},
                                     {"neural/ja_JP-test-medium", "TEST", "NEURAL JA", "ja"}},
                                    Rig::languages());
    rig.click(rig.block.part(SoundInComponent::speech));
    auto& list = rig.shape().speech().list();
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    rig.click(list.cell(1));
    CHECK(rig.settings().voice == "neural/ja_JP-test-medium");
    CHECK(rig.settings().language == "ja");
    rig.frame();
    CHECK(rig.panel().view().voice == "TEST");
    CHECK(rig.panel().view().language == "JAPANESE");

    // A set from elsewhere: its voice isn't here; its saved words play.
    auto z = pun::ui::with_speech({}, SoundSlot::a);
    auto s = z.speech->settings();
    s.voice = "neural/en_US-elsewhere-medium";
    s.text = "one two";
    z.speech = pun::engine::SpeechSound::make(s);
    REQUIRE(rig.model.publish_zone(0, z));
    rig.model.add_speech(pun::engine::speech_request(s, s.text), pun::test::tone_speech(2));
    rig.frame();
    rig.frame();
    CHECK(rig.panel().syllables().count() == 2);
    CHECK(rig.panel().view().line
          == SpeechLine{"THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", SpeechLine::Kind::hint});
}

TEST_CASE("speech panel ui: VOICE's list offers GET VOICES... (issue #394); LANGUAGE's doesn't", "[ui][speech][voices]")
{
    Rig rig;
    rig.click(rig.block.part(SoundInComponent::speech));
    auto& list = rig.shape().speech().list();
    // Without a way to get voices the key isn't there.
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    CHECK_FALSE(list.extra_button().isVisible());
    rig.click(list.close_button());

    int asked = 0;
    rig.shape().speech().on_get_voices = [&] { ++asked; };
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    REQUIRE(list.extra_button().isShowing());
    CHECK(list.extra_button().text() == "GET VOICES...");
    CHECK(list.extra_button().getRight() < list.close_button().getX());
    CHECK(list.search().getRight() < list.extra_button().getX());
    rig.click(list.extra_button());
    CHECK(asked == 1);
    CHECK_FALSE(list.isVisible());
    rig.click(rig.panel().language());
    REQUIRE(list.isShowing());
    CHECK_FALSE(list.extra_button().isVisible());
}

TEST_CASE("speech panel ui: each voice's pitch range shows in the VOICE list and beside the chosen one's name",
          "[ui][speech]")
{
    // Issue #407 (ADR 0434 decision 9): from its pack's `pitch`; none without.
    using pun::app::neural_voice_item;
    const auto low = neural_voice_item("neural/en_US-norman-medium", "Norman", "en-us", "FREE", "", 120.0);
    CHECK(low.range == "LOW");
    CHECK(neural_voice_item("neural/a", "A", "en-us", "FREE", "", 210.0).range == "HIGH");
    const auto unmeasured = neural_voice_item("neural/b", "B", "en-us", "FREE"); // an older pack
    CHECK(unmeasured.range.empty());

    Rig rig;
    rig.shape().speech().set_speech(
        &rig.work, {{SpeechSettings::default_voice, "SILVER", "CLASSIC", "", "", "HIGH"}, low, unmeasured},
        Rig::languages());
    rig.click(rig.block.part(SoundInComponent::speech));
    rig.frame();
    CHECK(rig.panel().view().voice == juce::String::fromUTF8("SILVER \xc2\xb7 HIGH"));
    auto& list = rig.shape().speech().list();
    rig.click(rig.panel().voice());
    REQUIRE(list.isShowing());
    CHECK(list.cell(0).detail() == juce::String::fromUTF8("CLASSIC \xc2\xb7 HIGH"));
    CHECK(list.cell(1).detail() == juce::String::fromUTF8("NEURAL EN-US \xc2\xb7 LOW"));
    CHECK(list.cell(2).detail() == "NEURAL EN-US");
    rig.click(list.cell(1));
    rig.frame();
    CHECK(rig.panel().view().voice == juce::String::fromUTF8("NORMAN \xc2\xb7 LOW"));
}

TEST_CASE("speech panel ui: a voice in use whose pack is removed: its saved words still play, the line says so",
          "[ui][speech][voices]")
{
    // Issue #426 (ADR 0451): GET VOICES' REMOVE hands the VOICE list over
    // without the pack's voices (as an install does); a sound using one keeps
    // its saved words.
    Rig rig;
    const std::vector<pun::ui::PickItem> before{{SpeechSettings::default_voice, "SILVER", "FEMININE", ""},
                                                {"neural/en_US-gone-medium", "GONE", "NEURAL EN-US", "en-us"}};
    rig.shape().speech().set_speech(&rig.work, before, Rig::languages());
    rig.click(rig.block.part(SoundInComponent::speech));
    auto z = pun::ui::with_speech({}, SoundSlot::a);
    auto s = z.speech->settings();
    s.voice = "neural/en_US-gone-medium";
    s.language = "en-us";
    s.text = "one two";
    z.speech = pun::engine::SpeechSound::make(s);
    REQUIRE(rig.model.publish_zone(0, z));
    rig.model.add_speech(pun::engine::speech_request(s, s.text), pun::test::tone_speech(2));
    rig.frame();
    rig.frame();
    CHECK(rig.panel().syllables().count() == 2);
    CHECK(rig.panel().view().line.text != "THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS");

    // Removed: the list without it.
    rig.shape().speech().set_speech(&rig.work, {before[0]}, Rig::languages());
    rig.frame();
    rig.frame();
    CHECK(rig.settings().voice == "neural/en_US-gone-medium"); // the sound keeps its voice
    CHECK(rig.panel().syllables().count() == 2);              // and its words
    CHECK(rig.panel().view().line
          == SpeechLine{"THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", SpeechLine::Kind::hint});
}
