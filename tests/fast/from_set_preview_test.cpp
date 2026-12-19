// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FROM SET's preview (issue #449; ADR 0471 item 5, 0474 items 3 and 4,
// 0475): a tap on another set's sound plays it at C3 through the preview
// path; a tap on its clip loops it with the track's sound and MIDI FX, not
// its TRACK FX; at once while this set is stopped (the transport left
// stopped), at the launch quantize while it plays; one at a time; a second
// tap, stop() and the source's close() stop it. The other set is a real
// set file, written in the test; this set's engine renders offline.

#include "FromSet.h"

#include "support/signal_analysis.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_events/juce_events.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
using Catch::Approx;
using pun::app::FromSetPreview;
using pun::app::FromSetPreviewItem;
using pun::app::FromSetPreviewPhase;
using pun::app::FromSetPreviewTap;
using pun::app::FromSetSource;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;
constexpr std::size_t bar = 96000; // at 120 BPM, 4/4

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("from-set-preview");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// The other set (97 BPM, which the preview doesn't follow): track 1 a 440 Hz
// sine rooted at C3 with a DISTORTION, a CHORD and two clips; track 2 a SAW.
e::SetState other_set()
{
    e::SetState s;
    s.transport.tempo_bpm = 97.0;
    s.tracks.resize(2);
    s.channels.resize(2);
    auto& lead = s.tracks[0];
    lead.a.audio = pun::test::sine_sample(440.0, rate, 1.0, 0.5);
    lead.a.root_key = 60;
    lead.amp = pun::test::instant_envelope();
    s.channels[0].fx.slots[0].type = e::EffectType::distortion;
    s.tracks[1].a.osc.wave = e::OscWave::saw;
    e::ClipContents one;
    one.name = "ONE";
    one.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.length = e::ticks_per_beat; // a beat
    one.notes.push_back(n);
    e::ClipContents beat_q = one;
    beat_q.name = "BEATS";
    beat_q.quantize = e::LaunchQuantize::beat;
    s.clips.push_back({1, one, false});
    s.clips.push_back({2, beat_q, false});
    e::SceneContents a;
    a.slots = {1, e::no_clip};
    e::SceneContents b;
    b.slots = {2, e::no_clip};
    s.scenes = {{1, a}, {2, b}};
    e::clamp_set_state(s);
    return s;
}

struct Fixture {
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    fs::path path = t.dir / "OTHER.punk3";
    e::Engine engine;
    FromSetSource source;
    std::vector<float> left;
    std::vector<float> right;

    Fixture()
    {
        REQUIRE(pun::platform::SetFile::write(path, other_set()));
        engine.prepare(rate, block);
        REQUIRE(source.open(path).empty());
    }
    // Renders `blocks` blocks, kept.
    void render(FromSetPreview& p, int blocks)
    {
        std::vector<float> l(block), r(block);
        float* out[] = {l.data(), r.data()};
        for (int b = 0; b < blocks; ++b) {
            engine.render(out, 2, block);
            left.insert(left.end(), l.begin(), l.end());
            right.insert(right.end(), r.begin(), r.end());
            p.update();
        }
    }
    // The render done and handed over.
    void ready(FromSetPreview& p)
    {
        REQUIRE(p.wait(std::chrono::seconds(30)));
        p.update();
        REQUIRE(p.phase() != FromSetPreviewPhase::preparing);
    }
    [[nodiscard]] std::size_t nonzero(std::size_t from, std::size_t to) const
    {
        std::size_t n = 0;
        for (std::size_t i = from; i < to && i < left.size(); ++i) {
            n += left[i] != 0.0f ? 1u : 0u;
        }
        return n;
    }
};

FromSetPreviewItem sound_item(std::size_t track, e::SoundSlot slot)
{
    FromSetPreviewItem i;
    i.kind = FromSetPreviewItem::Kind::sound;
    i.track = track;
    i.slot = slot;
    return i;
}

FromSetPreviewItem clip_item(std::size_t track, e::ClipId clip)
{
    FromSetPreviewItem i;
    i.kind = FromSetPreviewItem::Kind::clip;
    i.track = track;
    i.clip = clip;
    return i;
}

} // namespace

