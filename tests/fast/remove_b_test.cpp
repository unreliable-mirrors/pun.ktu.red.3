// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// REMOVE B (issue #436, ADR 0458): a zone published with its B empty plays A
// alone at full level, exactly as a track that never had a B; B's sounding
// notes fade out (the steal fade) while A's play on; the set saves the track
// without B; nothing on the audio thread allocates or locks. Offline renders,
// no device.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::ProjectSnapshot;
using pun::engine::SamplerSound;
using pun::engine::SoundSlot;
using pun::test::AudioBuffer;
using pun::test::OfflineRenderOptions;

namespace {

constexpr double rate = 48000.0;

// A at 440 Hz and B at 660 Hz, both rooted at A4 (69), two seconds each.
std::unique_ptr<ProjectSnapshot> ab_snapshot()
{
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 2.0, 0.25), 69,
                                         pun::test::instant_envelope());
    s->zone.b.sample = pun::test::sine_sample(660.0, rate, 2.0, 0.25);
    s->zone.b.root_key = 69;
    s->zone.balance = 0.5f;
    s->zone.b_offset_semitones = 7;
    return s;
}

// The same zone with B taken away (what the app's ui::without_b publishes).
std::unique_ptr<ProjectSnapshot> without_b(const ProjectSnapshot& s)
{
    auto out = std::make_unique<ProjectSnapshot>(s);
    out->zone.b = SamplerSound{};
    return out;
}

AudioBuffer note(Engine& engine, std::uint8_t key, std::int64_t frames)
{
    OfflineRenderOptions o;
    o.script.push_back({engine.sample_time(), Command::make_note_on(key, 1.0f)});
    return pun::test::render_offline(engine, frames, o);
}

std::span<const float> part(const AudioBuffer& b, std::size_t from, std::size_t n)
{
    return std::span<const float>(b.channels[0]).subspan(from, n);
}

float max_step(std::span<const float> x)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < x.size(); ++i) {
        m = std::max(m, std::abs(x[i] - x[i - 1]));
    }
    return m;
}

} // namespace

TEST_CASE("REMOVE B: after removal A plays alone at full level, as a track that never had B", "[ab][remove_b][engine]")
{
    // The reference: a track that only ever had A.
    Engine plain(pun::test::manual_pitch_cache());
    plain.prepare(rate, 128);
    auto a_only = ab_snapshot();
    a_only->zone.b = SamplerSound{};
    plain.publish(std::make_unique<ProjectSnapshot>(*a_only));
    const AudioBuffer reference = note(plain, 69, 9600);

    // A track with A and B, B taken away, then the same note.
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    const auto ab = ab_snapshot();
    engine.publish(std::make_unique<ProjectSnapshot>(*ab));
    (void)pun::test::render_offline(engine, 1280);
    engine.publish(without_b(*ab));
    (void)pun::test::render_offline(engine, 1280);
    const auto zone = engine.track_zone(0);
    REQUIRE(zone.has_value());
    CHECK_FALSE(pun::engine::has_sound(*zone, SoundSlot::b));
    CHECK(zone->balance == 0.5f);         // A/B's value stays
    CHECK(zone->b_offset_semitones == 7); // so does B Offset
    const AudioBuffer out = note(engine, 69, 9600);

    const auto w = part(out, 2400, 4800);
    const double full = pun::test::dft_magnitude(part(reference, 2400, 4800), rate, 440.0);
    REQUIRE(full > 0.05);
    CHECK(pun::test::dft_magnitude(w, rate, 440.0) == Catch::Approx(full).epsilon(1e-4)); // full level, not -3 dB
    CHECK(pun::test::dft_magnitude(w, rate, 659.26) < full * 1e-4);                      // no B (+7 of 440)
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t i = 0; i < out.channels[c].size(); ++i) {
            REQUIRE(out.channels[c][i] == Catch::Approx(reference.channels[c][i]).margin(1e-6));
        }
    }
}

