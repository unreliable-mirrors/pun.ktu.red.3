// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH in SHAPE, the plain part (issue #353, ADR 0374): choosing it, its
// controls for A and B at both sizes, what is dimmed, the words' panel, the
// pause before publishing, the syllables, the line and the hint, the lists,
// the way back, and rendering on a thread.

#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/speech_panel.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <optional>
#include <thread>
#include <utility>

using namespace pun::ui;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::SpeechControls;
using pun::engine::SpeechMode;
using pun::engine::SpeechRequest;
using pun::engine::SpeechSettings;
using pun::engine::SpeechSound;
using pun::engine::SpeechWords;

namespace {

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

// The controls of a SHAPE block of the app at 1280x800 (960) and 1920x1080 (1440).
Rect controls_area(int w)
{
    return layout_shape(w, w == 960 ? 372 : 652, true).controls;
}

SamplerZone sample_zone()
{
    return demo_shape_zone(*parse_shape_demo("a"), 48000.0);
}

// A SPEECH; B a SAW when `b`.
SamplerZone speech_zone(SpeechMode mode, bool b)
{
    auto z = with_speech(SamplerZone{}, SoundSlot::a);
    auto s = z.speech->settings();
    s.mode = mode;
    s.text = "one two";
    z.speech = SpeechSound::make(s);
    return b ? with_osc(z, SoundSlot::b) : z;
}

ShapeCtlStates states_of(const SamplerZone& z, SoundSlot target = SoundSlot::a)
{
    ShapeCtlContext c;
    c.target = target;
    return shape_ctl_states(z, {}, c);
}

constexpr ShapeCtl speech_ctls[] = {ShapeCtl::speech_mode,  ShapeCtl::speech_carrier, ShapeCtl::speech_rate,
                                    ShapeCtl::speech_correct, ShapeCtl::speech_bands,   ShapeCtl::speech_shift,
                                    ShapeCtl::speech_blend, ShapeCtl::speech_words};

// update() until `done`, for at most 5 s.
template <class F>
bool work_until(SpeechWork& work, double& now, const SpeechWork::Missing& missing, const SpeechWork::Add& add, F done)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
        if (std::chrono::steady_clock::now() > until) {
            return false;
        }
        now += 20.0;
        work.update(now, missing, add);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace

TEST_CASE("speech panel: choosing SPEECH clears the sound and keeps the rest; a SPEECH sound stays", "[speech][shape]")
{
    auto from = sample_zone();
    from.filter.cutoff_hz = 777.0;
    const auto z = with_speech(from, SoundSlot::a);
    REQUIRE(z.speech != nullptr);
    CHECK(z.sample == nullptr);
    CHECK_FALSE(z.osc.on());
    CHECK(z.filter.cutoff_hz == 777.0);
    CHECK(z.speech->settings().on);
    CHECK(z.speech->settings().text.empty());
    CHECK(z.speech->settings().voice == SpeechSettings::default_voice);
    CHECK(with_speech(z, SoundSlot::a).speech == z.speech);
    // B, beside it.
    const auto both = with_speech(from, SoundSlot::b);
    CHECK(both.sample == from.sample);
    CHECK(both.b.speech != nullptr);
}

TEST_CASE("speech panel: its controls for A and B at 1280 and 1920, inside the block, apart, 44 px", "[speech][shape]")
{
    for (const int w : {960, 1440}) {
        for (const auto slot : {SoundSlot::a, SoundSlot::b}) {
            auto z = speech_zone(SpeechMode::robot, false);
            if (slot == SoundSlot::b) {
                z = with_speech(with_osc(SamplerZone{}, SoundSlot::a), SoundSlot::b);
            }
            const auto view = shape_sound_view(z, slot);
            REQUIRE(view.speech);
            std::vector<Rect> seen;
            std::array<bool, 8> shown{};
            for (int page = 0; page < 8; ++page) {
                const auto l = layout_shape_controls(controls_area(w), page, EnvView::amp, view);
                seen.clear();
                for (std::size_t i = 0; i < l.shown.size(); ++i) {
                    if (!l.shown[i] || l.rects[i].empty()) {
                        continue;
                    }
                    const auto c = static_cast<ShapeCtl>(i);
                    CHECK(c != ShapeCtl::time_mode);
                    CHECK(c != ShapeCtl::osc_wave);
                    CHECK(c != ShapeCtl::loop_on);
                    CHECK(c != ShapeCtl::set_root);
                    for (std::size_t k = 0; k < std::size(speech_ctls); ++k) {
                        if (speech_ctls[k] == c) {
                            shown[k] = true;
                            const auto& r = l.rects[i];
                            INFO("control " << k << " at " << r.x << "," << r.y << " " << r.w << "x" << r.h);
                            CHECK(r.w >= 44);
                            CHECK(r.h >= 44);
                            CHECK(r.x >= controls_area(w).x);
                            CHECK(r.right() <= controls_area(w).right());
                            for (const auto& o : seen) {
                                CHECK((r.x >= o.right() || o.x >= r.right() || r.y >= o.bottom() || o.y >= r.bottom()));
                            }
                            seen.push_back(r);
                        }
                    }
                }
                if (page + 1 >= l.pages) {
                    break;
                }
            }
            for (const bool s : shown) {
                CHECK(s);
            }
        }
    }
}

TEST_CASE("speech panel: what does nothing is dimmed: TUNE, ROBOT, the carrier in words", "[speech][shape]")
{
    // TUNE.
    auto s = states_of(speech_zone(SpeechMode::tune, false));
    CHECK(s[idx(ShapeCtl::speech_mode)].index == 0);
    CHECK_FALSE(s[idx(ShapeCtl::speech_correct)].dim);
    CHECK(s[idx(ShapeCtl::speech_bands)].dim);
    CHECK(s[idx(ShapeCtl::speech_shift)].dim);
    CHECK_FALSE(s[idx(ShapeCtl::speech_blend)].dim); // issue #422: BLEND in every MODE
    CHECK(s[idx(ShapeCtl::speech_carrier)].dim);
    CHECK(s[idx(ShapeCtl::osc_into_a)].text == "SPEECH");
    CHECK(s[idx(ShapeCtl::osc_into_a)].active);
    // ROBOT alone: a saw, with the speech's OCT.
    s = states_of(speech_zone(SpeechMode::robot, false));
    CHECK(s[idx(ShapeCtl::speech_mode)].index == 1);
    CHECK(s[idx(ShapeCtl::speech_correct)].dim);
    CHECK_FALSE(s[idx(ShapeCtl::speech_bands)].dim);
    CHECK_FALSE(s[idx(ShapeCtl::speech_blend)].dim);
    CHECK(s[idx(ShapeCtl::speech_carrier)].text == "SAW");
    CHECK_FALSE(s[idx(ShapeCtl::a_oct)].dim);
    // With B: B sings it, its own OCT.
    const auto robot = speech_zone(SpeechMode::robot, true);
    s = states_of(robot);
    CHECK(s[idx(ShapeCtl::speech_carrier)].text == "B");
    CHECK(s[idx(ShapeCtl::a_oct)].dim);
    CHECK(s[idx(ShapeCtl::a_cents)].dim);
    CHECK(s[idx(ShapeCtl::balance)].dim);
    // Two SPEECH sounds: a saw each.
    CHECK(speech_carrier(with_speech(robot, SoundSlot::b), SoundSlot::a) == "SAW");
    CHECK(speech_carrier(with_speech(with_osc(SamplerZone{}, SoundSlot::a), SoundSlot::b), SoundSlot::b) == "A");
    CHECK(speech_carrier(sample_zone(), SoundSlot::a).empty());
    // Not SPEECH: they say so.
    CHECK(states_of(sample_zone())[idx(ShapeCtl::speech_mode)].reason == "NOT SPEECH");
}

TEST_CASE("speech panel: each control sets its own, in its range; CORRECT reads OFF at the top", "[speech][shape]")
{
    ShapeCtlContext c;
    const auto z = speech_zone(SpeechMode::robot, true);
    CHECK(set_shape_value(z, ShapeCtl::speech_rate, 240.4f, c).speech->settings().words_per_minute == 240);
    CHECK(set_shape_value(z, ShapeCtl::speech_rate, 9000.0f, c).speech->settings().words_per_minute ==
          SpeechSettings::max_words_per_minute);
    CHECK(set_shape_value(z, ShapeCtl::speech_correct, 1.0f, c).speech_controls.correct_ms == 0.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_correct, 120.0f, c).speech_controls.correct_ms == 120.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_correct, 1000.0f, c).speech_controls.correct_ms == 1000.0);
    CHECK(shape_ctl_value_text(ShapeCtl::speech_correct, 1000.0f) == "OFF");
    CHECK(shape_ctl_value_text(ShapeCtl::speech_correct, 1.0f) == "0 MS");
    // Issue #405: the control runs from OFF at the bottom to 0 ms at the top
    // (up: more correction), and the knob, MIDI learn and fill agree, all
    // through to_normal/from_normal; 40 ms by default.
    const auto spec = shape_ctl_value_spec(ShapeCtl::speech_correct);
    CHECK(spec.reversed);
    CHECK(spec.def == 40.0f);
    CHECK(to_normal(spec, 1000.0f) == 0.0f);
    CHECK(to_normal(spec, 1.0f) == 1.0f);
    CHECK(to_normal(spec, 120.0f) < to_normal(spec, 40.0f));
    CHECK(shape_ctl_value_text(ShapeCtl::speech_correct, from_normal(spec, 0.0f)) == "OFF");
    CHECK(shape_ctl_value_text(ShapeCtl::speech_correct, from_normal(spec, 1.0f)) == "0 MS");
    const float back = from_normal(spec, to_normal(spec, 40.0f));
    CHECK(back > 39.99f);
    CHECK(back < 40.01f);
    CHECK(pun::engine::SpeechControls{}.correct_ms == 40.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_bands, 99.0f, c).speech_controls.bands == 32);
    CHECK(set_shape_value(z, ShapeCtl::speech_bands, 1.0f, c).speech_controls.bands == 8);
    CHECK(set_shape_value(z, ShapeCtl::speech_shift, -7.2f, c).speech_controls.shift == -7.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_blend, 25.0f, c).speech_controls.blend == 0.25);
    CHECK(set_shape_value(z, ShapeCtl::a_oct, 1.0f, c).osc.oct == 1);
    CHECK(set_shape_value(z, ShapeCtl::a_cents, -12.0f, c).osc.cents == -12.0);
    CHECK(set_shape_choice(z, ShapeCtl::speech_mode, 0, c).speech->settings().mode == SpeechMode::tune);
    CHECK(set_shape_choice(z, ShapeCtl::speech_words, 1, c).speech->settings().words == SpeechWords::phrase);
    CHECK(set_shape_choice(z, ShapeCtl::speech_words, 2, c).speech->settings().words == SpeechWords::phrase_loop); // issue #409
    CHECK(shape_ctl_choices(ShapeCtl::speech_words) == std::vector<std::string>{"SYLLABLES", "PHRASE", "PHRASE LOOP"});
    // B's, A left alone.
    c.target = SoundSlot::b;
    const auto b = set_shape_value(with_speech(z, SoundSlot::b), ShapeCtl::speech_bands, 12.0f, c);
    CHECK(b.b.speech_controls.bands == 12);
    CHECK(b.speech_controls.bands == z.speech_controls.bands);
    // None on a sample.
    CHECK(set_shape_value(sample_zone(), ShapeCtl::speech_bands, 12.0f, {}).speech_controls == pun::engine::SpeechControls{});
}