TEST_CASE("from set preview: a sound plays at C3 once; a second tap stops it", "[ui][from_set][preview]")
{
    Fixture f;
    FromSetPreview p(f.engine, f.source);
    CHECK_FALSE(f.source.loaded(0));
    CHECK(p.preview_sound(0, e::SoundSlot::a) == FromSetPreviewTap::started);
    CHECK(f.source.loaded(0)); // its audio loaded on the tap
    CHECK(p.phase() == FromSetPreviewPhase::preparing);
    CHECK(p.playing(sound_item(0, e::SoundSlot::a)));
    f.ready(p);
    f.render(p, 2);
    CHECK(p.phase() == FromSetPreviewPhase::playing);
    CHECK_FALSE(p.clip_beat()); // a sound has no playhead
    f.render(p, 30);
    const std::span<const float> heard(f.left);
    CHECK(pun::test::estimate_frequency(heard.subspan(2000, 8192), rate) == Approx(440.0).epsilon(0.01));
    CHECK(f.engine.transport_mode() == e::Engine::transport_stopped);

    // Played once: at its end the play mark goes.
    f.render(p, 80);
    CHECK(p.phase() == FromSetPreviewPhase::off);
    CHECK_FALSE(p.item());
    CHECK(f.nonzero(f.left.size() - 10 * block, f.left.size()) == 0);

    // A tap again plays it again; a second tap stops it.
    CHECK(p.preview_sound(0, e::SoundSlot::a) == FromSetPreviewTap::started);
    f.ready(p);
    f.render(p, 4);
    CHECK(p.phase() == FromSetPreviewPhase::playing);
    CHECK(p.preview_sound(0, e::SoundSlot::a) == FromSetPreviewTap::stopped);
    CHECK(p.phase() == FromSetPreviewPhase::off);
    const std::size_t at = f.left.size();
    f.render(p, 4);
    CHECK(f.nonzero(at + block, f.left.size()) == 0);
    CHECK(f.engine.preview_status().state == e::PreviewState::off);

    // A tap while it is still preparing stops it too.
    CHECK(p.preview_sound(1, e::SoundSlot::a) == FromSetPreviewTap::started);
    CHECK(p.preview_sound(1, e::SoundSlot::a) == FromSetPreviewTap::stopped);
    f.render(p, 2);
    CHECK(p.phase() == FromSetPreviewPhase::off);
    CHECK(f.engine.preview_status().state == e::PreviewState::off);
}

TEST_CASE("from set preview: a clip loops with its track's sound, not its TRACK FX; stopped: at once",
          "[ui][from_set][preview]")
{
    Fixture f;
    FromSetPreview p(f.engine, f.source);
    f.render(p, 10);
    CHECK(p.preview_clip(0, 1) == FromSetPreviewTap::started);
    f.ready(p);
    const std::size_t at = f.left.size();
    f.render(p, 2 * static_cast<int>(bar / block) + 4);
    CHECK(p.phase() == FromSetPreviewPhase::playing);
    CHECK(f.engine.transport_mode() == e::Engine::transport_stopped);
    // At this set's tempo (120 BPM, not the other set's 97): a beat of the
    // sine from the block it was handed over in, then 3 of silence, looped.
    CHECK(f.nonzero(0, at) == 0);
    for (std::size_t pass = 0; pass < 2; ++pass) {
        INFO("pass " << pass);
        const std::size_t s = at + pass * bar;
        CHECK(f.nonzero(s + 100, s + 23900) > 23000);
        CHECK(f.nonzero(s + 24100, s + bar) == 0);
    }
    // The sine as it is: no DISTORTION (its harmonics).
    const std::span<const float> heard(f.left);
    const auto one = heard.subspan(at + 2000, 16384);
    CHECK(pun::test::estimate_frequency(one, rate) == Approx(440.0).epsilon(0.01));
    CHECK(pun::test::dft_magnitude(one, rate, 1320.0) < 0.01 * pun::test::dft_magnitude(one, rate, 440.0));
    // The playhead: beats into the clip.
    const auto b = p.clip_beat();
    REQUIRE(b);
    const double played = static_cast<double>(f.left.size() - at) / 24000.0;
    CHECK(*b == Approx(std::fmod(played, 4.0)).margin(0.05));
    CHECK(p.playing(clip_item(0, 1)));

    // stop(): it stops.
    p.stop();
    CHECK(p.phase() == FromSetPreviewPhase::off);
    const std::size_t stopped = f.left.size();
    f.render(p, 4);
    CHECK(f.nonzero(stopped + block, f.left.size()) == 0);
}

