// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// ABOUT... (issue #401, ADR 0421) in a headless window: it opens on ABOUT
// with the build and what runs (read when shown); COPY puts BUILD and
// RUNNING on the clipboard, the link keys open their URLs; VOICES lists the
// installed voices (read when shown), or one line and GET VOICES..., which
// closes the panel and opens GET VOICES; the licence tabs have no keys; at
// 1280x720 the five tabs, DONE and the keys fit, big enough to hit.

#include "BuildInfo.h"
#include "LicencePanel.h"
#include "Theme.h"

#include "support/headless_window.hpp"

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <string>
#include <vector>

using pun::app::LicencePanel;

namespace u = pun::ui;

TEST_CASE("about panel: the build info is filled in", "[ui][about]")
{
    const auto b = pun::app::build_info();
    CHECK_FALSE(b.version.empty());
    CHECK(b.date.size() == 10); // YYYY-MM-DD
    CHECK_FALSE(b.commit.empty()); // a hash, or "unknown" without git
    CHECK_FALSE(b.platform.empty());
    CHECK(b.platform.find("unknown") == std::string::npos);
    CHECK_FALSE(b.preset.empty());
}

TEST_CASE("about panel ui: ABOUT, COPY, the links, VOICES and GET VOICES..., the licence tabs, 1280x720",
          "[ui][about]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    pun::test::HeadlessWindow window;
    LicencePanel panel;
    int closed = 0;
    int get_voices = 0;
    int running_reads = 0;
    std::vector<std::string> urls;
    std::string copied;
    std::vector<u::VoiceCredit> voices;
    panel.on_close = [&] { ++closed; };
    panel.on_open_url = [&](const std::string& url) { urls.push_back(url); };
    panel.on_copy = [&](const std::string& text) { copied = text; };
    panel.on_get_voices = [&] { ++get_voices; };
    u::RunningInfo running;
    running.os = "Windows 11";
    running.driver = "ASIO";
    running.output_device = "Test Interface";
    running.sample_rate = 48000.0;
    running.block_size = 128;
    running.midi_inputs = {"Test Keys"};
    panel.running_info = [&] {
        ++running_reads;
        return running;
    };
    panel.list_voices = [&] { return voices; };
    const u::BuildInfo build{"3.0.3", "2026-12-16", "28a8f07c1d2e", "Windows x64", "release"};
    panel.set_build(build);
    window.setSize(1920, 1032);
    panel.setBounds(window.getLocalBounds());
    window.addChildComponent(panel);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap = [&](juce::Rectangle<int> r) {
        REQUIRE_FALSE(r.isEmpty());
        const auto at = window.getLocalPoint(&panel, r.getCentre()).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 20);
    };
    const auto has_line = [&](const juce::String& s) {
        return std::find(panel.lines().begin(), panel.lines().end(), s) != panel.lines().end();
    };
    const auto paint = [&] {
        juce::Image image(juce::Image::RGB, panel.getWidth(), panel.getHeight(), true, juce::SoftwareImageType());
        juce::Graphics g(image);
        panel.paint(g);
    };

    // ABOUT: the legal notices, BUILD and RUNNING (read on opening), CREDITS, LINKS.
    panel.open();
    REQUIRE(panel.is_open());
    CHECK(panel.tab() == u::LicenceTab::about);
    CHECK(panel.header().title == "pun.ktu.red/3 3.0.3");
    CHECK(running_reads == 1);
    CHECK(panel.lines().front() == "Copyright (C) 2026 unreliable-mirrors");
    CHECK(has_line("BUILD"));
    CHECK(has_line("Commit:       28a8f07c1d2e"));
    CHECK(has_line("Audio device: Test Interface"));
    CHECK(has_line("MIDI inputs:  Test Keys"));
    CHECK(has_line("CREDITS"));
    CHECK(has_line("Made by unreliable-mirrors."));
    CHECK(has_line("LINKS"));
    paint();
    CHECK(panel.lines_drawn() > 10);

    // COPY: BUILD and RUNNING, read again (the device may have changed).
    running.block_size = 256;
    for (std::size_t i = 0; i < u::about_key_count; ++i) {
        CHECK(panel.key_bounds(static_cast<u::AboutKey>(i)).getHeight() >= 44);
    }
    CHECK_FALSE(panel.copied());
    tap(panel.key_bounds(u::AboutKey::copy));
    CHECK(copied == u::about_copy_text(build, running));
    CHECK(copied.find("Block size:   256 frames") != std::string::npos);
    CHECK(panel.copied());
    CHECK(panel.is_open());
    // The links.
    tap(panel.key_bounds(u::AboutKey::website));
    tap(panel.key_bounds(u::AboutKey::source));
    tap(panel.key_bounds(u::AboutKey::discussions));
    tap(panel.key_bounds(u::AboutKey::itch));
    REQUIRE(urls.size() == 4);
    CHECK(urls[0] == u::website_url);
    CHECK(urls[1] == u::licence_source_url);
    CHECK(urls[2] == u::discussions_url);
    CHECK(urls[3] == u::itch_url);
    CHECK(panel.get_voices_bounds().isEmpty());

    // VOICES, none installed: one line, GET VOICES... closes and opens it.
    tap(panel.tab_bounds(u::LicenceTab::voices));
    CHECK(panel.tab() == u::LicenceTab::voices);
    CHECK_FALSE(panel.copied());
    CHECK(panel.voice_count() == 0);
    CHECK(panel.lines().front() == juce::String(std::string(u::no_voices_text)));
    CHECK(panel.key_bounds(u::AboutKey::copy).isEmpty());
    CHECK(panel.get_voices_bounds().getHeight() >= 44);
    paint();
    tap(panel.get_voices_bounds());
    CHECK_FALSE(panel.is_open());
    CHECK(closed == 1);
    CHECK(get_voices == 1);

    // Installed voices, read when the tab is shown: a block each.
    voices = u::demo_voice_credits();
    panel.open(u::LicenceTab::voices);
    CHECK(panel.voice_count() == voices.size());
    CHECK(has_line("AURORA"));
    CHECK(has_line("  Credit:     Meridian voice by the Example Choir (CC BY 4.0)"));
    CHECK(has_line("EXAMPLE-CHORUS-MEDIUM (120 SPEAKERS)"));

    // The licence tabs: their texts, no keys, the list down to the box.
    tap(panel.tab_bounds(u::LicenceTab::notices));
    CHECK(panel.tab() == u::LicenceTab::notices);
    CHECK(panel.lines().front() == "THIRD-PARTY NOTICES");
    CHECK(panel.key_bounds(u::AboutKey::copy).isEmpty());
    CHECK(panel.get_voices_bounds().isEmpty());
    CHECK(panel.list_bounds().getBottom() > panel.box_bounds().getBottom() - 20);

    // At 1280x720 (the frame under the bar): everything fits, no overlaps.
    window.setSize(1280, 672);
    panel.setBounds(window.getLocalBounds());
    panel.open(u::LicenceTab::about);
    const auto box = panel.box_bounds();
    std::vector<juce::Rectangle<int>> targets{panel.done_bounds()};
    for (std::size_t i = 0; i < u::licence_tab_count; ++i) {
        targets.push_back(panel.tab_bounds(static_cast<u::LicenceTab>(i)));
    }
    for (std::size_t i = 0; i < u::about_key_count; ++i) {
        targets.push_back(panel.key_bounds(static_cast<u::AboutKey>(i)));
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
        CHECK(box.contains(targets[i]));
        CHECK(targets[i].getHeight() >= 44);
        CHECK(targets[i].getWidth() >= 120);
        CHECK_FALSE(targets[i].intersects(panel.list_bounds()));
        for (std::size_t j = i + 1; j < targets.size(); ++j) {
            CHECK_FALSE(targets[i].intersects(targets[j]));
        }
    }
    CHECK(panel.list_bounds().getHeight() >= 8 * LicencePanel::line_h);
    for (const auto& line : panel.lines()) {
        CHECK(static_cast<std::size_t>(line.length()) <= panel.columns());
    }
    paint();
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(panel.is_open());
}