TEST_CASE("speech panel: OSC A's strip offers OSC and SPEECH within the block", "[speech][shape]")
{
    for (const int w : {960, 1440}) {
        for (const auto slot : {SoundSlot::a, SoundSlot::b}) {
            const auto view = shape_sound_view(with_osc(with_osc(SamplerZone{}, SoundSlot::a), SoundSlot::b), slot);
            const Rect area = controls_area(w);
            bool found = false;
            for (int page = 0; page < 8 && !found; ++page) {
                const auto l = layout_shape_controls(area, page, EnvView::amp, view);
                const auto s = layout_osc_strip(l, area, slot);
                if (s.empty()) {
                    continue;
                }
                found = true;
                CHECK(s.strip.x >= area.x);
                CHECK(s.strip.right() <= area.right());
                CHECK(s.osc.h >= 44);
                CHECK(s.osc.right() < s.speech.x);
                CHECK(s.speech.right() < s.cancel.x);
                CHECK(s.cancel.right() <= s.strip.right());
                CHECK(osc_strip_covers(s, l.rects[idx(slot == SoundSlot::b ? ShapeCtl::osc_into_b : ShapeCtl::osc_into_a)]));
                CHECK_FALSE(osc_strip_covers(s, l.page_button));
            }
            CHECK(found);
        }
    }
    CHECK_FALSE(osc_strip_covers({}, {0, 0, 10, 10}));
}

