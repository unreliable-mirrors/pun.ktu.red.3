// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEYMAP sounds (issue #196, ADR 0223): a sound of up to 256 zones, each with
// its sample, key and velocity ranges, root and fine tune, S / E and loop,
// gain and pan, and a round-robin group. A note plays every zone holding it
// (velocity layers from the ranges), round robin takes turns per group, each
// zone pitches from its own root through its own pitch cache set, within a
// budget past which far keys aren't cached. In the voice pool, the pitch
// cache, then through the engine (determinism, the audio-thread guard).

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

KeymapZone zone_of_sample(std::shared_ptr<const Sample> sample, int lo, int hi, int root, int vlo = 1, int vhi = 127)
{
    KeymapZone z;
    z.sample = std::move(sample);
    z.key_lo = static_cast<std::uint8_t>(lo);
    z.key_hi = static_cast<std::uint8_t>(hi);
    z.vel_lo = static_cast<std::uint8_t>(vlo);
    z.vel_hi = static_cast<std::uint8_t>(vhi);
    z.root_key = static_cast<std::uint8_t>(root);
    return z;
}

// A zone of a constant: what sounds tells which zones play.
KeymapZone dc_zone(float value, int lo, int hi, int root, int vlo = 1, int vhi = 127)
{
    return zone_of_sample(pun::test::dc_sample(value, 48000), lo, hi, root, vlo, vhi);
}

SamplerZone keymap_zone(std::vector<KeymapZone> zones)
{
    SamplerZone z;
    z.keymap = Keymap::make(std::move(zones));
    z.amp = pun::test::instant_envelope();
    z.resampler = ResamplerKind::linear; // integer reads are exact
    return z;
}

struct Pool {
    VoicePool pool{16, 4, 2};
    explicit Pool(const SamplerZone& z)
    {
        pool.prepare(rate);
        pool.set_direction(z.direction);
        pool.set_loop(z);
        pool.set_balance(z);
        pool.set_envelope(z);
        pool.set_filter(z);
        pool.set_fm(z);
    }
};

// The keymap zones the pool's sounding layers play.
std::multiset<int> zones_playing(const VoicePool& pool, SoundSlot layer = SoundSlot::a)
{
    std::multiset<int> out;
    for (std::size_t i = 0; i < pool.voice_count(); ++i) {
        const VoiceInfo v = pool.info(i, layer);
        if (v.stage != AmpEnvelope::Stage::idle) {
            out.insert(v.keymap_zone);
        }
    }
    return out;
}

