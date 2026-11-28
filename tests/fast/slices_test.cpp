// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SLICES (issue #183, ADR 0209): a sound's PLAY mode KEYS / SLICES. In
// SLICES slice i plays on C3 + i at the sound's own pitch, exactly its frames
// of the shaped sound (S-E mapped as the loop's points are), gated or
// ONE-SHOT, CHOKE cutting the slice playing, the envelopes per slice, the
// direction within a slice; A and B each in their own mode; an oscillator
// ignores it. In the voice pool, then through the engine (determinism, the
// audio-thread guard).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t ramp_frames = 10000;

// Frame i is (i + 1) x 1e-5: every frame tells which one it is.
float ramp_value(std::size_t i) { return static_cast<float>(static_cast<double>(i + 1) * 1e-5); }

std::shared_ptr<const Sample> ramp(std::size_t frames = ramp_frames, std::size_t from = 0)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = ramp_value(from + i);
    }
    return Sample::make_mono(rate, v);
}

// A ramp in SLICES: slices [0, 1000), [1000, 2500), [2500, 6000), [6000, 10000).
SamplerZone sliced_zone()
{
    SamplerZone z;
    z.sample = ramp();
    z.root_key = 48; // ignored by a slice
    z.fine_tune_cents = 30.0;
    z.amp = pun::test::instant_envelope();
    z.resampler = ResamplerKind::linear; // integer reads are exact
    z.slices.play = PlayMode::slices;
    const std::int64_t markers[] = {0, 1000, 2500, 6000};
    z.slices.set_markers(markers);
    return z;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

struct Pool {
    VoicePool pool{8, 4, 2};
    explicit Pool(const SamplerZone& z)
    {
        pool.prepare(rate);
        sync(z);
    }
    void sync(const SamplerZone& z)
    {
        pool.set_direction(z.direction);
        pool.set_loop(z);
        pool.set_balance(z);
        pool.set_envelope(z);
        pool.set_filter(z);
        pool.set_fm(z);
    }
};

// Renders [from, to) of the pool into out (channel 0).
void render(VoicePool& pool, std::vector<float>& out, std::int64_t from, std::int64_t to, std::uint32_t block = 64)
{
    if (out.size() < static_cast<std::size_t>(to)) {
        out.resize(static_cast<std::size_t>(to), 0.0f);
    }
    std::vector<float> right(out.size(), 0.0f);
    for (std::int64_t at = from; at < to;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, to - at));
        pool.render(out.data() + at, right.data() + at, n, at);
        at += n;
    }
}

// The last non-zero frame + 1 (0: silent).
std::size_t sounding(const std::vector<float>& v)
{
    for (std::size_t i = v.size(); i > 0; --i) {
        if (v[i - 1] != 0.0f) {
            return i;
        }
    }
    return 0;
}

VoiceInfo layer(const VoicePool& pool, SoundSlot s = SoundSlot::a)
{
    for (std::size_t i = 0; i < pool.voice_count(); ++i) {
        const VoiceInfo v = pool.info(i, s);
        if (v.stage != AmpEnvelope::Stage::idle) {
            return v;
        }
    }
    return {};
}

// out[at + k] is slice frame from + k (forward) for the slice's frames
// before its end's declick, then the declick, then silence.
void check_segment(const std::vector<float>& out, std::size_t at, std::size_t from, std::size_t to,
                   std::uint32_t declick)
{
    const std::size_t len = to - from;
    bool exact = true;
    for (std::size_t k = 0; k + declick < len; ++k) {
        exact = exact && out[at + k] == ramp_value(from + k);
    }
    CHECK(exact);
    for (std::size_t k = len - declick; k < len; ++k) { // fading to its end, never past the frame
        CHECK(std::abs(out[at + k]) <= ramp_value(from + k) + 1e-9f);
        CHECK(out[at + k] != 0.0f);
    }
    CHECK(sounding(out) == at + len);
}

} // namespace