TEST_CASE("speech panel: the learned presses parse and have readable names; SOUND IN's", "[speech][mapping]")
{
    const auto into_b = parse_shape_action("shape_speech_into_b");
    REQUIRE(into_b);
    CHECK(into_b->speech == ShapeAction::Speech::into);
    CHECK(into_b->slot == SoundSlot::b);
    CHECK(parse_shape_action(shape_speech_voice_action)->speech == ShapeAction::Speech::voice);
    CHECK(parse_shape_action(shape_speech_language_action)->speech == ShapeAction::Speech::language);
    CHECK(parse_shape_action(shape_speech_undo_action)->speech == ShapeAction::Speech::undo);
    CHECK(parse_shape_action("shape_speech_bands")->ctl == ShapeCtl::speech_bands);
    const auto sound = parse_sound_action("sound_speech");
    REQUIRE(sound);
    CHECK(sound->kind == SoundActionKind::speech);
    CHECK(sound_action_name(*sound) == "sound_speech");
    // SOUND IN at 1280: SPEECH left of OSC, the level still wide enough.
    const auto l = layout_sound_in(960, 372);
    CHECK(l.speech.w >= 44);
    CHECK(l.speech.h >= 44);
    CHECK(l.sounds.right() < l.speech.x);
    CHECK(l.speech.right() < l.osc.x);
    CHECK(l.level.w >= 160);
}

TEST_CASE("speech panel: the words' places, alone and one of two, with and without UNDO", "[speech][shape]")
{
    for (const Rect area : {Rect{10, 32, 940, 178}, Rect{10, 32, 940, 122}, Rect{10, 32, 1420, 400}}) {
        for (const bool undo : {false, true}) {
            const auto l = layout_speech_panel(area, undo);
            for (const auto& r : {l.text, l.voice, l.language}) {
                CHECK(r.h == 44);
                CHECK(r.x >= area.x);
                CHECK(r.right() <= area.right());
            }
            CHECK(l.text.w >= 400);
            CHECK(l.text.right() < l.voice.x);
            CHECK(l.voice.right() < l.language.x);
            CHECK(l.undo.empty() == !undo);
            CHECK(l.syllables.y > l.text.bottom());
            CHECK(l.syllables.h >= speech_panel::syllable_h);
            CHECK(l.line.y >= l.syllables.bottom());
            CHECK(l.line.bottom() <= area.bottom());
        }
    }
    CHECK(layout_speech_panel({}, true).text.empty());
}

TEST_CASE("speech panel: a text is given out after a pause, not while composing, and when the field is left", "[speech]")
{
    Pause<std::string> p(text_pause_ms);
    CHECK_FALSE(p.take(0.0));
    p.set("h", 0.0);
    p.set("he", 400.0);
    CHECK_FALSE(p.take(900.0)); // 500 ms after the last
    CHECK(p.pending());
    CHECK(p.take(1000.0) == "he");
    CHECK_FALSE(p.take(5000.0)); // once
    p.set("hel", 5000.0);
    p.hold(true); // an input method's word isn't done
    CHECK_FALSE(p.take(9000.0));
    p.hold(false);
    CHECK(p.take(9000.0) == "hel");
    p.set("hell", 9000.0);
    CHECK(p.flush() == "hell");
    CHECK_FALSE(p.pending());
}

TEST_CASE("speech panel: syllables: a word's side by side, rows, pages that follow the sounding one", "[speech]")
{
    const std::vector<int> widths{50, 50, 60, 10};
    const std::vector<std::uint32_t> words{0, 0, 1, 2};
    auto r = layout_syllables({0, 0, 400, 40}, widths, words, 0);
    REQUIRE(r.boxes.size() == 4);
    CHECK(r.boxes[1].x == r.boxes[0].right());
    CHECK(r.boxes[2].x == r.boxes[1].right() + speech_panel::word_gap);
    CHECK(r.boxes[3].w == speech_panel::syllable_min_w);
    CHECK(r.pages == 1);
    // Two a row, one row: pages.
    r = layout_syllables({0, 0, 110, 40}, widths, words, 0);
    CHECK(r.boxes.size() == 2);
    CHECK(r.pages == 2);
    r = layout_syllables({0, 0, 110, 40}, widths, words, 3);
    CHECK(r.page == 1);
    CHECK(r.first == 2);
    CHECK(layout_syllables({0, 0, 110, 90}, widths, words, 0).pages == 1); // two rows
    CHECK(layout_syllables({0, 0, 110, 40}, {}, {}, 0).boxes.empty());

    const auto speech = pun::test::tone_speech(4);
    const auto marks = speech->syllables();
    CHECK(syllable_at(marks, 0.0) == 0u);
    CHECK(syllable_at(marks, 6000.0) == 1u);
    CHECK(syllable_at(marks, 1.0e9) == 3u);
    CHECK_FALSE(syllable_at({}, 0.0));
    std::vector<Playhead> heads(3);
    heads[0].position = 13000.0;
    heads[1].position = 100.0;
    heads[2].position = 12500.0;
    CHECK(sounding_syllables(marks, heads) == std::vector<std::size_t>{0, 2});
    CHECK(syllable_labels(std::vector<pun::engine::SpeechSyllable>(1), "en-us") == std::vector<std::string>{"-"});
}

TEST_CASE("speech panel: the line: to type, made, failed, done, the clip's own text", "[speech]")
{
    using Kind = SpeechLine::Kind;
    const SpeechSettings settings;
    SpeechLineInput in;
    in.settings = &settings;
    CHECK(speech_line(in).text == "TYPE THE WORDS TO SING");
    in.text = "hello";
    in.wait = SpeechWait::making;
    CHECK(speech_line(in) == SpeechLine{"MAKING THE WORDS", Kind::busy});
    in.behind = 3;
    CHECK(speech_line(in).text == "MAKING THE WORDS: 3 TEXTS TO GO");
    in.wait = SpeechWait::cannot;
    CHECK(speech_line(in) == SpeechLine{"NEW WORDS CAN'T BE MADE ON THIS DEVICE", Kind::error});
    in.wait = SpeechWait::failed;
    in.error = "no voice \"x\"";
    CHECK(speech_line(in) == SpeechLine{"THIS VOICE ISN'T ON THIS MACHINE: CHOOSE ANOTHER", Kind::error});
    in.wait = SpeechWait::none;
    in.syllables = 2;
    CHECK(speech_line(in) == SpeechLine{"2 SYLLABLES: ONE A NOTE", Kind::info});
    in.clip_text = true;
    CHECK(speech_line(in).text == "THE CLIP PLAYING SINGS ITS OWN TEXT");
    // A set from elsewhere: its NEURAL voice isn't installed here (issue #348).
    in.voice_missing = true;
    CHECK(speech_line(in) == SpeechLine{"THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", Kind::hint});
    in.wait = SpeechWait::failed;
    in.error = "no voice \"neural/en_US-lessac-medium\": it isn't installed";
    CHECK(speech_line(in) == SpeechLine{"THIS VOICE ISN'T INSTALLED: NEW WORDS NEED IT, OR ANOTHER VOICE", Kind::error});
    for (const char* e : {"the text is longer than 16384 bytes", "the text isn't valid UTF-8", "out of memory",
                          "no language \"x\"", "eSpeak NG: 42"}) {
        CHECK_FALSE(speech_error_text(e).empty());
        CHECK(speech_error_text(e).find("eSpeak") == std::string::npos);
    }
}