// Renders `frames` frames from `at`; returns left and right.
std::pair<std::vector<float>, std::vector<float>> render(VoicePool& pool, std::int64_t at, std::uint32_t frames)
{
    std::vector<float> l(frames, 0.0f);
    std::vector<float> r(frames, 0.0f);
    pool.render(l.data(), r.data(), frames, at);
    return {l, r};
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::vector<float> run_engine(Engine& engine, int blocks, std::uint32_t block = 128)
{
    std::vector<float> out;
    std::vector<float> l(block);
    std::vector<float> r(block);
    float* outputs[] = {l.data(), r.data()};
    for (int i = 0; i < blocks; ++i) {
        engine.render(outputs, 2, block);
        out.insert(out.end(), l.begin(), l.end());
        out.insert(out.end(), r.begin(), r.end());
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

} // namespace

TEST_CASE("keymap: the table holds each zone on its keys and velocities, ranges inclusive", "[keymap]")
{
    const auto km = Keymap::make({dc_zone(0.5f, 60, 64, 62, 1, 63), dc_zone(0.25f, 64, 70, 66, 64, 127),
                                  dc_zone(0.125f, 0, 127, 60)});
    REQUIRE(km != nullptr);
    const auto cell = [&](int key, int vel) {
        const auto c = km->cell(static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(vel));
        return std::vector<int>(c.begin(), c.end());
    };
    CHECK(cell(59, 10) == std::vector<int>{2});
    CHECK(cell(60, 1) == std::vector<int>{0, 2});
    CHECK(cell(64, 63) == std::vector<int>{0, 2});
    CHECK(cell(64, 64) == std::vector<int>{1, 2});
    CHECK(cell(70, 127) == std::vector<int>{1, 2});
    CHECK(cell(71, 127) == std::vector<int>{2});
    CHECK(cell(62, 0) == cell(62, 1)); // velocity 0 reads as 1
    const auto on = km->on_key(64);
    CHECK(std::vector<int>(on.begin(), on.end()) == std::vector<int>{0, 1, 2});
    // Engine velocities to MIDI's.
    CHECK(keymap_velocity(0.0f) == 1);
    CHECK(keymap_velocity(63.0f / 127.0f) == 63);
    CHECK(keymap_velocity(64.0f / 127.0f) == 64);
    CHECK(keymap_velocity(1.0f) == 127);
    // Clamped: ranges ordered, zones without a sample dropped, at most 256.
    KeymapZone backwards = dc_zone(0.5f, 70, 60, 200, 100, 0);
    std::vector<KeymapZone> many(300, dc_zone(0.1f, 0, 127, 60));
    many[0] = backwards;
    many[1].sample = nullptr;
    const auto big = Keymap::make(many);
    REQUIRE(big != nullptr);
    CHECK(big->size() == Keymap::max_zones);
    CHECK(big->zones()[0].key_lo == 60);
    CHECK(big->zones()[0].key_hi == 70);
    CHECK(big->zones()[0].vel_lo == 1);
    CHECK(big->zones()[0].vel_hi == 100);
    CHECK(big->zones()[0].root_key == 127);
    CHECK(Keymap::make({}) == nullptr);
}

TEST_CASE("keymap: a note plays every zone whose key and velocity ranges hold it", "[keymap][voice-pool]")
{
    const SamplerZone z = keymap_zone({
        dc_zone(1.0f / 32, 0, 61, 62),             // 0: below the key
        dc_zone(1.0f / 2, 62, 127, 62),            // 1: the key and up
        dc_zone(1.0f / 4, 60, 64, 62),             // 2: around it
        dc_zone(1.0f / 8, 62, 62, 62),             // 3: the key alone
        dc_zone(1.0f / 16, 63, 70, 62),            // 4: above it
    });
    Pool p(z);
    CHECK(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0) == KeySource::root);
    CHECK(zones_playing(p.pool) == std::multiset<int>{1, 2, 3});
    CHECK(p.pool.active_voices() == 3);
    const auto [l, r] = render(p.pool, 0, 64);
    CHECK(l[10] == Approx(0.5 + 0.25 + 0.125));
    CHECK(r[10] == l[10]);
    // Each zone is its own slot; the key's note off releases every one.
    p.pool.note_off(62, 64);
    (void)render(p.pool, 64, 64);
    CHECK(p.pool.active_voices() == 0);
    // A key no zone holds plays nothing.
    const SamplerZone narrow = keymap_zone({dc_zone(0.5f, 60, 64, 62)});
    Pool q(narrow);
    CHECK(q.pool.note_on(narrow, nullptr, nullptr, 65, 1.0f, 0) == KeySource::none);
    CHECK(q.pool.active_voices() == 0);
}

TEST_CASE("keymap: velocity layers come from the ranges alone, no crossfade between them", "[keymap][voice-pool]")
{
    const SamplerZone z = keymap_zone({
        dc_zone(0.5f, 0, 127, 62, 1, 63),    // soft
        dc_zone(0.25f, 0, 127, 62, 64, 100), // medium
        dc_zone(0.125f, 0, 127, 62, 101, 127), // hard
    });
    const auto layer_at = [&](float velocity) {
        Pool p(z);
        (void)p.pool.note_on(z, nullptr, nullptr, 62, velocity, 0);
        const auto [l, r] = render(p.pool, 0, 32);
        return std::make_pair(zones_playing(p.pool), l[8] / velocity);
    };
    CHECK(layer_at(1.0f / 127).first == std::multiset<int>{0});
    CHECK(layer_at(63.0f / 127).first == std::multiset<int>{0});
    CHECK(layer_at(64.0f / 127).first == std::multiset<int>{1});
    CHECK(layer_at(100.0f / 127).first == std::multiset<int>{1});
    CHECK(layer_at(101.0f / 127).first == std::multiset<int>{2});
    CHECK(layer_at(1.0f).first == std::multiset<int>{2});
    // Just under and over a boundary: one layer, at its full level.
    CHECK(layer_at(63.0f / 127).second == Approx(0.5f));
    CHECK(layer_at(64.0f / 127).second == Approx(0.25f));
}

TEST_CASE("keymap: round robin plays one zone of a group per note, in turn, and resets", "[keymap][voice-pool]")
{
    std::vector<KeymapZone> zones = {
        dc_zone(0.5f, 0, 127, 62), dc_zone(0.25f, 0, 127, 62), dc_zone(0.125f, 0, 127, 62), // group 3
        dc_zone(0.0625f, 0, 127, 62),                                                         // no group
        dc_zone(0.03125f, 0, 127, 62), dc_zone(0.015625f, 0, 127, 62),                        // group 9
    };
    zones[0].group = zones[1].group = zones[2].group = 3;
    zones[4].group = zones[5].group = 9;
    const SamplerZone z = keymap_zone(zones);
    Pool p(z);
    std::vector<std::multiset<int>> seen;
    std::int64_t t = 0;
    const auto strike = [&] {
        (void)p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, t);
        seen.push_back(zones_playing(p.pool));
        p.pool.note_off(62, t + 16);
        (void)render(p.pool, t, 32);
        t += 32;
        REQUIRE(p.pool.active_voices() == 0);
    };
    for (int i = 0; i < 7; ++i) {
        strike();
    }
    const std::vector<std::multiset<int>> expected = {{0, 3, 4}, {1, 3, 5}, {2, 3, 4}, {0, 3, 5},
                                                      {1, 3, 4}, {2, 3, 5}, {0, 3, 4}};
    CHECK(seen == expected);
    // Reset (the transport's start): every group from its first zone again.
    p.pool.reset_round_robin();
    seen.clear();
    strike();
    strike();
    CHECK(seen == std::vector<std::multiset<int>>{{0, 3, 4}, {1, 3, 5}});
    // Of a group's zones only those holding the note take turns: on key 70,
    // zones 0 and 2 (zone 1 stops at 69).
    zones[1].key_hi = 69;
    const SamplerZone y = keymap_zone(zones);
    Pool q(y);
    std::vector<int> group3;
    for (int i = 0; i < 4; ++i) {
        (void)q.pool.note_on(y, nullptr, nullptr, 70, 1.0f, i * 32);
        for (const int k : zones_playing(q.pool)) {
            if (k <= 2) {
                group3.push_back(k);
            }
        }
        q.pool.release_all(i * 32 + 1, 0);
        (void)render(q.pool, i * 32, 32);
    }
    CHECK(group3 == std::vector<int>{0, 2, 0, 2});
}