TEST_CASE("slices: slice i plays on C3 + i; keys outside the slices play nothing", "[slices][voice-pool]")
{
    const SamplerZone z = sliced_zone();
    for (int key = 50; key < 70; ++key) {
        INFO("key " << key);
        Pool p(z);
        const KeySource s = p.pool.note_on(z, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0);
        if (key >= 60 && key < 64) {
            CHECK(s == KeySource::root); // the root path, whatever the root and fine tune
            const VoiceInfo v = layer(p.pool);
            CHECK(v.slice);
            CHECK(v.shift_semitones == 0.0);
            CHECK(v.rate == 1.0);
            const double starts[] = {0, 1000, 2500, 6000, 10000};
            CHECK(v.slice_from == starts[key - 60]);
            CHECK(v.slice_to == starts[key - 59]);
            CHECK(v.loop.on == false);
            CHECK(p.pool.active_voices() == 1);
        } else {
            CHECK(s == KeySource::none);
            CHECK(p.pool.active_voices() == 0);
        }
    }
    // KEYS (the markers kept) plays every key chromatically again.
    SamplerZone keys = z;
    keys.slices.play = PlayMode::keys;
    Pool p(keys);
    keys.fine_tune_cents = 0.0;
    CHECK(p.pool.note_on(keys, nullptr, nullptr, 48, 1.0f, 0) == KeySource::root); // the root key
    CHECK(p.pool.note_on(keys, nullptr, nullptr, 50, 1.0f, 0) == KeySource::live); // chromatic
    CHECK_FALSE(p.pool.info(0).slice);
    CHECK_FALSE(p.pool.info(1).slice);
}

TEST_CASE("slices: each slice plays exactly its frames, ending at the next marker or E", "[slices][voice-pool]")
{
    const SamplerZone z = sliced_zone();
    const std::size_t bounds[] = {0, 1000, 2500, 6000, 10000};
    for (std::size_t i = 0; i < 4; ++i) {
        INFO("slice " << i);
        Pool p(z);
        std::vector<float> out;
        render(p.pool, out, 0, 100);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, static_cast<std::uint8_t>(60 + i), 1.0f, 100) == KeySource::root);
        render(p.pool, out, 100, 12000);
        CHECK(sounding(std::vector<float>(out.begin(), out.begin() + 100)) == 0);
        check_segment(out, 100, bounds[i], bounds[i + 1], p.pool.declick_frames());
        CHECK(p.pool.active_voices() == 0);
    }
}

TEST_CASE("slices: the markers are source frames, mapped onto the shaped sound as S-E and the speed say",
          "[slices][voice-pool]")
{
    // S = 2000, E = 10000 at speed 1: the playable sound is source frames
    // [2000, 10000), so marker 3000 is frame 1000 of it.
    SamplerZone z = sliced_zone();
    z.source = ramp(12000);
    z.sample = ramp(8000, 2000);
    z.shape_readout.start = 2000;
    z.shape_readout.end = 10000;
    z.shape_readout.frames = 8000;
    const std::int64_t markers[] = {1500, 3000, 9000, 11000}; // before S: S; past E: E (an empty slice)
    z.slices.set_markers(markers);
    {
        Pool p(z);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 60, 1.0f, 0) == KeySource::root);
        std::vector<float> out;
        render(p.pool, out, 0, 9000);
        check_segment(out, 0, 2000, 3000, p.pool.declick_frames()); // shaped [0, 1000)
    }
    {
        Pool p(z);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
        CHECK(layer(p.pool).slice_from == 1000.0);
        CHECK(layer(p.pool).slice_to == 7000.0);
        Pool q(z);
        CHECK(q.pool.note_on(z, nullptr, nullptr, 63, 1.0f, 0) == KeySource::none); // E to E: no frames
    }
    // At speed 2 (half as many frames): marker 3000 is frame 500.
    z.shape_readout.speed = 2.0;
    z.shape_readout.frames = 4000;
    z.sample = ramp(4000);
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    CHECK(layer(p.pool).slice_from == 500.0);
    CHECK(layer(p.pool).slice_to == 3500.0);
}