TEST_CASE("speech panel: a NEURAL voice's words made, the line says voice licences vary", "[speech]")
{
    // Issue #392 (ADR 0415): every Piper voice may be installed, whatever its licence.
    using Kind = SpeechLine::Kind;
    SpeechSettings settings;
    settings.voice = "neural/en_US-ryan-high";
    SpeechLineInput in;
    in.settings = &settings;
    CHECK(speech_line(in).text == "TYPE THE WORDS TO SING");
    in.text = "hello";
    in.syllables = 2;
    CHECK(speech_line(in) == SpeechLine{std::string(pun::ui::neural_licence_note), Kind::hint});
    CHECK(pun::ui::neural_licence_note == "VOICE LICENCES VARY: READ THIS VOICE'S BEFORE RELEASING A SONG");
    in.wait = SpeechWait::making; // what is more urgent comes first
    CHECK(speech_line(in).kind == Kind::busy);
    in.wait = SpeechWait::none;
    in.voice_missing = true;
    CHECK(speech_line(in).text == "THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS");
    settings.voice = SpeechSettings::default_voice;
    in.voice_missing = false;
    CHECK(speech_line(in).text == "2 SYLLABLES: ONE A NOTE");
}

TEST_CASE("speech panel: a VOICES pack's language is marked, and plays its saved words without it", "[speech]")
{
    // Issue #427 (ADR 0453): eSpeak NG dictionaries from VOICES packs.
    const PickItem built_in = language_item("en-us", "English (America)", false);
    CHECK(built_in == PickItem{"en-us", "ENGLISH (AMERICA)", "EN-US", {}, {}, {}});
    const PickItem armenian = language_item("hy", "Armenian (East Armenia)", true);
    CHECK(armenian.id == "hy");
    CHECK(armenian.name == "ARMENIAN (EAST ARMENIA)");
    CHECK(armenian.detail == "HY \xc2\xb7 PACK");
    CHECK(pick_detail(armenian) == "HY \xc2\xb7 PACK");

    using Kind = SpeechLine::Kind;
    SpeechSettings settings;
    settings.language = "hy";
    SpeechLineInput in;
    in.settings = &settings;
    in.text = "barev";
    in.syllables = 2;
    in.language_missing = true;
    CHECK(speech_line(in) == SpeechLine{"THIS LANGUAGE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", Kind::hint});
    in.wait = SpeechWait::failed; // new words: the library's error
    in.error = "no language \"hy\"";
    CHECK(speech_line(in) == SpeechLine{"THIS LANGUAGE ISN'T ON THIS MACHINE: CHOOSE ANOTHER", Kind::error});
    in.wait = SpeechWait::none;
    in.language_missing = false;
    CHECK(speech_line(in).text == "2 SYLLABLES: ONE A NOTE");
}

TEST_CASE("speech panel: Japanese with kanji or Latin letters asks for kana", "[speech]")
{
    CHECK(needs_kana("ja", "\xe4\xb8\x96\xe7\x95\x8c"));                       // sekai, kanji
    CHECK(needs_kana("ja", "\xe3\x81\x93 konnichiwa"));                        // romaji
    CHECK_FALSE(needs_kana("ja", "\xe3\x81\x93\xe3\x82\x93 \xe3\x82\xbb\xe3\x83\xbc!")); // hiragana, katakana, the long mark
    CHECK_FALSE(needs_kana("en-us", "hello"));
    CHECK_FALSE(needs_kana("ja", ""));
    CHECK_FALSE(needs_kana("ja", "\xe4")); // cut short
    SpeechSettings s;
    s.language = "ja";
    SpeechLineInput in;
    in.settings = &s;
    in.text = "konnichiwa";
    in.syllables = 5;
    CHECK(speech_line(in) == SpeechLine{"WRITE JAPANESE IN KANA, WITH SPACES BETWEEN WORDS", SpeechLine::Kind::hint});

    // Issue #396: a NEURAL Japanese voice reads kanji itself (OpenJTalk); one
    // without the dictionary says what it needs.
    s.voice = "neural/ja_JP-hi_fi_captain-medium/female";
    in.text = "\xe4\xb8\x96\xe7\x95\x8c";
    CHECK(reads_kanji(s.voice));
    CHECK_FALSE(reads_kanji(SpeechSettings::default_voice));
    CHECK(speech_line(in).text == std::string(pun::ui::neural_licence_note));
    in.wait = SpeechWait::failed;
    in.error = "no voice \"neural/ja_JP-hi_fi_captain-medium/female\": it needs the Japanese dictionary";
    CHECK(speech_line(in) ==
          SpeechLine{"THIS VOICE NEEDS THE JAPANESE DICTIONARY: GET VOICES JAPANESE", SpeechLine::Kind::error});
}

TEST_CASE("speech panel: with the Japanese dictionary, CLASSIC's kanji don't ask for kana", "[speech]")
{
    // Issue #397: CLASSIC reads kanji through OpenJTalk; Latin letters are
    // still spelled out in English, so they still ask.
    CHECK_FALSE(needs_kana("ja", "\xe4\xb8\x96\xe7\x95\x8c", true));           // sekai, kanji
    CHECK_FALSE(needs_kana("ja", "\xf0\xa0\xae\xb7", true));                   // a rare kanji
    CHECK(needs_kana("ja", "\xe4\xb8\x96\xe7\x95\x8c konnichiwa", true));      // romaji
    CHECK_FALSE(needs_kana("en-us", "hello", true));
    SpeechSettings s;
    s.language = "ja";
    SpeechLineInput in;
    in.settings = &s;
    in.text = "\xe4\xb8\x96\xe7\x95\x8c";
    in.syllables = 2;
    CHECK(speech_line(in).text == std::string(pun::ui::kana_hint));
    in.japanese_dictionary = true;
    CHECK(speech_line(in).text == "2 SYLLABLES: ONE A NOTE");
    in.text = "konnichiwa";
    CHECK(speech_line(in).text == std::string(pun::ui::kana_hint));
}

