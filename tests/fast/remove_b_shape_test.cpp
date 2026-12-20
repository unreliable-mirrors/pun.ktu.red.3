// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// REMOVE B in SHAPE (issue #436, ADR 0458): the two-step delete with its word
// in A/B, beside LOAD B and OSC B, laid out and shown only while the track
// has a B; wide (never narrower than tall, armed too); confirmed, the track
// keeps A alone, its shared settings kept, B's own (a SPEECH B's text and
// voice too) gone, and the set has no B. The model, then a real window.

#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::ui::ShapeCtl;

namespace {

constexpr double rate = 48000.0;

std::size_t i(ShapeCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

// A and B samples, a filter, FM and an envelope of the zone's own.
SamplerZone ab_zone()
{
    SamplerZone z;
    z.sample = pun::test::sine_sample(440.0, rate, 1.0, 0.25);
    z.b.sample = pun::test::sine_sample(660.0, rate, 1.0, 0.25);
    z.b.root_key = 64;
    z.b.loop = pun::engine::ZoneLoop{true, 2400, 12000};
    z.balance = 0.3f;
    z.b_offset_semitones = -12;
    z.amp.attack_seconds = 0.25;
    z.filter.type = pun::engine::FilterType::low_pass;
    z.fm.amount = 2.0;
    return z;
}

} // namespace

TEST_CASE("REMOVE B: laid out and shown only with a B, beside OSC B, wide; its word", "[ui][shape][remove_b]")
{
    const auto z = ab_zone();
    auto a_only = z;
    a_only.b = pun::engine::SamplerSound{};
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a).b);
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::b).b);
    CHECK_FALSE(pun::ui::shape_sound_view(a_only, SoundSlot::a).b);

    // States: its word; NO B without one.
    const auto st = pun::ui::shape_ctl_states(z, {}, {});
    CHECK(st[i(ShapeCtl::remove_b)].text == "REMOVE B");
    CHECK(st[i(ShapeCtl::remove_b)].reason.empty());
    CHECK(pun::ui::shape_ctl_states(a_only, {}, {})[i(ShapeCtl::remove_b)].reason == "NO B");
    CHECK(pun::ui::shape_action_name(ShapeCtl::remove_b) == "shape_remove_b");
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_remove_b")); // a press
    CHECK_FALSE(pun::ui::shape_knob_kind(ShapeCtl::remove_b).has_value());

    // 1920 (1440 wide) and 1280 (960): on one of the pages with B (B edited:
    // 1280's A·B page shows the edited sound's row), after B OFFSET in B's
    // row; on none without B, and the layout without B as before.
    for (const auto& [w, h] : {std::pair{1440, 652}, std::pair{960, 372}}) {
        INFO("width " << w);
        const auto with = pun::ui::shape_sound_view(z, SoundSlot::b);
        const auto without = pun::ui::shape_sound_view(a_only, SoundSlot::a);
        const auto area_b = pun::ui::Rect{0, 0, w, h};
        const auto area_a = pun::ui::Rect{0, 0, w, h};
        const int pages_b = pun::ui::layout_shape_controls(area_b, 0, pun::ui::EnvView::amp, with).pages;
        int seen = 0;
        for (int p = 0; p < pages_b; ++p) {
            const auto l = pun::ui::layout_shape_controls(area_b, p, pun::ui::EnvView::amp, with);
            if (!l.shown[i(ShapeCtl::remove_b)]) {
                continue;
            }
            ++seen;
            const auto r = l.rects[i(ShapeCtl::remove_b)];
            const auto osc = l.rects[i(ShapeCtl::osc_into_b)];
            const auto offset = l.rects[i(ShapeCtl::b_offset)];
            REQUIRE(l.shown[i(ShapeCtl::osc_into_b)]);
            REQUIRE(l.shown[i(ShapeCtl::b_offset)]);
            CHECK(r.y == osc.y);
            CHECK(offset.x == osc.right() + pun::ui::shape_ctl::item_gap);
            CHECK(r.x == offset.right() + pun::ui::shape_ctl::item_gap);
            CHECK(r.right() <= area_b.right());
            // The button is the row under its label line: armed, its cancel
            // and confirm halves are each at least as wide as tall.
            const int tall = pun::ui::shape_ctl_key(l, ShapeCtl::remove_b).h; // issue #467: the band has no label line
            CHECK(tall == 44);
            CHECK(r.w / 2 >= tall);
        }
        CHECK(seen == 1);
        const int pages_a = pun::ui::layout_shape_controls(area_a, 0, pun::ui::EnvView::amp, without).pages;
        for (int p = 0; p < pages_a; ++p) {
            const auto l = pun::ui::layout_shape_controls(area_a, p, pun::ui::EnvView::amp, without);
            CHECK_FALSE(l.shown[i(ShapeCtl::remove_b)]);
            CHECK(l.rects[i(ShapeCtl::remove_b)].empty());
            // Without B, every place as without the flag at all.
            const auto old = pun::ui::layout_shape_controls(area_a, p, pun::ui::EnvView::amp,
                                                            pun::ui::ShapeSoundView{});
            CHECK(l.rects == old.rects);
        }
        if (w == 1440) {
            CHECK(pages_b == 1); // 1920: still one page of three rows
            CHECK(pun::ui::layout_shape_controls(area_b, 0, pun::ui::EnvView::amp, with).rows == 3);
        }
    }
}