TEST_CASE("from set preview: while this set plays a clip starts at its launch quantize", "[ui][from_set][preview]")
{
    Fixture f;
    FromSetPreview p(f.engine, f.source);
    REQUIRE(f.engine.push_command(e::Command::make_transport(e::TransportAction::start)));
    f.render(p, 60); // into bar 1
    SECTION("its own quantize: BAR (GLOBAL, the set's)")
    {
        CHECK(p.preview_clip(0, 1) == FromSetPreviewTap::started);
        f.ready(p);
        f.render(p, 4);
        CHECK(p.phase() == FromSetPreviewPhase::waiting);
        f.render(p, static_cast<int>(2 * bar / block));
        CHECK(p.phase() == FromSetPreviewPhase::playing);
        // The bar line it landed on: the first after the hand-over.
        const std::size_t first = static_cast<std::size_t>(
            std::find_if(f.left.begin(), f.left.end(), [](float v) { return v != 0.0f; }) - f.left.begin());
        CHECK(first >= bar);
        CHECK(first < bar + 4);
    }
    SECTION("its own quantize: BEAT")
    {
        CHECK(p.preview_clip(0, 2) == FromSetPreviewTap::started);
        f.ready(p);
        const std::size_t handed = f.left.size();
        f.render(p, static_cast<int>(bar / block));
        CHECK(p.phase() == FromSetPreviewPhase::playing);
        const std::size_t first = static_cast<std::size_t>(
            std::find_if(f.left.begin(), f.left.end(), [](float v) { return v != 0.0f; }) - f.left.begin());
        const std::size_t next_beat = (handed / 24000 + 1) * 24000;
        CHECK(first >= next_beat);
        CHECK(first < next_beat + 4);
    }
    CHECK(f.engine.transport_mode() == e::Engine::transport_playing);
}

TEST_CASE("from set preview: one at a time; closing the source stops it; what can't be heard is refused",
          "[ui][from_set][preview]")
{
    Fixture f;
    FromSetPreview p(f.engine, f.source);
    CHECK(p.preview_clip(0, 1) == FromSetPreviewTap::started);
    f.ready(p);
    f.render(p, 4);
    CHECK(p.phase() == FromSetPreviewPhase::playing);

    // Another item replaces it.
    CHECK(p.preview_sound(1, e::SoundSlot::a) == FromSetPreviewTap::started);
    CHECK(p.playing(sound_item(1, e::SoundSlot::a)));
    CHECK_FALSE(p.playing(clip_item(0, 1)));
    f.ready(p);
    f.render(p, 4);
    CHECK(p.phase() == FromSetPreviewPhase::playing);
    CHECK(f.engine.preview_status().id != 0);

    // The panel closing (or another set opened): it stops.
    f.source.close();
    CHECK(p.phase() == FromSetPreviewPhase::off);
    CHECK_FALSE(p.item());
    const std::size_t at = f.left.size();
    f.render(p, 4);
    CHECK(f.nonzero(at + block, f.left.size()) == 0);

    // Nothing to hear: no source, no such track or clip, a slot without a sound.
    CHECK(p.preview_sound(0, e::SoundSlot::a) == FromSetPreviewTap::refused);
    CHECK(p.reason() == "NOTHING TO HEAR");
    REQUIRE(f.source.open(f.path).empty());
    CHECK(p.preview_sound(7, e::SoundSlot::a) == FromSetPreviewTap::refused);
    CHECK(p.preview_clip(0, 99) == FromSetPreviewTap::refused);
    CHECK(p.preview_sound(0, e::SoundSlot::b) == FromSetPreviewTap::refused);
    CHECK(p.reason() == "NOTHING TO HEAR");
    CHECK(p.phase() == FromSetPreviewPhase::off);

    // The file gone since it was opened: the load says why.
    fs::remove(f.path);
    CHECK(p.preview_sound(1, e::SoundSlot::a) == FromSetPreviewTap::refused); // not loaded yet
    CHECK(p.reason() == pun::platform::set_reason::not_found);
}