TEST_CASE("keymap: each zone pitches from its own root and fine tune", "[keymap][voice-pool]")
{
    KeymapZone low = dc_zone(0.5f, 0, 63, 57);
    low.fine_tune_cents = 25.0;
    const SamplerZone z = keymap_zone({low, dc_zone(0.25f, 64, 127, 72)});
    Pool p(z);
    (void)p.pool.note_on(z, nullptr, nullptr, 60, 1.0f, 0); // live: no cache given
    VoiceInfo a = p.pool.info(0, SoundSlot::a);
    CHECK(a.keymap_zone == 0);
    CHECK(a.shift_semitones == Approx(3.25));
    CHECK(a.source == KeySource::live);
    (void)p.pool.note_on(z, nullptr, nullptr, 72, 1.0f, 0); // zone 1's root: as is
    VoiceInfo b = p.pool.info(1, SoundSlot::a);
    CHECK(b.keymap_zone == 1);
    CHECK(b.shift_semitones == 0.0);
    CHECK(b.source == KeySource::root);
}

TEST_CASE("keymap: through the pitch cache each zone plays its keys in tune from its own root", "[keymap][engine]")
{
    // Both zones are A 440; one rooted on A4 (69) for keys 58-63, one on A3
    // (57) for keys 64-84.
    const auto a440 = pun::test::sine_sample(440.0, rate, 1.0, 0.5);
    SamplerZone z = keymap_zone({zone_of_sample(a440, 58, 63, 69), zone_of_sample(a440, 64, 84, 57)});
    z.resampler = ResamplerKind::sinc;
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    engine.publish(0, std::move(s));
    PitchCache& cache = engine.pitch_cache(0, SoundSlot::a);
    CHECK_FALSE(cache.keymap_planned(0, 60)); // nothing played or requested yet (ADR 0294)
    CHECK(cache.render_all() == 0);
    engine.request_pitch_keys(std::vector<std::uint8_t>{57, 60, 64, 69, 81});
    CHECK(cache.keymap_planned(0, 60));
    CHECK_FALSE(cache.keymap_planned(0, 64)); // zone 0 doesn't cover it
    CHECK(cache.keymap_planned(1, 69));
    CHECK_FALSE(cache.keymap_planned(1, 57)); // nor zone 1 its own root
    CHECK_FALSE(cache.keymap_planned(1, 70)); // covered, but neither played nor requested
    CHECK(cache.render_all() == 4); // 60 in zone 0; 64, 69 and 81 in zone 1
    const auto play = [&](std::uint8_t note) {
        REQUIRE(engine.push_command(Command::make_note_on(note, 1.0f)));
        (void)run_engine(engine, 1);
        const VoiceInfo v = engine.voices().info(0, SoundSlot::a);
        CHECK(v.source == KeySource::cached);
        const auto out = run_engine(engine, 40);
        REQUIRE(engine.push_command(Command::make_note_off(note)));
        (void)run_engine(engine, 20);
        std::vector<float> left;
        for (std::size_t i = 0; i + 128 <= out.size(); i += 256) {
            left.insert(left.end(), out.begin() + static_cast<std::ptrdiff_t>(i),
                        out.begin() + static_cast<std::ptrdiff_t>(i + 128));
        }
        return pun::test::estimate_frequency(left, rate);
    };
    CHECK(play(60) == Approx(pun::test::note_frequency(60)).epsilon(0.003)); // zone 0, -9 from A4
    CHECK(play(81) == Approx(pun::test::note_frequency(93)).epsilon(0.003)); // zone 1, +24 from A3: A 440 x 4
    CHECK(engine.keys_not_cached() == 0);
}

TEST_CASE("keymap: S / E and the loop are each zone's own, in its sample's frames", "[keymap][voice-pool]")
{
    // A ramp: frame i is (i + 1) x 1e-5.
    std::vector<float> v(10000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(static_cast<double>(i + 1) * 1e-5);
    }
    const auto ramp = Sample::make_mono(rate, v);
    KeymapZone trimmed = zone_of_sample(ramp, 0, 127, 62, 1, 63);
    trimmed.start = 1000;
    trimmed.end = 3000;
    KeymapZone looped = zone_of_sample(ramp, 0, 127, 62, 64, 127);
    looped.start = 500;
    looped.loop.on = true;
    looped.loop.start = 2000;
    looped.loop.end = 2500;
    looped.loop.crossfade_ms = 0.0;
    const SamplerZone z = keymap_zone({trimmed, looped});
    {
        Pool p(z);
        (void)p.pool.note_on(z, nullptr, nullptr, 62, 0.25f, 0);
        const auto [l, r] = render(p.pool, 0, 4000);
        bool exact = true;
        for (std::size_t k = 0; k + p.pool.declick_frames() < 2000; ++k) {
            exact = exact && l[k] == Approx(0.25 * 1e-5 * static_cast<double>(1000 + k + 1));
        }
        CHECK(exact);
        CHECK(l[1999] != 0.0f);
        CHECK(l[2000] == 0.0f); // E: 2000 frames played
        CHECK(p.pool.active_voices() == 0);
    }
    {
        Pool p(z);
        (void)p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0);
        const VoiceInfo info = p.pool.info(0, SoundSlot::a);
        CHECK(info.keymap_zone == 1);
        CHECK(info.loop.on);
        CHECK(info.loop.start == 1500.0); // 2000 - S
        CHECK(info.loop.end == 2000.0);
        (void)render(p.pool, 0, 12000); // longer than the trimmed sound: it loops
        const VoiceInfo later = p.pool.info(0, SoundSlot::a);
        CHECK(later.stage != AmpEnvelope::Stage::idle);
        CHECK(later.position >= 1500.0);
        CHECK(later.position < 2000.0);
        // The zone's loop is its own: set_loop() with the track's loop off doesn't move it.
        p.pool.set_loop(z);
        (void)render(p.pool, 12000, 256);
        CHECK(p.pool.info(0, SoundSlot::a).loop.on);
    }
}