namespace {

// The characters of `s` drawn in `font` (with its fallbacks) as the missing
// glyph (glyph 0, .notdef: a box, or nothing in OCR A, which JUCE then calls
// whitespace), the real spaces aside.
std::vector<juce::juce_wchar> missing_glyphs(const juce::Font& font, const juce::String& s)
{
    juce::GlyphArrangement a;
    a.addLineOfText(font, s, 0.0f, 0.0f);
    std::vector<juce::juce_wchar> missing;
    for (int i = 0; i < a.getNumGlyphs(); ++i) {
        const auto& g = a.getGlyph(i);
        if (g.getGlyphIndex() == 0 && !juce::CharacterFunctions::isWhitespace(g.getCharacter())) {
            missing.push_back(g.getCharacter());
        }
    }
    return missing;
}

} // namespace

TEST_CASE("about panel ui: VOICES draws Japanese and the copyright sign as written, LICENCE TEXTS (issue #403)",
          "[ui][about]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    const auto font = pun::app::theme::font(LicencePanel::text_size);
    const auto kana = juce::String::fromUTF8("\xe3\x81\xa4"); // tsu
    // The UI font (OCR A) lacks both: they come from a fallback, never a box.
    const auto tsukuyomi = juce::String::fromUTF8(u::demo_voice_credits()[0].credit.c_str());
#if JUCE_LINUX
    // What Linux has depends on its installed fonts: CI's Ubuntu runner has a
    // fallback for some kana and not others. Checked only where one draws all.
    const auto has_japanese = missing_glyphs(font, tsukuyomi).empty();
#else
    const auto has_japanese = font.findSuitableFontForText(kana).getTypefacePtr() != font.getTypefacePtr();
#endif
    const auto miko = juce::String::fromUTF8(u::demo_voice_credits()[1].credit.c_str());
    CHECK(tsukuyomi.contains(kana));
    CHECK(miko.startsWithChar(0xa9));
    // The check sees a box: OCR A alone, no fallback, has no kana.
    auto alone = font;
    alone.setFallbackEnabled(false);
    alone.setPreferredFallbackFamilies({});
    CHECK(missing_glyphs(alone, tsukuyomi).size() == 7);
    CHECK(missing_glyphs(alone, miko).size() == 1); // nor the copyright sign
    CHECK(missing_glyphs(font, miko).empty());
    if (has_japanese) {
        CHECK(missing_glyphs(font, tsukuyomi).empty());
    } else {
#if JUCE_LINUX
        WARN("no font installed draws all of the Japanese credit: not checked");
#else
        FAIL("no fallback font draws Japanese");
#endif
    }

    pun::test::HeadlessWindow window;
    LicencePanel panel;
    const auto voices = u::demo_voice_credits();
    panel.list_voices = [&] { return voices; };
    window.setSize(1280, 672);
    panel.setBounds(window.getLocalBounds());
    window.addChildComponent(panel);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap = [&](juce::Rectangle<int> r) {
        REQUIRE_FALSE(r.isEmpty());
        const auto at = window.getLocalPoint(&panel, r.getCentre()).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 20);
    };
    const auto has_line = [&](const juce::String& s) {
        return std::find(panel.lines().begin(), panel.lines().end(), s) != panel.lines().end();
    };

    // The list: the credits as written, the links, the conditions' key.
    panel.open(u::LicenceTab::voices);
    CHECK(has_line("TSUKUYOMI CHAN"));
    CHECK(has_line("  Credit:     " + tsukuyomi));
    CHECK(has_line("  Credit:     " + miko));
    CHECK(has_line(juce::String("  Link:       ") + voices[0].source));
    for (const auto& line : panel.lines()) {
        if (has_japanese) {
            CHECK(missing_glyphs(font, line).empty());
        }
    }
    const auto get = panel.get_voices_bounds();
    const auto texts = panel.texts_key_bounds();
    CHECK(texts.getHeight() >= 44);
    CHECK(texts.getWidth() >= 120);
    CHECK_FALSE(texts.intersects(get));
    CHECK_FALSE(texts.intersects(panel.list_bounds()));
    CHECK(panel.box_bounds().contains(texts));
    CHECK_FALSE(panel.showing_licence_texts());

    // LICENCE TEXTS: each voice's full text, its conditions; VOICE LIST back.
    tap(texts);
    CHECK(panel.showing_licence_texts());
    CHECK(panel.is_open());
    CHECK(panel.scroll() == 0);
    CHECK(has_line("==== TSUKUYOMI CHAN ===="));
    CHECK(has_line("- Do not publish intense content without zoning."));
    CHECK(has_line("Attribution: " + tsukuyomi));
    for (const auto& line : panel.lines()) {
        CHECK(line.length() <= static_cast<int>(panel.columns()));
    }
    {
        juce::Image image(juce::Image::RGB, panel.getWidth(), panel.getHeight(), true, juce::SoftwareImageType());
        juce::Graphics g(image);
        panel.paint(g);
        CHECK(panel.lines_drawn() > 5);
    }
    tap(panel.texts_key_bounds());
    CHECK_FALSE(panel.showing_licence_texts());
    CHECK(has_line("  Credit:     " + miko));
    // Another tab and back: the list again.
    tap(texts);
    CHECK(panel.showing_licence_texts());
    tap(panel.tab_bounds(u::LicenceTab::about));
    CHECK(panel.texts_key_bounds().isEmpty());
    tap(panel.tab_bounds(u::LicenceTab::voices));
    CHECK_FALSE(panel.showing_licence_texts());
}