TEST_CASE("speech panel: the VOICE list is by kind, then language, then name; greyed ones keep their place",
          "[speech]")
{
    // Issue #406 (ADR 0433 decision 15). The languages as the LANGUAGE list
    // names them; "zh" isn't one of them, so it goes by its id, "ZH".
    const std::vector<PickItem> languages{{"en-gb", "ENGLISH (GREAT BRITAIN)", "EN-GB"},
                                          {"en-us", "ENGLISH (AMERICA)", "EN-US"},
                                          {"es", "SPANISH (SPAIN)", "ES"},
                                          {"ja", "JAPANESE", "JA"}};
    std::vector<PickItem> voices{
        {"neural/ja-tsukuyomi", "TSUKUYOMI CHAN", "NEURAL JA", "ja", ""},
        {"whisper", "WHISPER", "CLASSIC", "", ""},
        {"neural/tsukuyomi-en", "TSUKUYOMI CHAN (EN)", "NEURAL EN-US", "en-us", "NEEDS ENGLISH DATA"},
        {"neural/lessac", "LESSAC", "NEURAL EN-US", "en-us", ""},
        {"neural/zh-voice", "A VOICE (ZH)", "NEURAL ZH", "zh", ""},
        {"neural/ljspeech", "LJSPEECH", "NEURAL EN-GB", "en-gb", ""},
        {"silver", "SILVER", "CLASSIC", "", ""},
        {"neural/es-davefx", "DAVEFX", "NEURAL ES", "es", ""},
        {"adam", "ADAM", "CLASSIC", "", ""},
        {"neural/amy", "AMY", "NEURAL EN-US", "en-us", ""},
    };
    pun::ui::order_voices(voices, languages);
    std::vector<std::string> ids;
    for (const auto& v : voices) {
        ids.push_back(v.id);
    }
    CHECK(ids == std::vector<std::string>{"adam", "silver", "whisper",                 // CLASSIC, by name
                                          "neural/amy", "neural/lessac",               // ENGLISH (AMERICA)
                                          "neural/tsukuyomi-en",                       //   greyed, in its place
                                          "neural/ljspeech",                           // ENGLISH (GREAT BRITAIN)
                                          "neural/ja-tsukuyomi",                       // JAPANESE
                                          "neural/es-davefx",                          // SPANISH (SPAIN)
                                          "neural/zh-voice"});                         // ZH
    // The greyed one is still greyed; nothing else changed.
    CHECK(voices[5].unavailable == "NEEDS ENGLISH DATA");
    CHECK(voices[5].name == "TSUKUYOMI CHAN (EN)");
    // Again: the same.
    auto again = voices;
    pun::ui::order_voices(again, languages);
    CHECK(again == voices);
    // No languages to name them by: by their ids, EN-GB before EN-US.
    pun::ui::order_voices(again, {});
    CHECK(again[3].id == "neural/ljspeech");
    CHECK(again[4].id == "neural/amy");
    CHECK(again[7].id == "neural/es-davefx");
    std::vector<PickItem> none;
    pun::ui::order_voices(none, languages);
    CHECK(none.empty());
}

TEST_CASE("speech panel: a list opens at the chosen one, is searched and paged; next goes round", "[speech]")
{
    std::vector<PickItem> items;
    for (int i = 0; i < 23; ++i) {
        items.push_back({"id" + std::to_string(i), "NAME " + std::to_string(i), ""});
    }
    items.push_back({"ja", "JAPANESE", "JA"});
    PickList l;
    l.set_cells(10);
    l.open(items, "ja");
    CHECK(l.pages() == 3);
    CHECK(l.page() == 2);
    CHECK(l.at(3)->id == "ja");
    CHECK(l.at(4) == nullptr);
    l.turn(-9);
    CHECK(l.page() == 0);
    CHECK(l.at(0)->id == "id0");
    l.search("japa");
    CHECK(l.found() == 1);
    CHECK(l.pages() == 1);
    CHECK(l.at(0)->id == "ja");
    l.search("zzz");
    CHECK(l.found() == 0);
    CHECK(l.at(0) == nullptr);
    CHECK(next_item(items, "id0")->id == "id1");
    CHECK(next_item(items, "ja")->id == "id0");
    CHECK(next_item(items, "nothing")->id == "id0");
    CHECK(next_item({}, "x") == nullptr);
    CHECK(item_name(items, "ja") == "JAPANESE");
    CHECK(item_name(items, "gone") == "gone");
    for (const Rect area : {Rect{0, 0, 940, 352}, Rect{0, 0, 1420, 632}}) {
        const auto p = layout_pick_list(area);
        CHECK(p.cells.size() >= 24);
        CHECK(p.search.w >= 200);
        for (const auto& c : p.cells) {
            CHECK(c.h >= 44);
            CHECK(c.right() <= area.right());
            CHECK(c.bottom() <= area.bottom());
        }
    }
}

TEST_CASE("speech panel: the sound before comes back once; an empty one isn't kept", "[speech]")
{
    SoundsBefore before;
    const auto z = sample_zone();
    before.keep(3, SoundSlot::a, {});
    CHECK_FALSE(before.has(3, SoundSlot::a));
    before.keep(3, SoundSlot::a, pun::engine::sound_of(z, SoundSlot::a));
    CHECK(before.has(3, SoundSlot::a));
    CHECK_FALSE(before.has(3, SoundSlot::b));
    CHECK_FALSE(before.has(2, SoundSlot::a));
    const auto s = before.take(3, SoundSlot::a);
    REQUIRE(s);
    CHECK(s->sample == z.sample);
    CHECK(s->shape == z.shape);
    CHECK_FALSE(before.take(3, SoundSlot::a));
    before.keep(max_tracks, SoundSlot::a, pun::engine::sound_of(z, SoundSlot::a)); // no such track
    CHECK_FALSE(before.has(max_tracks, SoundSlot::a));
}

TEST_CASE("speech panel: words are made one at a time on a thread; a failure isn't tried again until another set",
          "[speech]")
{
    const SpeechRequest good{"classic", "en-us", 175, "one"};
    const SpeechRequest bad{"gone", "en-us", 175, "two"};
    std::vector<SpeechRequest> wanted{good, bad};
    std::atomic<int> calls{0};
    const auto here = std::this_thread::get_id();
    std::atomic<bool> other_thread{true};
    SpeechWork work([&](const SpeechRequest& q) {
        ++calls;
        other_thread = other_thread && std::this_thread::get_id() != here;
        return q.voice == "gone" ? SpeechWork::Result{nullptr, "no voice \"gone\""}
                                 : SpeechWork::Result{pun::test::tone_speech(1), ""};
    });
    int added = 0;
    double now = 0.0;
    const auto missing = [&] { return wanted; };
    const auto add = [&](const SpeechRequest& q, const std::shared_ptr<const pun::engine::SpeechAudio>& s) {
        CHECK(q == good);
        CHECK(s != nullptr);
        ++added;
        std::erase(wanted, q);
    };
    work.update(now, missing, add);
    CHECK(work.wait_of(good) == SpeechWait::making);
    CHECK(work.wait_of(bad) == SpeechWait::waiting);
    CHECK(work.behind() == 2);
    REQUIRE(work_until(work, now, missing, add, [&] { return work.wait_of(bad) == SpeechWait::failed; }));
    CHECK(added == 1);
    CHECK(work.error_of(bad) == "no voice \"gone\"");
    CHECK(work.error_of(good).empty());
    for (int i = 0; i < 20; ++i) {
        work.update(now += 100.0, missing, add);
    }
    CHECK(calls == 2);
    CHECK(work.behind() == 0);
    work.forget();
    REQUIRE(work_until(work, now, missing, add, [&] { return calls == 3; }));
    CHECK(other_thread);
}