TEST_CASE("keymap: each zone's gain and pan scale its layer", "[keymap][voice-pool]")
{
    KeymapZone right = dc_zone(0.5f, 0, 127, 62);
    right.gain_db = -6.0;
    right.pan = 0.5;
    const SamplerZone z = keymap_zone({right});
    Pool p(z);
    (void)p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0);
    const VoiceInfo info = p.pool.info(0, SoundSlot::a);
    const double g = std::pow(10.0, -6.0 / 20.0);
    CHECK(info.out_left == Approx(g * 0.5));
    CHECK(info.out_right == Approx(g));
    const auto [l, r] = render(p.pool, 0, 64);
    CHECK(l[20] == Approx(0.5 * g * 0.5));
    CHECK(r[20] == Approx(0.5 * g));

    // A stereo zone panned hard left: nothing on the right; through the
    // filter (stereo for a panned zone) too.
    KeymapZone left = zone_of_sample(Sample::make_stereo(rate, std::vector<float>(4800, 0.25f), std::vector<float>(4800, 0.5f)),
                                     0, 127, 62);
    left.pan = -1.0;
    for (const bool filtered : {false, true}) {
        SamplerZone y = keymap_zone({left, dc_zone(0.125f, 0, 127, 62)});
        y.keymap = Keymap::make({left});
        if (filtered) {
            y.filter.type = FilterType::low_pass;
            y.filter.cutoff_hz = 18000.0;
        }
        Pool q(y);
        (void)q.pool.note_on(y, nullptr, nullptr, 62, 1.0f, 0);
        const auto [ql, qr] = render(q.pool, 0, 2048);
        CHECK(std::abs(ql[1500]) > 0.2f);
        CHECK(std::abs(qr[1500]) < 1e-6f);
    }
    // A mono zone panned hard left through the filter: the left only.
    KeymapZone mono_left = dc_zone(0.5f, 0, 127, 62);
    mono_left.pan = -1.0;
    SamplerZone m = keymap_zone({mono_left});
    m.filter.type = FilterType::low_pass;
    m.filter.cutoff_hz = 18000.0;
    Pool mp(m);
    (void)mp.pool.note_on(m, nullptr, nullptr, 62, 1.0f, 0);
    const auto [ml, mr] = render(mp.pool, 0, 2048);
    CHECK(ml[1500] == Approx(0.5).margin(0.01));
    CHECK(std::abs(mr[1500]) < 1e-6f);
}

TEST_CASE("keymap: the tape is ignored and GLIDE plays a fresh note", "[keymap][voice-pool]")
{
    SamplerZone z = keymap_zone({dc_zone(0.5f, 0, 127, 62)});
    z.tape.on = true;
    z.tape.length_seconds = 0.001;
    Pool p(z);
    (void)p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0);
    CHECK(p.pool.info(0, SoundSlot::a).tape_left == -1);
    (void)render(p.pool, 0, 4800);
    CHECK(p.pool.active_voices() == 1); // past 1 ms of tape, still sounding
    CHECK_FALSE(p.pool.legato(0, z, nullptr, 62, 64, 480, 4800));
}

TEST_CASE("keymap: A a keymap and B a sample play together, slot by slot, B at its offset", "[keymap][voice-pool][ab]")
{
    SamplerZone z = keymap_zone({dc_zone(0.5f, 0, 127, 62), dc_zone(0.25f, 0, 127, 62)});
    z.b.sample = pun::test::dc_sample(0.125f, 48000);
    z.b.root_key = 50;
    z.b_offset_semitones = -12;
    z.balance = 0.5f;
    Pool p(z);
    CHECK(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0) == KeySource::root);
    CHECK(p.pool.last_b_source() == KeySource::root); // 62 - 12 = B's root
    CHECK(p.pool.active_voices() == 2);
    CHECK(zones_playing(p.pool) == std::multiset<int>{0, 1});
    CHECK(zones_playing(p.pool, SoundSlot::b) == std::multiset<int>{-1}); // B pairs with A's first zone
    // B as a keymap too, at its offset: its zones looked up at 50.
    z.b.keymap = Keymap::make({dc_zone(0.125f, 48, 52, 50), dc_zone(0.0625f, 60, 64, 62)});
    Pool q(z);
    (void)q.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0);
    CHECK(zones_playing(q.pool, SoundSlot::b) == std::multiset<int>{0});
}