TEST_CASE("REMOVE B: B's sounding notes fade without a click; A's notes play on", "[ab][remove_b][engine]")
{
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    const auto ab = ab_snapshot();
    ab->zone.b_offset_semitones = 0; // B at 660 Hz on the key
    engine.publish(std::make_unique<ProjectSnapshot>(*ab));
    const AudioBuffer before = note(engine, 69, 9600);
    REQUIRE(engine.voices().active_voices() == 1);
    const double b_level = pun::test::dft_magnitude(part(before, 4800, 4800), rate, 660.0);
    REQUIRE(b_level > 0.02);

    engine.publish(without_b(*ab));
    const AudioBuffer after = pun::test::render_offline(engine, 9600);

    // The note goes on (A's layer), B's has gone within a few ms.
    CHECK(engine.voices().active_voices() == 1);
    const auto late = part(after, 2400, 4800);
    CHECK(pun::test::dft_magnitude(late, rate, 660.0) < b_level * 1e-3);
    const double a_level = pun::test::dft_magnitude(late, rate, 440.0);
    CHECK(a_level == Catch::Approx(b_level * std::sqrt(2.0)).epsilon(0.02)); // A alone: full level

    // No click: across the seam the steps are no bigger than the sines' own.
    std::vector<float> seam(before.channels[0].end() - 960, before.channels[0].end());
    seam.insert(seam.end(), after.channels[0].begin(), after.channels[0].begin() + 960);
    const float steady = max_step(part(before, 4800, 4800));
    REQUIRE(steady > 0.0f);
    CHECK(max_step(seam) < steady * 1.3f);
}

TEST_CASE("REMOVE B: the set saves the track without B; restored, it has none", "[ab][remove_b][engine][set]")
{
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 128);
    const auto ab = ab_snapshot();
    engine.publish(std::make_unique<ProjectSnapshot>(*ab));
    (void)pun::test::render_offline(engine, 1280);
    REQUIRE_FALSE(engine.capture_set().tracks.empty());
    REQUIRE(engine.capture_set().tracks[0].b.audio != nullptr);

    engine.publish(without_b(*ab));
    (void)pun::test::render_offline(engine, 1280);
    const auto set = engine.capture_set();
    REQUIRE_FALSE(set.tracks.empty());
    CHECK(set.tracks[0].b == pun::engine::SetSound{}); // nothing of B's own
    CHECK(set.tracks[0].a.audio != nullptr);
    CHECK(set.tracks[0].balance == 0.5f);
    CHECK(set.tracks[0].b_offset_semitones == 7);

    Engine reopened(pun::test::manual_pitch_cache());
    reopened.prepare(rate, 128);
    REQUIRE(reopened.restore_set(set));
    (void)pun::test::render_offline(reopened, 1280);
    const auto zone = reopened.track_zone(0);
    REQUIRE(zone.has_value());
    CHECK(pun::engine::has_sound(*zone, SoundSlot::a));
    CHECK_FALSE(pun::engine::has_sound(*zone, SoundSlot::b));
    CHECK(reopened.capture_set() == set);
}

TEST_CASE("REMOVE B: removing B while B's notes sound doesn't allocate or lock", "[ab][remove_b][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 2);
        config.voices = 8;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        const auto ab = ab_snapshot();
        engine.publish(std::make_unique<ProjectSnapshot>(*ab));
        (void)pun::test::fill_pitch_cache(engine);
        (void)engine.pitch_cache(SoundSlot::b).render_all();
        OfflineRenderOptions o;
        const std::int64_t t0 = engine.sample_time();
        for (int i = 0; i < 6; ++i) {
            o.script.push_back({t0 + i * 300, Command::make_note_on(static_cast<std::uint8_t>(64 + i), 0.8f)});
        }
        o.blocks = pun::test::BlockSizes::random(1, 128, 23);
        (void)pun::test::render_offline(engine, 4800, o);
        REQUIRE(engine.voices().active_voices() > 0);
        engine.publish(without_b(*ab)); // B taken away while its notes sound
        OfflineRenderOptions more;
        more.blocks = pun::test::BlockSizes::random(1, 128, 29);
        (void)pun::test::render_offline(engine, 9600, more);
        CHECK(log.total() == 0);
        CHECK(engine.voices().active_voices() > 0); // A's notes play on
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