TEST_CASE("speech panel: closed while words are made: it waits for them and gives nothing back", "[speech]")
{
    std::promise<void> started;
    std::atomic<bool> finished{false};
    {
        SpeechWork work([&](const SpeechRequest&) {
            started.set_value();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            finished = true;
            return SpeechWork::Result{pun::test::tone_speech(1), ""};
        });
        work.update(0.0, [] { return std::vector<SpeechRequest>{{"classic", "en-us", 175, "one"}}; },
                    [](const auto&, const auto&) { FAIL("added after closing"); });
        started.get_future().wait();
    }
    CHECK(finished);
    // Without a renderer nothing is tried, and the panel says so.
    SpeechWork none;
    none.update(0.0, [] { return std::vector<SpeechRequest>{{"classic", "en-us", 175, "one"}}; },
                [](const auto&, const auto&) { FAIL("made from nothing"); });
    CHECK_FALSE(none.can_render());
    CHECK(none.wait_of({"classic", "en-us", 175, "one"}) == SpeechWait::cannot);
}

TEST_CASE("speech panel: a track's SPEECH in the model: made, edited, rendered once, a set with its renders asks for nothing",
          "[speech][model]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    model.update(0.0);
    REQUIRE(model.make_speech(0));
    CHECK(model.missing_speech().empty()); // no words yet
    const auto text = [&](const std::string& t) {
        return model.edit_speech(0, SoundSlot::a, [&](SpeechSettings& s) { s.text = t; });
    };
    CHECK(text("one two"));
    CHECK_FALSE(text("one two")); // the same: nothing is published
    auto missing = model.missing_speech();
    REQUIRE(missing.size() == 1);
    CHECK(missing[0].text == "one two");
    model.add_speech(missing[0], pun::test::tone_speech(2));
    CHECK(model.missing_speech().empty());
    CHECK(engine.track_zone(0)->speech->render_of("one two") != nullptr);
    CHECK_FALSE(model.edit_speech(0, SoundSlot::b, [](SpeechSettings& s) { s.text = "no"; }));

    // Opened with its renders: nothing to make; without them: asked for.
    const auto reopen = [](const SamplerZone& zone) {
        pun::engine::Engine other;
        other.prepare(48000.0, 256);
        ViewModel opened(other, [&](const pun::engine::Command& c) { return other.push_command(c); });
        opened.update(0.0);
        REQUIRE(opened.publish_zone(0, zone));
        return opened.missing_speech().size();
    };
    auto zone = *engine.track_zone(0);
    CHECK(reopen(zone) == 0);
    zone.speech = SpeechSound::make(zone.speech->settings());
    CHECK(reopen(zone) == 1);
}

TEST_CASE("speech panel: the pitch movement is in the model, mappable, on the panel", "[speech][shape]")
{
    // Issue #413: VIBRATO, VIB RATE, VIB DELAY, DRIFT, SCOOP; placed by issue #421.
    ShapeCtlContext c;
    const auto z = speech_zone(SpeechMode::tune, false);
    CHECK(set_shape_value(z, ShapeCtl::speech_vibrato, 35.0f, c).speech_controls.vibrato == 35.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_vibrato, 500.0f, c).speech_controls.vibrato == SpeechControls::max_vibrato);
    CHECK(set_shape_value(z, ShapeCtl::speech_vib_rate, 6.5f, c).speech_controls.vib_rate == 6.5);
    CHECK(set_shape_value(z, ShapeCtl::speech_vib_rate, 1.0f, c).speech_controls.vib_rate == SpeechControls::min_vib_rate);
    CHECK(set_shape_value(z, ShapeCtl::speech_vib_delay, 400.0f, c).speech_controls.vib_delay_ms == 400.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_drift, 30.0f, c).speech_controls.drift == SpeechControls::max_drift);
    CHECK(set_shape_value(z, ShapeCtl::speech_scoop, 50.0f, c).speech_controls.scoop_ms == 50.0);
    // Not SPEECH: nothing.
    CHECK(set_shape_value(SamplerZone{}, ShapeCtl::speech_vibrato, 35.0f, c).speech_controls.vibrato == 0.0);
    // Read back, dimmed in ROBOT; the defaults; MIDI learn's names.
    auto moved = set_shape_value(z, ShapeCtl::speech_scoop, 80.0f, c);
    const auto s = states_of(moved);
    CHECK(s[idx(ShapeCtl::speech_scoop)].value == 80.0f);
    CHECK(s[idx(ShapeCtl::speech_vib_rate)].value == 5.5f);
    CHECK(s[idx(ShapeCtl::speech_vib_delay)].value == 250.0f);
    CHECK_FALSE(s[idx(ShapeCtl::speech_vibrato)].dim);
    CHECK(states_of(speech_zone(SpeechMode::robot, false))[idx(ShapeCtl::speech_vibrato)].dim);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_vibrato).def == 0.0f);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_vib_rate).def == 5.5f);
    CHECK(shape_action_name(ShapeCtl::speech_vibrato) == "shape_speech_vibrato");
    CHECK(shape_action_name(ShapeCtl::speech_scoop) == "shape_speech_scoop");
    for (const auto ctl : {ShapeCtl::speech_vibrato, ShapeCtl::speech_vib_rate, ShapeCtl::speech_vib_delay,
                           ShapeCtl::speech_drift, ShapeCtl::speech_scoop}) {
        CHECK(shape_ctl_in_view(ctl, EnvView::amp, shape_sound_view(z, SoundSlot::a, {}, false)));
        CHECK_FALSE(shape_ctl_in_view(ctl, EnvView::amp, shape_sound_view(sample_zone(), SoundSlot::a, {}, false)));
    }
}