TEST_CASE("slices: gated, a released key goes into release; ONE-SHOT plays to the slice's end",
          "[slices][voice-pool]")
{
    SamplerZone z = sliced_zone();
    {
        Pool p(z);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
        std::vector<float> out;
        render(p.pool, out, 0, 300);
        p.pool.note_off(61, 300); // release 0: silent from here
        render(p.pool, out, 300, 3000);
        CHECK(sounding(out) == 300);
        CHECK(p.pool.active_voices() == 0);
    }
    {
        z.amp.release_seconds = 0.01; // 480 frames of release
        Pool p(z);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
        std::vector<float> out;
        render(p.pool, out, 0, 300);
        p.pool.note_off(61, 300);
        CHECK(layer(p.pool).stage == AmpEnvelope::Stage::release);
        render(p.pool, out, 300, 3000);
        CHECK(sounding(out) == 300 + 479); // the release's last frame lands on 0
    }
    z.slices.one_shot = true;
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    std::vector<float> out;
    render(p.pool, out, 0, 300);
    p.pool.note_off(61, 300);
    CHECK(layer(p.pool).stage == AmpEnvelope::Stage::sustain);
    CHECK(layer(p.pool).one_shot);
    render(p.pool, out, 300, 3000);
    check_segment(out, 0, 1000, 2500, p.pool.declick_frames()); // the whole slice
    // PANIC still releases a one-shot.
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 63, 1.0f, 3000) == KeySource::root);
    render(p.pool, out, 3000, 3100);
    p.pool.release_all(3100);
    render(p.pool, out, 3100, 8000);
    CHECK(sounding(out) <= 3100 + 480);
    CHECK(p.pool.active_voices() == 0);
}

TEST_CASE("slices: CHOKE, a new slice cuts the one playing with a short declick; off, they overlap",
          "[slices][voice-pool]")
{
    SamplerZone z = sliced_zone();
    {
        Pool p(z); // CHOKE off: polyphonic
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0) == KeySource::root);
        std::vector<float> out;
        render(p.pool, out, 0, 300);
        REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 300) == KeySource::root);
        render(p.pool, out, 300, 400);
        CHECK(p.pool.active_voices() == 2);
        CHECK(out[399] == ramp_value(2500 + 399) + ramp_value(1000 + 99));
    }
    z.slices.choke = true;
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 0) == KeySource::root);
    std::vector<float> out;
    render(p.pool, out, 0, 300);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 300) == KeySource::root);
    const std::uint32_t d = p.pool.declick_frames();
    render(p.pool, out, 300, 400);
    CHECK(p.pool.active_voices() == 1);
    render(p.pool, out, 400, 3000);
    // Over the declick the old slice fades out under the new one.
    for (std::uint32_t k = 0; k + 1 < d; ++k) {
        const float alone = ramp_value(1000 + k);
        CHECK(out[300 + k] > alone);
        CHECK(out[300 + k] < alone + ramp_value(2500 + 300 + k));
    }
    // Then only the new slice, to its end.
    bool exact = true;
    for (std::size_t k = d; k + d < 1500; ++k) {
        exact = exact && out[300 + k] == ramp_value(1000 + k);
    }
    CHECK(exact);
    CHECK(sounding(out) == 300 + 1500);
    // A key outside the slices chokes nothing.
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 63, 1.0f, 3000) == KeySource::root);
    CHECK(p.pool.note_on(z, nullptr, nullptr, 70, 1.0f, 3010) == KeySource::none);
    CHECK(layer(p.pool).stage == AmpEnvelope::Stage::sustain);
}

TEST_CASE("slices: the AMP, FILTER and FM envelopes start again with each slice", "[slices][voice-pool]")
{
    SamplerZone z = sliced_zone();
    z.amp.attack_seconds = 0.01; // 480 frames
    z.filter.type = FilterType::low_pass;
    z.filter.envelope.attack_seconds = 0.02;
    z.fm.amount = 1.0;
    z.fm.envelope.attack_seconds = 0.02;
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 63, 1.0f, 0) == KeySource::root);
    std::vector<float> out;
    render(p.pool, out, 0, 600);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 600) == KeySource::root);
    render(p.pool, out, 600, 840);
    // Each slot's envelopes: the first slice's past its attack, the second's half-way.
    std::vector<VoiceInfo> v;
    for (std::size_t s = 0; s < p.pool.voice_count(); ++s) {
        if (p.pool.info(s).stage != AmpEnvelope::Stage::idle) {
            v.push_back(p.pool.info(s));
        }
    }
    REQUIRE(v.size() == 2);
    std::sort(v.begin(), v.end(), [](const VoiceInfo& x, const VoiceInfo& y) { return x.start_time < y.start_time; });
    CHECK(v[0].note == 63);
    CHECK(v[0].envelope_level == Approx(1.0f));
    CHECK(v[1].note == 62);
    CHECK(v[1].envelope_level == Approx(240.0f / 480.0f).margin(0.01));
    CHECK(v[0].filter_envelope_level > v[1].filter_envelope_level + 0.3f);
    CHECK(v[1].filter_envelope_level == Approx(0.25f).margin(0.02));
    CHECK(v[0].fm_envelope_level > v[1].fm_envelope_level + 0.3f);
    CHECK(v[1].fm_envelope_level == Approx(0.25f).margin(0.02));
}