TEST_CASE("REMOVE B: without_b keeps A and the shared settings, takes B's own, a SPEECH B's words too",
          "[ui][shape][remove_b]")
{
    auto z = pun::ui::with_speech(ab_zone(), SoundSlot::b);
    {
        auto s = z.b.speech->settings();
        s.text = "hello there";
        s.voice = "classic/amber";
        z.b.speech = pun::engine::SpeechSound::with_settings(z.b.speech, std::move(s));
    }
    z.b.speech_controls.vibrato = 80.0;
    z.b.osc.oct = 1;
    REQUIRE(pun::engine::speech_of(z, SoundSlot::b) != nullptr);
    const auto out = pun::ui::without_b(z);
    CHECK_FALSE(pun::engine::has_sound(out, SoundSlot::b));
    CHECK(out.b.speech == nullptr);
    CHECK(out.b.speech_controls == pun::engine::SpeechControls{});
    CHECK(out.b.osc == pun::engine::OscSettings{});
    CHECK(out.b.loop == pun::engine::ZoneLoop{});
    CHECK(out.b.root_key == 60);
    CHECK(out.sample == z.sample); // A as it was
    CHECK(out.balance == z.balance);
    CHECK(out.b_offset_semitones == z.b_offset_semitones);
    CHECK(out.amp == z.amp);
    CHECK(out.filter == z.filter);
    CHECK(out.fm == z.fm);
}

TEST_CASE("REMOVE B: two steps through a real window; confirmed, the track and its set have no B",
          "[ui][shape][remove_b][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    // B a SPEECH sound with its words and voice.
    auto z = pun::ui::with_speech(ab_zone(), SoundSlot::b);
    {
        auto s = z.b.speech->settings();
        s.text = "remove me";
        s.voice = "classic/amber";
        z.b.speech = pun::engine::SpeechSound::with_settings(z.b.speech, std::move(s));
    }
    REQUIRE(model.publish_zone(0, z));

    // The controls alone, over 1920's SHAPE block (1440 x 652): all on one page.
    juce::Component window;
    pun::app::ShapeControls controls(model);
    controls.setSize(1440, 652);
    window.setSize(1440, 652);
    window.addAndMakeVisible(controls);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    std::vector<SamplerZone> edits;
    controls.on_edit = [&](const SamplerZone& e, const pun::ui::UndoTag&) {
        edits.push_back(e);
        (void)model.publish_zone(0, e); // as SHAPE does at its next tick
    };
    int told = 0;
    controls.on_remove_b = [&] { ++told; };

    double now = 0.0;
    std::vector<float> l(512), r(512);
    const auto frame = [&] {
        float* out[] = {l.data(), r.data()};
        engine.render(out, 2, 512);
        now += 20.0;
        (void)model.update(now);
        controls.update(*model.track_zone(0), true, 0, {});
    };
    frame();
    controls.set_target(SoundSlot::b); // the controls on B
    frame();
    REQUIRE(controls.pages() == 1);
    auto* bin = controls.remove_b_button();
    REQUIRE(bin != nullptr);
    REQUIRE(bin->isShowing());
    CHECK(bin->word() == "REMOVE B");
    CHECK(bin->getWidth() > bin->getHeight());
    CHECK_FALSE(bin->getWantsKeyboardFocus());

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap = [&](juce::Point<int> local) {
        const auto at = window.getLocalPoint(bin, local).toFloat();
        for (const bool down : {true, false}) {
            time += 20;
            pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                                  down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)
                                       : juce::ModifierKeys(),
                                  juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                                  time);
        }
        frame();
        frame();
    };
    const auto left = juce::Point<int>(bin->getWidth() / 4, bin->getHeight() / 2);
    const auto right = juce::Point<int>(bin->getWidth() * 3 / 4, bin->getHeight() / 2);

    // A tap arms it (cancel and confirm); B is still there. Cancel: the bin again.
    tap(right); // the whole button is the bin's target
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::armed);
    CHECK(pun::engine::has_sound(*engine.track_zone(0), SoundSlot::b));
    tap(left);
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::bin);
    CHECK(edits.empty());

    // Arm and confirm: B goes, A stays at the shared settings; the controls edit A.
    tap(left);
    REQUIRE(bin->state() == pun::ui::TwoStepDelete::State::armed);
    tap(right);
    REQUIRE(edits.size() == 1);
    CHECK(told == 1);
    frame();
    const auto after = engine.track_zone(0);
    REQUIRE(after.has_value());
    CHECK(pun::engine::has_sound(*after, SoundSlot::a));
    CHECK_FALSE(pun::engine::has_sound(*after, SoundSlot::b));
    CHECK(after->b.speech == nullptr);
    CHECK(after->balance == z.balance);
    CHECK(after->b_offset_semitones == z.b_offset_semitones);
    CHECK(controls.target() == SoundSlot::a);
    // A/B and B Offset read NO B; the button is hidden.
    CHECK(controls.states()[i(ShapeCtl::balance)].reason == "NO B");
    CHECK(controls.states()[i(ShapeCtl::b_offset)].reason == "NO B");
    CHECK_FALSE(bin->isVisible());
    // The set: track 1 without B (its SPEECH words and voice gone).
    const auto set = engine.capture_set();
    REQUIRE_FALSE(set.tracks.empty());
    CHECK(set.tracks[0].b == pun::engine::SetSound{});
    CHECK_FALSE(set.tracks[0].b.speech.on);
    CHECK(set.tracks[0].b.speech.text.empty());

    // A learned press with a B again: the first arms, the second removes.
    REQUIRE(model.publish_zone(0, ab_zone()));
    frame();
    frame();
    REQUIRE(bin->isShowing());
    pun::ui::ShapeAction press;
    press.ctl = ShapeCtl::remove_b;
    pun::engine::AppAction app;
    app.name = "shape_remove_b";
    controls.perform(press, app);
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::armed);
    CHECK(pun::engine::has_sound(*engine.track_zone(0), SoundSlot::b));
    controls.perform(press, app);
    frame();
    CHECK_FALSE(pun::engine::has_sound(*engine.track_zone(0), SoundSlot::b));
    window.removeFromDesktop();
}
