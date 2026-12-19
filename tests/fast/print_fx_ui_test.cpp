// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PRINT FX in the MIDI FX row (issue #446, ADR 0469), through a real
// window's peer, the view model and the engine: PRINT after + ADD (in its
// place with 4 effects), never narrower than tall; hidden with no clip,
// under BYPASS, with no printable effect ON (GLIDE alone, or all OFF); two
// steps (a tap arms it, the check confirms; the cross cancels); the print
// shown in the clip bar, named "<name> PRINT", its effects OFF, GLIDE left
// ON; the original kept in the clip library; the clip bar's UNDO taking it
// back (the original shown, the effects ON); the learned midifx_print (a
// press arms, the next confirms). The model's layout and action names too.

#include "MidiFxRow.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <vector>

using pun::app::MidiFxRowComponent;
using pun::engine::MidiFxType;
namespace e = pun::engine;
namespace mfx = pun::ui::midi_fx_row;

namespace {

void render(e::Engine& engine, int blocks)
{
    std::vector<float> left(512);
    std::vector<float> right(512);
    float* outputs[] = {left.data(), right.data()};
    for (int i = 0; i < blocks; ++i) {
        engine.render(outputs, 2, 512);
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
    }
}

e::ClipContents riff()
{
    e::ClipContents c;
    c.name = "RIFF";
    c.beats = 4;
    for (const std::uint8_t p : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
        e::ClipNote n;
        n.pitch = p;
        n.start = 0;
        n.length = 4 * e::ticks_per_beat;
        c.notes.push_back(n);
    }
    return c;
}

} // namespace

TEST_CASE("midi fx row: PRINT's place after + ADD, its visibility, its action name", "[ui][midi_fx][print-fx]")
{
    const auto l = pun::ui::layout_midi_fx_row(1280, 2, true);
    REQUIRE_FALSE(l.add.empty());
    REQUIRE_FALSE(l.print.empty());
    CHECK(l.print.x > l.add.right());
    CHECK(l.print.w >= l.print.h); // never narrower than tall
    CHECK(pun::ui::layout_midi_fx_row(1280, 2, false).print.empty());
    const auto four = pun::ui::layout_midi_fx_row(1280, 4, true);
    CHECK(four.add.empty());
    REQUIRE_FALSE(four.print.empty());
    CHECK(four.print.x > four.tiles[3].right());
    CHECK(four.print.right() <= 1280);
    CHECK(four.print.w == mfx::print_w);

    e::MidiFxChainStatus chain;
    chain.slots[0].type = MidiFxType::glide;
    chain.slots[0].on = true;
    CHECK_FALSE(pun::ui::midi_fx_print_shown(chain, true)); // GLIDE isn't printed
    chain.slots[1].type = MidiFxType::arp;
    chain.slots[1].on = true;
    CHECK(pun::ui::midi_fx_print_shown(chain, true));
    CHECK_FALSE(pun::ui::midi_fx_print_shown(chain, false)); // no clip
    chain.bypass = true;
    CHECK_FALSE(pun::ui::midi_fx_print_shown(chain, true));
    chain.bypass = false;
    chain.slots[1].on = false;
    CHECK_FALSE(pun::ui::midi_fx_print_shown(chain, true)); // nothing printable ON

    pun::ui::MidiFxAction a;
    a.kind = pun::ui::MidiFxAction::Kind::print;
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_print");
    const auto parsed = pun::ui::parse_midi_fx_action("midifx_print");
    REQUIRE(parsed.has_value());
    CHECK(parsed->kind == pun::ui::MidiFxAction::Kind::print);
    CHECK_FALSE(parsed->track.has_value());
}