TEST_CASE("slices: reverse plays a slice backwards, from its last frame to its first", "[slices][voice-pool]")
{
    SamplerZone z = sliced_zone();
    z.direction = PlayDirection::reverse;
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    std::vector<float> out;
    render(p.pool, out, 0, 4000);
    const std::uint32_t d = p.pool.declick_frames();
    bool exact = true;
    for (std::size_t k = 0; k + d < 1500; ++k) {
        exact = exact && out[k] == ramp_value(2499 - k);
    }
    CHECK(exact);
    CHECK(out[1499] != 0.0f);
    CHECK(sounding(out) == 1500);
    // P-P (no loop in SLICES) plays forward.
    z.direction = PlayDirection::ping_pong;
    z.loop.on = true;
    Pool q(z);
    REQUIRE(q.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    std::vector<float> fwd;
    render(q.pool, fwd, 0, 4000);
    check_segment(fwd, 0, 1000, 2500, d);
}

TEST_CASE("slices: A in SLICES and B in KEYS both play on a key, each in its own mode", "[slices][voice-pool][ab]")
{
    SamplerZone z = sliced_zone();
    z.b.sample = pun::test::dc_sample(0.5f, 20000);
    z.b.root_key = 61; // B's root plays as is
    z.balance = 0.5f;
    Pool p(z);
    CHECK(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    CHECK(p.pool.last_b_source() == KeySource::root);
    CHECK(p.pool.info(0, SoundSlot::a).slice);
    CHECK_FALSE(p.pool.info(0, SoundSlot::b).slice);
    std::vector<float> out;
    render(p.pool, out, 0, 5000);
    const BalanceGains g = balance_gains(z);
    CHECK(out[10] == Approx(ramp_value(1010) * g.a + 0.5f * g.b));
    CHECK(out[3000] == Approx(0.5f * g.b)); // A's slice ended; B plays on
    CHECK(p.pool.active_voices() == 1);

    // A key outside A's slices still plays B.
    SamplerZone wide = z;
    wide.b.root_key = 70;
    Pool q(wide);
    CHECK(q.pool.note_on(wide, nullptr, nullptr, 70, 1.0f, 0) == KeySource::none);
    CHECK(q.pool.last_b_source() == KeySource::root);
    CHECK(q.pool.active_voices() == 1);

    // B in SLICES maps from the key itself (its offset is a pitch).
    SamplerZone both = z;
    both.b.sample = ramp();
    both.b.slices = z.slices;
    const std::int64_t b_markers[] = {5000, 7000};
    both.b.slices.set_markers(b_markers);
    both.b_offset_semitones = 7;
    Pool r(both);
    CHECK(r.pool.note_on(both, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    CHECK(r.pool.last_b_source() == KeySource::root);
    CHECK(r.pool.info(0, SoundSlot::a).slice_from == 1000.0);
    CHECK(r.pool.info(0, SoundSlot::b).slice_from == 7000.0);
    CHECK(r.pool.info(0, SoundSlot::b).slice_to == 10000.0);
}

TEST_CASE("slices: an oscillator ignores SLICES", "[slices][voice-pool][osc]")
{
    SamplerZone z = sliced_zone();
    z.osc.wave = OscWave::saw;
    Pool p(z);
    CHECK(p.pool.note_on(z, nullptr, nullptr, 75, 1.0f, 0) == KeySource::osc);
    CHECK_FALSE(layer(p.pool).slice);
    p.pool.note_off(75, 100);
    CHECK(layer(p.pool).stage != AmpEnvelope::Stage::sustain);
}

TEST_CASE("slices: the tape is ignored, a legato plays a fresh note, and a render doesn't depend on its blocks",
          "[slices][voice-pool]")
{
    SamplerZone z = sliced_zone();
    z.tape.on = true;
    z.tape.length_seconds = 0.001; // 48 frames: a key would stop there
    Pool p(z);
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 61, 1.0f, 0) == KeySource::root);
    CHECK(layer(p.pool).tape_left == -1);
    std::vector<float> out;
    render(p.pool, out, 0, 3000);
    check_segment(out, 0, 1000, 2500, p.pool.declick_frames());
    // GLIDE: no slide between slices.
    REQUIRE(p.pool.note_on(z, nullptr, nullptr, 62, 1.0f, 3000) == KeySource::root);
    CHECK_FALSE(p.pool.legato(0, z, nullptr, 62, 63, 480, 3010));

    // Choke, one-shot, reverse, a release, at any block size: the same frames.
    SamplerZone busy = sliced_zone();
    busy.slices.choke = true;
    busy.amp.release_seconds = 0.005;
    busy.amp.attack_seconds = 0.001;
    busy.direction = PlayDirection::reverse;
    std::vector<float> reference;
    for (const std::uint32_t block : {1u, 37u, 64u, 512u}) {
        INFO("block " << block);
        Pool q(busy);
        std::vector<float> o;
        const std::int64_t times[] = {0, 700, 1900, 4000};
        const std::uint8_t keys[] = {60, 62, 61, 63};
        std::int64_t at = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            render(q.pool, o, at, times[i], block);
            at = times[i];
            q.pool.note_on(busy, nullptr, nullptr, keys[i], 0.8f, at);
            if (i == 2) {
                render(q.pool, o, at, at + 333, block);
                at += 333;
                q.pool.note_off(61, at);
            }
        }
        render(q.pool, o, at, 12000, block);
        if (reference.empty()) {
            reference = o;
        } else {
            CHECK(o == reference);
        }
    }
}

TEST_CASE("slices: through the engine a sliced track plays its slices and renders repeat bit for bit",
          "[slices][engine]")
{
    const auto run = [] {
        Engine engine(manual_config());
        engine.prepare(rate, 128);
        auto s = std::make_unique<ProjectSnapshot>();
        s->zone = sliced_zone();
        s->zone.resampler = ResamplerKind::sinc;
        s->zone.slices.choke = true;
        engine.publish(0, std::move(s));
        std::vector<float> out;
        std::vector<float> l(128);
        std::vector<float> r(128);
        float* outputs[] = {l.data(), r.data()};
        REQUIRE(engine.push_command(Command::make_note_on(61, 1.0f, 10)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.7f, 500)));
        for (int i = 0; i < 40; ++i) {
            if (i == 20) {
                REQUIRE(engine.push_command(Command::make_note_on(63, 0.9f, 5)));
            }
            engine.render(outputs, 2, 128);
            out.insert(out.end(), l.begin(), l.end());
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(engine.keys_not_cached() == 0);
        return out;
    };
    const auto a = run();
    const auto b = run();
    CHECK(sounding(a) > 2560);
    CHECK(a == b);
}

TEST_CASE("slices: playing, choking, one-shots and reverse slices don't allocate or lock",
          "[slices][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            SamplerZone z = sliced_zone();
            z.resampler = t % 2 == 0 ? ResamplerKind::sinc : ResamplerKind::linear;
            z.slices.choke = t % 3 == 0;
            z.slices.one_shot = t % 4 == 1;
            z.direction = t % 5 == 2 ? PlayDirection::reverse : PlayDirection::forward;
            z.amp.release_seconds = 0.01;
            if (t % 2 == 1) {
                z.b.sample = ramp();
                z.b.slices = z.slices;
                z.b.slices.play = t % 4 == 3 ? PlayMode::slices : PlayMode::keys;
                z.b.root_key = 61;
            }
            auto s = std::make_unique<ProjectSnapshot>();
            s->zone = z;
            engine.publish(t, std::move(s));
        }
        std::vector<float> l(128);
        std::vector<float> r(128);
        float* outputs[] = {l.data(), r.data()};
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto k = static_cast<std::uint32_t>(round * 7 + static_cast<int>(t) * 3);
                const auto key = static_cast<std::uint8_t>(58 + k % 8);
                REQUIRE(engine.push_command(Command::make_note_on(key, 0.8f, k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(key, 100 + k % 100, t8)));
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