TEST_CASE("speech panel: a voice's pitch range from its speaking pitch, in its cell and on the VOICE button",
          "[speech]")
{
    // Issue #407 (ADR 0433 decision 16, ADR 0434 decision 9).
    CHECK(pitch_range(100.4) == "LOW");     // CLASSIC, the plain voice
    CHECK(pitch_range(139.9) == "LOW");
    CHECK(pitch_range(pitch_low_below) == "MID");
    CHECK(pitch_range(169.9) == "MID");
    CHECK(pitch_range(pitch_high_from) == "HIGH");
    CHECK(pitch_range(173.5) == "HIGH");    // CLASSIC Amber
    CHECK(pitch_range(0.0).empty());        // the whisper; a pack that didn't measure it
    CHECK(pitch_range(-1.0).empty());
    CHECK(pitch_range(std::numeric_limits<double>::quiet_NaN()).empty());

    const std::vector<PickItem> voices{{"classic/silver", "SILVER", "CLASSIC", "", "", "HIGH"},
                                       {"classic/hush", "HUSH", "CLASSIC", "", "", ""},
                                       {"neural/ryan", "RYAN NC", "NEURAL EN-US", "en-us", "", "LOW"}};
    CHECK(pick_detail(voices[0]) == "CLASSIC \xc2\xb7 HIGH");
    CHECK(pick_detail(voices[1]) == "CLASSIC");
    CHECK(pick_detail(voices[2]) == "NEURAL EN-US \xc2\xb7 LOW");
    CHECK(pick_detail({"x", "X", "", "", "", "MID"}) == "MID");
    CHECK(pick_detail({"en-us", "ENGLISH", "EN-US"}) == "EN-US"); // a language: as before
    CHECK(voice_button_text(voices, "classic/silver") == "SILVER \xc2\xb7 HIGH");
    CHECK(voice_button_text(voices, "classic/hush") == "HUSH");
    CHECK(voice_button_text(voices, "neural/ryan") == "RYAN NC \xc2\xb7 LOW");
    CHECK(voice_button_text(voices, "neural/gone") == "neural/gone"); // not here: its id, as item_name
}

TEST_CASE("speech panel: DIRECTION is lit for SPEECH and toggles FWD / REV; the tape stays dimmed", "[speech][shape][direction]")
{
    // Issue #408 (ADR 0433, 0434): SPEECH plays REV; P-P isn't one of its
    // ways, so a tap after REV comes back to FWD.
    using pun::engine::PlayDirection;
    ShapeCtlContext c;
    for (const auto mode : {SpeechMode::tune, SpeechMode::robot}) {
        for (const bool b : {false, true}) {
            CAPTURE(static_cast<int>(mode), b);
            const auto z = speech_zone(mode, b);
            auto s = states_of(z);
            CHECK(s[idx(ShapeCtl::direction)].reason.empty());
            CHECK_FALSE(s[idx(ShapeCtl::direction)].dim);
            CHECK(s[idx(ShapeCtl::direction)].struck.empty());
            CHECK(s[idx(ShapeCtl::direction)].index == 0);
            if (!b) {
                CHECK(s[idx(ShapeCtl::tape_on)].dim);
                CHECK(s[idx(ShapeCtl::tape_length)].dim);
            }
            // A tap: FWD, REV, FWD.
            auto rev = set_shape_choice(z, ShapeCtl::direction, next_choice(0, 3), c);
            CHECK(rev.direction == PlayDirection::reverse);
            CHECK(states_of(rev)[idx(ShapeCtl::direction)].index == 1);
            const auto fwd = set_shape_choice(rev, ShapeCtl::direction, next_choice(1, 3), c);
            CHECK(fwd.direction == PlayDirection::forward);
        }
    }
    // B SPEECH under an oscillator A: lit when B is edited; A, the
    // oscillator, has nothing to turn (each sound its own, issue #442).
    const auto osc_a = with_speech(with_osc(SamplerZone{}, SoundSlot::a), SoundSlot::b);
    CHECK(states_of(osc_a, SoundSlot::b)[idx(ShapeCtl::direction)].reason.empty());
    CHECK(states_of(osc_a, SoundSlot::a)[idx(ShapeCtl::direction)].reason == "OSC");
    // P-P set for a sample, then SPEECH: it plays forward, and says so.
    auto pp = speech_zone(SpeechMode::tune, false);
    pp.direction = PlayDirection::ping_pong;
    CHECK(states_of(pp)[idx(ShapeCtl::direction)].struck == "FWD IN SPEECH");
    // A sample keeps its three.
    CHECK(set_shape_choice(sample_zone(), ShapeCtl::direction, 2, {}).direction == PlayDirection::ping_pong);
    // Every sound an oscillator: still nothing to turn.
    CHECK(states_of(with_osc(SamplerZone{}, SoundSlot::a))[idx(ShapeCtl::direction)].reason == "OSC");
}

TEST_CASE("speech panel: BRIGHT and BREATH are in the model, mappable, on the panel", "[speech][shape]")
{
    // Issue #417: VOICE COLOUR's two, 0-100 %; placed by issue #421.
    ShapeCtlContext c;
    const auto z = speech_zone(SpeechMode::tune, false);
    CHECK(set_shape_value(z, ShapeCtl::speech_bright, 60.0f, c).speech_controls.bright == 0.6);
    CHECK(set_shape_value(z, ShapeCtl::speech_breath, 150.0f, c).speech_controls.breath == 1.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_breath, -5.0f, c).speech_controls.breath == 0.0);
    CHECK(set_shape_value(SamplerZone{}, ShapeCtl::speech_bright, 50.0f, c).speech_controls.bright == 0.0);
    const auto s = states_of(set_shape_value(z, ShapeCtl::speech_breath, 40.0f, c));
    CHECK(s[idx(ShapeCtl::speech_breath)].value == 40.0f);
    CHECK(s[idx(ShapeCtl::speech_bright)].value == 0.0f);
    CHECK_FALSE(s[idx(ShapeCtl::speech_bright)].dim);
    CHECK(states_of(speech_zone(SpeechMode::robot, false))[idx(ShapeCtl::speech_bright)].dim);
    CHECK(states_of(speech_zone(SpeechMode::robot, false))[idx(ShapeCtl::speech_breath)].dim);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_bright).def == 0.0f);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_breath).max == 100.0f);
    CHECK(shape_action_name(ShapeCtl::speech_bright) == "shape_speech_bright");
    CHECK(shape_action_name(ShapeCtl::speech_breath) == "shape_speech_breath");
    for (const auto ctl : {ShapeCtl::speech_bright, ShapeCtl::speech_breath}) {
        CHECK(shape_ctl_in_view(ctl, EnvView::amp, shape_sound_view(z, SoundSlot::a, {}, false)));
    }
}