TEST_CASE("midi fx row ui: PRINT arms, prints into a new clip, keeps the original, UNDO takes it back",
          "[ui][midi_fx][print-fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });

    pun::platform::ClipLibrarySettings ls;
    ls.folder = pun::test::unique_temp_path("pun-print-fx-ui");
    ls.background = false;
    pun::platform::ClipLibrary library(ls);

    juce::Component window;
    MidiFxRowComponent row(model);
    row.set_library(&library);
    std::vector<juce::String> said;
    row.post_message = [&](const juce::String& text, pun::ui::MessageKind) { said.push_back(text); };
    window.setSize(1280, 72);
    row.setBounds(0, 0, 1280, 72);
    window.addAndMakeVisible(row);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        render(engine, 2);
        now += 20.0;
        row.tick(model.update(now), now);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap_at = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    auto& print = row.print_button();
    const auto left = [&] { return juce::Point<int>(print.getWidth() / 4, print.getHeight() / 2); };
    const auto right = [&] { return juce::Point<int>(print.getWidth() * 3 / 4, print.getHeight() / 2); };
    frame();

    // No effect, no clip: hidden. A GLIDE alone: still hidden.
    CHECK_FALSE(print.isVisible());
    REQUIRE(model.add_midi_fx(0, MidiFxType::glide));
    frame();
    CHECK_FALSE(print.isVisible());
    // A clip (launched, stopped: on the track at once): still nothing printable.
    const auto original = model.add_clip(riff());
    REQUIRE(original != e::no_clip);
    frame();
    REQUIRE(model.clip_bar().clip == original);
    CHECK_FALSE(print.isVisible());
    // An ARP: PRINT shows, after + ADD, its word, never narrower than tall.
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp));
    frame();
    REQUIRE(print.isVisible());
    CHECK(print.word() == "PRINT");
    CHECK(print.getWidth() >= print.getHeight());
    CHECK(print.getBounds() == juce::Rectangle<int>(row.row_layout().print.x, row.row_layout().print.y, row.row_layout().print.w,
                                                    row.row_layout().print.h));
    // BYPASS hides it; the ARP OFF hides it.
    REQUIRE(model.set_midi_fx_bypass(0, true));
    frame();
    CHECK_FALSE(print.isVisible());
    REQUIRE(model.set_midi_fx_bypass(0, false));
    REQUIRE(model.set_midi_fx_on(0, 1, false));
    frame();
    CHECK_FALSE(print.isVisible());
    REQUIRE(model.set_midi_fx_on(0, 1, true));
    frame();
    REQUIRE(print.isVisible());

    // A tap arms it; the cross cancels: nothing printed.
    tap_at(print, left());
    CHECK(print.state() == pun::ui::TwoStepDelete::State::armed);
    tap_at(print, left());
    CHECK(print.state() == pun::ui::TwoStepDelete::State::bin);
    CHECK(model.clip_bar().clip == original);

    // Armed, the check prints.
    tap_at(print, left());
    REQUIRE(print.state() == pun::ui::TwoStepDelete::State::armed);
    tap_at(print, right());
    for (int i = 0; i < 4; ++i) {
        frame();
    }
    const auto printed = model.clip_bar().clip;
    REQUIRE(printed != original);
    REQUIRE(printed != e::no_clip);
    const auto clip = model.clip(printed);
    REQUIRE(clip != nullptr);
    CHECK(clip->name() == "RIFF PRINT");
    CHECK(clip->notes().size() > 3);
    CHECK(engine.track_midi_fx(0).slots[0].on);        // GLIDE stays on
    CHECK_FALSE(engine.track_midi_fx(0).slots[1].on);  // the ARP is OFF
    CHECK_FALSE(print.isVisible());                    // nothing printable ON now
    REQUIRE_FALSE(said.empty());
    CHECK(said.back().startsWith("RIFF PRINT"));
    // The original kept in the clip library.
    REQUIRE(library.process());
    (void)library.process();
    const auto kept = library.entries();
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].name == "RIFF");
    CHECK(kept[0].notes == 3);

    // The set's UNDO (issue #459): the original back, the ARP ON.
    REQUIRE(model.history().undo_label().starts_with("PRINT FX "));
    REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    for (int i = 0; i < 4; ++i) {
        frame();
    }
    CHECK(model.clip_bar().clip == original);
    CHECK(engine.track_midi_fx(0).slots[1].on);
    CHECK(print.isVisible());

    // Learned: midifx_print, a press arms it, the next confirms.
    const auto press = [&] {
        e::AppAction a;
        a.name = "midifx_print";
        a.pressed = true;
        row.perform(*pun::ui::parse_midi_fx_action(a.name), a);
        frame();
    };
    press();
    CHECK(print.state() == pun::ui::TwoStepDelete::State::armed);
    CHECK(model.clip_bar().clip == original);
    press();
    for (int i = 0; i < 4; ++i) {
        frame();
    }
    CHECK(model.clip_bar().clip != original);
    CHECK_FALSE(engine.track_midi_fx(0).slots[1].on);

    std::error_code ec;
    std::filesystem::remove_all(ls.folder, ec);
}