TEST_CASE("keymap: past the cache budget the keys furthest from their roots are not cached", "[keymap][cache]")
{
    const auto s = pun::test::sine_sample(440.0, rate, 0.05); // 2400 frames
    const std::size_t copy = 2400 * sizeof(float);
    const auto km = Keymap::make({zone_of_sample(s, 60, 72, 66), zone_of_sample(s, 60, 72, 66)});
    PitchCacheSettings settings;
    settings.background = false;
    PitchCache cache(settings);
    CHECK(cache.set_keymap(km, 5 * copy + copy / 2) == 0); // nothing played or requested yet (ADR 0294)
    std::vector<std::uint8_t> every_key;
    for (int k = 60; k <= 72; ++k) {
        every_key.push_back(static_cast<std::uint8_t>(k));
    }
    cache.request_keys(every_key);
    CHECK(cache.keymap_planned_bytes() == 5 * copy);
    // Nearest the roots first, then by zone, then key.
    for (const auto& [zone, key] : std::vector<std::pair<int, int>>{{0, 65}, {0, 67}, {1, 65}, {1, 67}, {0, 64}}) {
        CHECK(cache.keymap_planned(static_cast<std::size_t>(zone), static_cast<std::uint8_t>(key)));
    }
    CHECK_FALSE(cache.keymap_planned(0, 66)); // the root as is
    CHECK_FALSE(cache.keymap_planned(1, 64));
    CHECK_FALSE(cache.keymap_planned(0, 72));
    CHECK(cache.pending_keys() == 5);
    CHECK(cache.render_all() == 5);
    CHECK(cache.stats().cached_bytes == 5 * copy);
    CHECK(cache.zone_copy(1, 67) != nullptr);
    CHECK(cache.zone_copy(1, 64) == nullptr);
    // A played key past the budget is not rendered.
    cache.note_played(72);
    CHECK(cache.render_all() == 0);
    // A new keymap with the same zones keeps their copies.
    const auto again = Keymap::make({zone_of_sample(s, 60, 72, 66), zone_of_sample(s, 60, 72, 66)});
    CHECK(cache.set_keymap(again, 5 * copy) == 5 * copy);
    CHECK(cache.render_all() == 0);
    CHECK(cache.zone_copy(0, 64) != nullptr);

    // Through the engine: the budget is shared; the selected track plays a
    // key past it live, another track doesn't sound it.
    EngineConfig config = manual_config();
    config.keymap_cache_bytes = 5 * copy;
    Engine engine(config);
    engine.prepare(rate, 128);
    for (std::size_t t = 0; t < 2; ++t) {
        auto snap = std::make_unique<ProjectSnapshot>();
        snap->zone.keymap = km;
        engine.publish(t, std::move(snap));
        engine.request_pitch_keys(t, every_key);
    }
    CHECK(engine.keymap_budget().used() == 5 * copy);
    CHECK(engine.pitch_cache(0, SoundSlot::a).render_all() == 5);
    CHECK(engine.pitch_cache(1, SoundSlot::a).render_all() == 0); // nothing left for track 2
    REQUIRE(engine.push_command(Command::make_note_on(65, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(72, 1.0f, 1, 0)));
    (void)run_engine(engine, 1);
    std::multiset<KeySource> sources;
    for (std::size_t i = 0; i < engine.voices().voice_count(); ++i) {
        const VoiceInfo v = engine.voices().info(i, SoundSlot::a);
        if (v.stage != AmpEnvelope::Stage::idle) {
            sources.insert(v.source);
        }
    }
    CHECK(sources == std::multiset<KeySource>{KeySource::cached, KeySource::cached, KeySource::live, KeySource::live});
    CHECK(engine.keys_not_cached() == 0);
    REQUIRE(engine.push_command(Command::make_note_on(65, 1.0f, 0, 1)));
    (void)run_engine(engine, 1);
    CHECK(engine.keys_not_cached() == 1);
}

TEST_CASE("keymap: a track's keymap round-trips through the engine's set state", "[keymap][sets]")
{
    KeymapZone a = dc_zone(0.5f, 40, 59, 50, 1, 80);
    a.start = 100;
    a.end = 4000;
    a.loop.on = true;
    a.loop.start = 1000;
    a.loop.end = 3000;
    a.gain_db = -3.0;
    a.pan = 0.25;
    a.group = 2;
    a.fine_tune_cents = 7.5;
    KeymapZone none = a;
    none.sample = nullptr; // dropped
    SetState state;
    state.tracks.resize(2);
    state.tracks[1].a.keymap = {a, none, dc_zone(0.25f, 60, 80, 70)};
    state.tracks[1].a.audio = pun::test::dc_sample(0.1f, 100); // a keymap holds only its zones
    state.tracks[1].b.keymap = {a};
    state.tracks[1].b.osc.wave = OscWave::sine; // the oscillator wins
    clamp_set_state(state);
    REQUIRE(state.tracks[1].a.keymap.size() == 2);
    CHECK(state.tracks[1].a.audio == nullptr);
    CHECK(state.tracks[1].b.keymap.empty());

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    REQUIRE(engine.restore_set(state));
    const SetState captured = engine.capture_set();
    REQUIRE(captured.tracks.size() >= 2);
    CHECK(captured.tracks[1] == state.tracks[1]);
    CHECK(captured.tracks[1].a.keymap[0].loop == a.loop);
    // Restoring it again changes nothing.
    const std::uint64_t revision = engine.set_revision();
    REQUIRE(engine.restore_set(captured));
    CHECK(engine.set_revision() == revision);
}

TEST_CASE("keymap: renders repeat bit for bit, whatever the block size", "[keymap][engine]")
{
    std::vector<KeymapZone> zones = {
        zone_of_sample(pun::test::sine_sample(300.0, 44100.0, 0.5, 0.4), 56, 63, 55, 1, 90),
        zone_of_sample(pun::test::sine_sample(500.0, 48000.0, 0.5, 0.3), 56, 63, 58, 91, 127),
        zone_of_sample(pun::test::sine_sample(700.0, 48000.0, 0.4, 0.3), 64, 70, 70),
        zone_of_sample(pun::test::sine_sample(800.0, 48000.0, 0.4, 0.3), 64, 70, 72),
    };
    zones[2].group = zones[3].group = 1;
    zones[2].pan = -0.5;
    zones[1].loop.on = true;
    zones[1].loop.start = 4000;
    zones[1].loop.end = 12000;
    const auto run = [&](std::uint32_t block) {
        Engine engine(manual_config());
        engine.prepare(rate, 128);
        auto s = std::make_unique<ProjectSnapshot>();
        s->zone.keymap = Keymap::make(zones);
        s->zone.filter.type = FilterType::low_pass;
        s->zone.filter.cutoff_hz = 3000.0;
        s->zone.amp.release_seconds = 0.03;
        engine.publish(0, std::move(s));
        engine.request_pitch_keys(std::vector<std::uint8_t>{60, 61, 66, 67}); // the keys it plays (ADR 0294)
        (void)engine.pitch_cache(0, SoundSlot::a).render_all();
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.5f, 3)));
        REQUIRE(engine.push_command(Command::make_note_on(61, 0.95f, 70)));
        REQUIRE(engine.push_command(Command::make_note_on(66, 0.7f, 100)));
        REQUIRE(engine.push_command(Command::make_note_on(67, 0.7f, 1000)));
        REQUIRE(engine.push_command(Command::make_note_off(66, 2000)));
        REQUIRE(engine.push_command(Command::make_note_on(66, 0.7f, 3000)));
        std::vector<float> out = run_engine(engine, static_cast<int>(16000 / block), block);
        CHECK(engine.keys_not_cached() == 0);
        // Interleaved per block: keep the left halves in frame order.
        std::vector<float> left;
        for (std::size_t i = 0; i < out.size(); i += 2 * block) {
            left.insert(left.end(), out.begin() + static_cast<std::ptrdiff_t>(i),
                        out.begin() + static_cast<std::ptrdiff_t>(i + block));
        }
        return left;
    };
    const auto a = run(128);
    const auto b = run(128);
    const auto c = run(64);
    CHECK(pun::test::peak(a) > 0.1);
    CHECK(a == b);
    CHECK(a == c);
}