TEST_CASE("speech panel: WORDS and DIRECTION are modulation targets on a SPEECH sound, learnable as a press",
          "[speech][shape][modulation]")
{
    namespace e = pun::engine;
    // Issue #423 (ADR 0434): learned, a press steps WORDS (SYLLABLES, PHRASE,
    // PHRASE LOOP) and toggles DIRECTION (the press after REV is P-P, which a
    // SPEECH sound reads as FWD).
    for (const auto& [ctl, name] : {std::pair{ShapeCtl::speech_words, "shape_speech_words"},
                                   std::pair{ShapeCtl::direction, "shape_direction"}}) {
        INFO(name);
        CHECK(shape_action_name(ctl) == name);
        const auto a = parse_shape_action(name);
        REQUIRE(a.has_value());
        CHECK(a->ctl == ctl);
        CHECK(shape_ctl_spec(ctl).kind == CtlKind::choice);
    }
    ShapeCtlContext c;
    const auto z = speech_zone(SpeechMode::tune, false);
    auto w = z;
    for (const auto want : {SpeechWords::phrase, SpeechWords::phrase_loop, SpeechWords::syllables}) {
        const int next = next_choice(static_cast<int>(w.speech->settings().words), 3);
        w = set_shape_choice(w, ShapeCtl::speech_words, next, c);
        CHECK(w.speech->settings().words == want);
    }
    auto d = z;
    for (const auto want : {e::PlayDirection::reverse, e::PlayDirection::forward, e::PlayDirection::reverse}) {
        d = set_shape_choice(d, ShapeCtl::direction, next_choice(static_cast<int>(d.direction), 3), c);
        CHECK(d.direction == want);
    }

    // Targets on the selected track's SPEECH sound; on a sample sound not.
    e::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const e::Command& cmd) { return engine.push_command(cmd); });
    model.update(0.0);
    CHECK_FALSE(mod_target_of(model, "shape_speech_words").has_value());
    CHECK_FALSE(mod_target_of(model, "shape_direction").has_value());
    REQUIRE(model.make_speech(0));
    model.update(0.0);
    CHECK(mod_target_of(model, "shape_speech_words") == e::sound_address(0, e::SoundParam::speech_words));
    CHECK(mod_target_of(model, "shape_direction") == e::sound_address(0, e::SoundParam::speech_direction));
    CHECK(mod_target_of(model, "shape_speech_mode") == std::nullopt);

    // Names and values: the part the position lands in.
    const auto words = e::sound_address(0, e::SoundParam::speech_words);
    const auto direction = e::sound_address(0, e::SoundParam::speech_direction);
    CHECK(mod_target_name(words, 0) == "T01 WORDS");
    CHECK(mod_target_name(direction, 0) == "T01 DIRECTION");
    CHECK(mod_target_value_text(words, 0, 1.0f / 6.0f) == "SYLLABLES");
    CHECK(mod_target_value_text(words, 0, 0.5f) == "PHRASE");
    CHECK(mod_target_value_text(words, 0, 0.9f) == "PHRASE LOOP");
    CHECK(mod_target_value_text(direction, 0, 0.25f) == "FWD");
    CHECK(mod_target_value_text(direction, 0, 0.75f) == "REV");
    CHECK(mod_range_unit_text(words, 0, 1.0f / 6.0f, {0.0f, 0.3f}) == "0 .. PHRASE");
    CHECK(mod_range_unit_text(words, 0, 1.0f / 6.0f, {-0.2f, 0.6f}) == "SYLLABLES .. PHRASE LOOP");
    CHECK(mod_range_unit_text(direction, 0, 0.25f, {-0.5f, 0.5f}) == "FWD .. REV");

    // The tile, modulated, writes the choice the next note takes (`length`,
    // the tile's index); its brackets stand on the parts reached.
    ValueSpec tile;
    tile.min = 0.0f;
    tile.max = 2.0f;
    tile.decimals = 0;
    ViewModel::ModulatorsView view;
    view.sounding[0] = true;
    e::ModAssignmentReadout r;
    r.target = r.resolved = words;
    r.active = true;
    r.base = 1.0f / 6.0f;
    r.lo = 1.0f / 6.0f;
    r.hi = 0.9f;
    r.value = 0.55f;
    view.readouts.push_back(r);
    auto b = mod_brackets_of(view, words, tile);
    REQUIRE(b.length.has_value());
    CHECK(*b.length == 1); // PHRASE
    REQUIRE(b.shown.size() == 1);
    CHECK(b.shown[0].span.lo == 0.0f);
    CHECK(b.shown[0].span.hi == 1.0f);
    r.target = r.resolved = direction;
    r.base = 0.25f;
    r.lo = 0.25f;
    r.hi = 0.75f;
    r.value = 0.6f;
    view.readouts = {r};
    b = mod_brackets_of(view, direction, tile);
    REQUIRE(b.length.has_value());
    CHECK(*b.length == 1); // REV
    CHECK(b.shown[0].span.lo == 0.0f);
    CHECK(b.shown[0].span.hi == 0.5f); // REV of FWD, REV, P-P
}

TEST_CASE("speech panel: EARLY is in the model, mappable, dimmed in ROBOT, on the panel", "[speech][shape]")
{
    // Issue #416: VOICE COLOUR's EARLY, 0-100 %; placed by issue #421.
    ShapeCtlContext c;
    const auto z = speech_zone(SpeechMode::tune, false);
    CHECK(set_shape_value(z, ShapeCtl::speech_early, 60.0f, c).speech_controls.early == 0.6);
    CHECK(set_shape_value(z, ShapeCtl::speech_early, 150.0f, c).speech_controls.early == 1.0);
    CHECK(set_shape_value(z, ShapeCtl::speech_early, -5.0f, c).speech_controls.early == 0.0);
    CHECK(set_shape_value(SamplerZone{}, ShapeCtl::speech_early, 50.0f, c).speech_controls.early == 0.0);
    const auto s = states_of(set_shape_value(z, ShapeCtl::speech_early, 40.0f, c));
    CHECK(s[idx(ShapeCtl::speech_early)].value == 40.0f);
    CHECK_FALSE(s[idx(ShapeCtl::speech_early)].dim);
    CHECK(states_of(speech_zone(SpeechMode::robot, false))[idx(ShapeCtl::speech_early)].dim);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_early).def == 0.0f);
    CHECK(shape_ctl_value_spec(ShapeCtl::speech_early).max == 100.0f);
    CHECK(shape_action_name(ShapeCtl::speech_early) == "shape_speech_early");
    CHECK(shape_ctl_in_view(ShapeCtl::speech_early, EnvView::amp, shape_sound_view(z, SoundSlot::a, {}, false)));
}

TEST_CASE("speech panel: the demo states world and speechvoices", "[speech][shape]")
{
    // Issue #431 (ADR 0402, the manual's pictures): "world", the SPEECH demo
    // in MODE WORLD; "speechvoices", it in TUNE with A's VOICE list open.
    const auto world = parse_shape_demo("world");
    REQUIRE(world);
    CHECK(world->speech);
    CHECK(world->world);
    CHECK_FALSE(world->speech_voices);
    const auto wz = demo_shape_zone(*world, 48000.0);
    REQUIRE(wz.speech);
    CHECK(wz.speech->settings().mode == SpeechMode::world);
    const auto voices = parse_shape_demo("speechvoices");
    REQUIRE(voices);
    CHECK(voices->speech_voices);
    CHECK_FALSE(voices->speech_list);
    const auto vz = demo_shape_zone(*voices, 48000.0);
    REQUIRE(vz.speech);
    CHECK(vz.speech->settings().mode == SpeechMode::tune);
    CHECK(demo_shape_zone(*parse_shape_demo("speech"), 48000.0).speech->settings().mode == SpeechMode::tune);
}