TEST_CASE("keymap: through the engine PLAY starts every round robin from its first zones", "[keymap][engine]")
{
    std::vector<KeymapZone> zones = {dc_zone(0.5f, 0, 127, 62), dc_zone(0.25f, 0, 127, 62)};
    zones[0].group = zones[1].group = 1;
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone.keymap = Keymap::make(zones);
    s->zone.amp = pun::test::instant_envelope();
    engine.publish(0, std::move(s));
    const auto strike = [&] {
        REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f)));
        (void)run_engine(engine, 1);
        const int k = engine.voices().info(0, SoundSlot::a).keymap_zone;
        REQUIRE(engine.push_command(Command::make_note_off(62)));
        (void)run_engine(engine, 1);
        return k;
    };
    CHECK(strike() == 0);
    CHECK(strike() == 1);
    CHECK(strike() == 0);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    (void)run_engine(engine, 1);
    CHECK(strike() == 0);
    CHECK(strike() == 1);
}

TEST_CASE("keymap: playing keymaps, round robin, live keys and PANIC don't allocate or lock",
          "[keymap][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            std::vector<KeymapZone> zones;
            for (int k = 0; k < 12; ++k) {
                KeymapZone z = zone_of_sample(pun::test::sine_sample(200.0 + 37.0 * k, rate, 0.2, 0.2), 36 + 4 * (k % 6),
                                              39 + 4 * (k % 6), 37 + 4 * (k % 6), k < 6 ? 1 : 64, k < 6 ? 63 : 127);
                z.group = k % 3 == 0 ? 1u : 0u;
                z.pan = (k % 5 - 2) * 0.4;
                z.loop.on = k % 4 == 1;
                zones.push_back(z);
            }
            auto s = std::make_unique<ProjectSnapshot>();
            s->zone.keymap = Keymap::make(zones);
            s->zone.resampler = t % 2 == 0 ? ResamplerKind::sinc : ResamplerKind::linear;
            s->zone.amp.release_seconds = 0.01;
            if (t % 3 == 1) {
                s->zone.b.keymap = s->zone.keymap;
                s->zone.b_offset_semitones = 5;
                s->zone.filter.type = FilterType::low_pass;
            }
            if (t % 3 == 2) {
                s->zone.b.sample = pun::test::sine_sample(330.0, rate, 0.3, 0.2);
            }
            engine.publish(t, std::move(s));
            if (t == 0) { // one track cached (a debug render is slow); the others play live or not at all
                std::vector<std::uint8_t> keys; // the keys it plays (ADR 0294)
                for (int k = 34; k < 64; ++k) {
                    keys.push_back(static_cast<std::uint8_t>(k));
                }
                engine.request_pitch_keys(t, keys);
                (void)engine.pitch_cache(t, SoundSlot::a).render_all();
            }
        }
        std::vector<float> l(128);
        std::vector<float> r(128);
        float* outputs[] = {l.data(), r.data()};
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto k = static_cast<std::uint32_t>(round * 7 + static_cast<int>(t) * 3);
                const auto key = static_cast<std::uint8_t>(34 + k % 30);
                REQUIRE(engine.push_command(Command::make_note_on(key, (k % 2 == 0) ? 0.3f : 0.9f, k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(key, 100 + k % 100, t8)));
            }
            if (round == 10) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            for (int b = 0; b < 4; ++b) {
                engine.render(outputs, 2, 128);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

namespace {

// A keymap over all 128 keys, as a pack instrument's (ADR 0292): 4 ranges
// of 32 keys rooted at 16, 48, 80 and 112, in 2 velocity layers (1-63,
// 64-127); every zone plays `s`.
std::shared_ptr<const Keymap> full_keyboard(const std::shared_ptr<const Sample>& s)
{
    std::vector<KeymapZone> zones;
    for (int layer = 0; layer < 2; ++layer) {
        for (int r = 0; r < 4; ++r) {
            zones.push_back(zone_of_sample(s, 32 * r, 32 * r + 31, 32 * r + 16, layer == 0 ? 1 : 64,
                                           layer == 0 ? 63 : 127));
        }
    }
    return Keymap::make(std::move(zones));
}

void publish_keymap(Engine& engine, std::size_t track, const std::shared_ptr<const Keymap>& km)
{
    auto snap = std::make_unique<ProjectSnapshot>();
    snap->zone.keymap = km;
    snap->zone.amp = pun::test::instant_envelope();
    snap->zone.resampler = ResamplerKind::linear;
    engine.publish(track, std::move(snap));
}

// The sources of the engine's sounding A layers.
std::multiset<KeySource> sounding(const Engine& engine)
{
    std::multiset<KeySource> out;
    for (std::size_t i = 0; i < engine.voices().voice_count(); ++i) {
        const VoiceInfo v = engine.voices().info(i, SoundSlot::a);
        if (v.stage != AmpEnvelope::Stage::idle) {
            out.insert(v.source);
        }
    }
    return out;
}

} // namespace

TEST_CASE("keymap: a 128-key keymap caches only the keys played and requested, not every key it covers",
          "[keymap][cache][engine]")
{
    // Issue #251, ADR 0294.
    const auto s = pun::test::sine_sample(440.0, rate, 0.1); // 4800 frames, mono
    const std::size_t copy = 4800 * sizeof(float);
    const auto km = full_keyboard(s);
    REQUIRE(km != nullptr);
    std::size_t every_key = 0; // the copies caching every covered key takes (before ADR 0294)
    for (const KeymapZone& z : km->zones()) {
        every_key += static_cast<std::size_t>(z.key_hi - z.key_lo); // every key but the root
    }
    REQUIRE(every_key == 248);

    Engine engine(manual_config());
    engine.prepare(rate, 128);
    publish_keymap(engine, 0, km);
    PitchCache& cache = engine.pitch_cache(0, SoundSlot::a);
    CHECK(cache.pending_keys() == 0);
    CHECK(cache.render_all() == 0); // nothing played or requested yet
    CHECK(engine.keymap_budget().used() == 0);

    // A clip's notes (requested), and two keys played on the selected
    // track: live, as uncached keys.
    engine.request_pitch_keys(std::vector<std::uint8_t>{60, 64, 67});
    CHECK(engine.keymap_budget().used() == 6 * copy); // each key in both layers
    REQUIRE(engine.push_command(Command::make_note_on(40, 0.3f)));
    REQUIRE(engine.push_command(Command::make_note_on(90, 0.9f)));
    (void)run_engine(engine, 1);
    CHECK(sounding(engine) == std::multiset<KeySource>{KeySource::live, KeySource::live});
    REQUIRE(engine.push_command(Command::make_note_off(40)));
    REQUIRE(engine.push_command(Command::make_note_off(90)));
    (void)run_engine(engine, 4);

    // Played keys first (nearest their roots), then the requested ones; each
    // in every zone covering it, whatever velocity played it.
    CHECK(cache.render_all() == 10);
    CHECK(cache.render_order() == std::vector<std::uint8_t>{40, 40, 90, 90, 60, 60, 64, 64, 67, 67});
    const PitchCache::Stats stats = cache.stats();
    CHECK(stats.cached_keys == 10);
    CHECK(stats.cached_bytes == 10 * copy);
    CHECK(cache.keymap_planned_bytes() == 10 * copy);
    CHECK(engine.keymap_budget().used() == 10 * copy);
    const std::set<int> wanted = {40, 60, 64, 67, 90};
    std::size_t copies = 0;
    for (std::size_t k = 0; k < km->size(); ++k) {
        for (int key = 0; key < 128; ++key) {
            const bool has = cache.zone_copy(k, static_cast<std::uint8_t>(key)) != nullptr;
            copies += has ? 1 : 0;
            if (has) {
                CHECK(wanted.count(key) == 1);
            }
        }
    }
    CHECK(copies == 10);
    WARN("128-key keymap, 8 zones of a " << copy << "-byte sample: every covered key " << every_key << " copies, "
                                         << static_cast<double>(every_key * copy) / 1e6 << " MB; 2 keys played and 3 "
                                         << "requested: " << stats.cached_keys << " copies, "
                                         << static_cast<double>(stats.cached_bytes) / 1e6 << " MB");

    // A new keymap of the same zones (an edit) keeps the copies and the keys.
    publish_keymap(engine, 0, full_keyboard(s));
    CHECK(cache.render_all() == 0);
    CHECK(cache.stats().cached_keys == 10);
    CHECK(engine.keymap_budget().used() == 10 * copy);
    // Leaving keymaps gives the budget back.
    engine.publish(0, std::make_unique<ProjectSnapshot>());
    CHECK(engine.keymap_budget().used() == 0);
}

TEST_CASE("keymap: a key's first press plays as an uncached key, its second press a copy", "[keymap][cache][engine]")
{
    // Issue #251, ADR 0294: on the selected track the first press plays
    // live, on another it isn't sounded; then the key's copies are rendered
    // (every zone on it, any velocity), and the next press plays one.
    const auto km = full_keyboard(pun::test::sine_sample(440.0, rate, 0.1));
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    publish_keymap(engine, 0, km);
    publish_keymap(engine, 1, km);

    REQUIRE(engine.push_command(Command::make_note_on(40, 0.3f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(70, 0.3f, 0, 1)));
    (void)run_engine(engine, 1);
    CHECK(sounding(engine) == std::multiset<KeySource>{KeySource::live});
    CHECK(engine.keys_not_cached() == 1);
    REQUIRE(engine.push_command(Command::make_note_off(40, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_off(70, 0, 1)));
    (void)run_engine(engine, 4);
    CHECK(sounding(engine).empty());

    CHECK(engine.pitch_cache(0, SoundSlot::a).render_all() == 2);
    CHECK(engine.pitch_cache(1, SoundSlot::a).render_all() == 2);
    (void)run_engine(engine, 1); // the copies are picked up

    // The other velocity layer: its copy was rendered with the first.
    REQUIRE(engine.push_command(Command::make_note_on(40, 0.9f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(70, 0.9f, 0, 1)));
    (void)run_engine(engine, 1);
    CHECK(sounding(engine) == std::multiset<KeySource>{KeySource::cached, KeySource::cached});
    CHECK(engine.keys_not_cached() == 1);
    // Nothing more to render: a cached key isn't played "uncached".
    CHECK(engine.pitch_cache(0, SoundSlot::a).render_all() == 0);
    CHECK(engine.pitch_cache(1, SoundSlot::a).render_all() == 0);
}

TEST_CASE("keymap: a clip's notes are requested for a keymap sound, which plays them cached from the first",
          "[keymap][cache][engine][clips]")
{
    // Issue #251, ADR 0294: a track other than the selected one plays no
    // uncached key, so its clip's notes get copies when the clip plays.
    const auto km = full_keyboard(pun::test::sine_sample(440.0, rate, 0.1, 0.5));
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    publish_keymap(engine, 1, km);
    ClipContents c;
    c.beats = 4;
    c.notes = {ClipNote{50, 0, 240, 100, false}, ClipNote{70, 960, 240, 100, false},
               ClipNote{95, 1920, 240, 100, false}};
    const ClipId id = engine.clip_store().create(normalize(std::move(c)));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(1, id));

    PitchCache& cache = engine.pitch_cache(1, SoundSlot::a);
    CHECK(cache.render_all() == 6); // 3 notes, each in both layers
    for (const int key : {50, 70, 95}) {
        for (std::size_t k = 0; k < km->size(); ++k) {
            const KeymapZone& z = km->zones()[k];
            const bool covers = key >= z.key_lo && key <= z.key_hi;
            CHECK((cache.zone_copy(k, static_cast<std::uint8_t>(key)) != nullptr) == covers);
        }
    }
    CHECK(cache.stats().cached_keys == 6);

    const auto out = run_engine(engine, static_cast<int>(2.5 * rate / 128)); // the bar, at 120 BPM or faster
    CHECK(pun::test::peak(out) > 0.1);
    CHECK(engine.keys_not_cached() == 0);

    // Keys requested before the track's sound is a keymap count too (a
    // chain requests each scene's clips in turn, each replacing the last).
    engine.request_pitch_keys(2, std::vector<std::uint8_t>{50});
    engine.request_pitch_keys(2, std::vector<std::uint8_t>{70});
    publish_keymap(engine, 2, km);
    CHECK(engine.pitch_cache(2, SoundSlot::a).render_all() == 4);
    CHECK(engine.pitch_cache(2, SoundSlot::a).render_order() == std::vector<std::uint8_t>{70, 70, 50, 50});
}
