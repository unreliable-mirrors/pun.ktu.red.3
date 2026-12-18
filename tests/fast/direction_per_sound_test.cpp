// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Direction per sound (issue #442, ADR 0466 item 9, amends 0049): sound A
// and sound B each have their own Direction (zone.direction, b_direction).
// FWD, REV, and P-P with the sound's own loop; a slice plays its sound's
// direction; SPEECH reads its own FWD / REV; a keymap keeps its own as any
// sound. Offline renders, no device.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t ramp_frames = 4800;

// 0 at the first frame up to ~1 at the last: where a read starts tells its direction.
std::shared_ptr<const Sample> ramp()
{
    std::vector<float> v(ramp_frames);
    for (std::size_t i = 0; i < ramp_frames; ++i) {
        v[i] = static_cast<float>(i) / static_cast<float>(ramp_frames);
    }
    return Sample::make_mono(rate, v);
}

// A and B the same ramp, each played at its root (C3) on C3.
SamplerZone ab_zone(PlayDirection a, PlayDirection b)
{
    SamplerZone z;
    z.sample = ramp();
    z.root_key = 60;
    z.b.sample = ramp();
    z.b.root_key = 60;
    z.amp = pun::test::instant_envelope();
    z.resampler = ResamplerKind::linear; // integer reads are exact
    z.direction = a;
    z.b_direction = b;
    return z;
}

struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    std::int64_t now = 0;
    std::vector<float> out;

    explicit Pool(SamplerZone z) : zone(std::move(z))
    {
        pool.prepare(rate);
        follow();
    }
    // As the engine does every block.
    void follow()
    {
        pool.set_direction(0, zone);
        pool.set_loop(zone);
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_filter(zone);
        pool.set_osc(zone);
        pool.set_speech(zone);
        pool.set_fm(zone);
        pool.set_pitch_env(zone);
    }
    KeySource on(int note, SpeechNote words = {})
    {
        return pool.note_on(0, zone, true, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, now,
                            words);
    }
    void render(std::size_t frames)
    {
        std::vector<float> l(64);
        std::vector<float> r(64);
        for (std::size_t done = 0; done < frames; done += 64) {
            follow();
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            pool.render(l.data(), r.data(), 64, now);
            out.insert(out.end(), l.begin(), l.end());
            now += 64;
        }
    }
    // The sounding layer `layer` of the first busy slot.
    [[nodiscard]] std::optional<VoiceInfo> layer(SoundSlot which) const
    {
        for (std::size_t i = 0; i < pool.voice_count(); ++i) {
            const VoiceInfo v = pool.info(i, which);
            if (v.stage != AmpEnvelope::Stage::idle) {
                return v;
            }
        }
        return std::nullopt;
    }
};

} // namespace

TEST_CASE("direction per sound: A FWD and B REV, each layer plays its own", "[direction][ab]")
{
    // Balance 0 hears A alone, 1 B alone: the same key, the same ramp.
    const auto first = [](float balance) {
        SamplerZone z = ab_zone(PlayDirection::forward, PlayDirection::reverse);
        z.balance = balance;
        Pool p(z);
        REQUIRE(p.on(60) == KeySource::root);
        p.render(640);
        const auto a = p.layer(SoundSlot::a);
        const auto b = p.layer(SoundSlot::b);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(a->rate > 0.0);
        CHECK(b->rate < 0.0);
        CHECK(a->position < 1000.0);
        CHECK(b->position > static_cast<double>(ramp_frames) - 1000.0);
        return p.out;
    };
    const auto a_alone = first(0.0f);
    const auto b_alone = first(1.0f);
    // A reads up from 0, B down from the top.
    constexpr float top = static_cast<float>(ramp_frames);
    CHECK(std::fabs(a_alone[100] - 100.0f / top) < 0.01f);
    CHECK(std::fabs(b_alone[100] - (top - 1.0f - 100.0f) / top) < 0.01f);
    CHECK(a_alone[600] > a_alone[100]);
    CHECK(b_alone[600] < b_alone[100]);
}

TEST_CASE("direction per sound: a change turns only that sound's layer", "[direction][ab]")
{
    Pool p(ab_zone(PlayDirection::forward, PlayDirection::forward));
    REQUIRE(p.on(60) == KeySource::root);
    p.render(1024);
    p.zone.b_direction = PlayDirection::reverse;
    p.render(1024);
    CHECK(p.layer(SoundSlot::a)->rate > 0.0);
    CHECK(p.layer(SoundSlot::b)->rate < 0.0);
    p.zone.direction = PlayDirection::reverse;
    p.zone.b_direction = PlayDirection::forward;
    p.render(1024);
    CHECK(p.layer(SoundSlot::a)->rate < 0.0);
    CHECK(p.layer(SoundSlot::b)->rate > 0.0);
}

TEST_CASE("direction per sound: P-P with each sound's own loop; B's refused without one", "[direction][ab][loop]")
{
    SamplerZone z = ab_zone(PlayDirection::ping_pong, PlayDirection::forward);
    z.loop = ZoneLoop{true, 1000, 2000, 0.0};
    z.b.loop = ZoneLoop{true, 1000, 2000, 0.0};
    CHECK(direction_refusal(z, SoundSlot::a) == nullptr);
    CHECK(direction_refusal(z, SoundSlot::b) == nullptr);
    Pool p(z);
    REQUIRE(p.on(60) == KeySource::root);
    // A bounces between its points; B wraps, always forward.
    bool a_back = false;
    bool b_back = false;
    for (int i = 0; i < 60; ++i) {
        p.render(128);
        a_back = a_back || p.layer(SoundSlot::a)->rate < 0.0;
        b_back = b_back || p.layer(SoundSlot::b)->rate < 0.0;
        CHECK(p.layer(SoundSlot::a)->position >= 0.0);
    }
    CHECK(a_back);
    CHECK_FALSE(b_back);

    // B in P-P without its loop: refused, plays forward; A's loop doesn't count.
    SamplerZone nb = ab_zone(PlayDirection::forward, PlayDirection::ping_pong);
    nb.loop = ZoneLoop{true, 1000, 2000, 0.0};
    REQUIRE(direction_refusal(nb, SoundSlot::b) != nullptr);
    CHECK(std::strcmp(direction_refusal(nb, SoundSlot::b), "P-P NEEDS LOOP") == 0);
    CHECK(direction_refusal(nb, SoundSlot::a) == nullptr);
    CHECK(direction_refusal(nb) == nullptr); // A's
    Pool q(nb);
    REQUIRE(q.on(60) == KeySource::root);
    q.render(2048);
    CHECK(q.layer(SoundSlot::b)->rate > 0.0);
}

TEST_CASE("direction per sound: slices play their own sound's direction", "[direction][ab][slices]")
{
    // A in SLICES REV, B in KEYS FWD: C3 plays A's first slice backwards, B forwards.
    SamplerZone z = ab_zone(PlayDirection::reverse, PlayDirection::forward);
    z.slices.play = PlayMode::slices;
    const std::int64_t markers[] = {0, 2400};
    z.slices.set_markers(markers);
    Pool p(z);
    REQUIRE(p.on(60) == KeySource::root);
    p.render(256);
    const auto a = p.layer(SoundSlot::a);
    const auto b = p.layer(SoundSlot::b);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->slice);
    CHECK(a->rate < 0.0);
    CHECK(a->position < 2400.0); // from its slice's end back
    CHECK(a->position > 2000.0);
    CHECK_FALSE(b->slice);
    CHECK(b->rate > 0.0);

    // And the other way round: B's slice forward under a REV A.
    SamplerZone y = ab_zone(PlayDirection::reverse, PlayDirection::forward);
    y.b.slices.play = PlayMode::slices;
    y.b.slices.set_markers(markers);
    Pool q(y);
    REQUIRE(q.on(60) == KeySource::root);
    q.render(256);
    CHECK(q.layer(SoundSlot::a)->rate < 0.0);
    CHECK(q.layer(SoundSlot::b)->slice);
    CHECK(q.layer(SoundSlot::b)->rate > 0.0);
    CHECK(q.layer(SoundSlot::b)->position < 400.0);
}

TEST_CASE("direction per sound: SPEECH reads each sound's own FWD or REV", "[direction][ab][speech]")
{
    const auto tones = pun::test::tone_speech(3);
    const auto make = [&tones](PlayDirection a, PlayDirection b) {
        SamplerZone z;
        SpeechSettings s = pun::test::speech_settings("x", SpeechWords::phrase);
        s.mode = SpeechMode::tune;
        z.speech = SpeechSound::make(s, {{"x", tones}});
        z.b.speech = SpeechSound::make(s, {{"x", tones}});
        z.speech_controls.correct_ms = SpeechControls::max_correct_ms;
        z.b.speech_controls.correct_ms = SpeechControls::max_correct_ms;
        z.amp = pun::test::instant_envelope();
        z.direction = a;
        z.b_direction = b;
        return z;
    };
    for (const bool a_rev : {false, true}) {
        CAPTURE(a_rev);
        Pool p(make(a_rev ? PlayDirection::reverse : PlayDirection::forward,
                    a_rev ? PlayDirection::forward : PlayDirection::reverse));
        REQUIRE(p.on(60, SpeechNote{0, 0}) == KeySource::speech);
        const auto a = p.layer(SoundSlot::a);
        const auto b = p.layer(SoundSlot::b);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(a->source == KeySource::speech);
        CHECK(b->source == KeySource::speech);
        CHECK(a->speech_reversed == a_rev);
        CHECK(b->speech_reversed == !a_rev);
        p.render(1024);
    }
    // P-P on SPEECH reads FWD, per sound too.
    Pool pp(make(PlayDirection::ping_pong, PlayDirection::reverse));
    REQUIRE(pp.on(60, SpeechNote{0, 0}) == KeySource::speech);
    CHECK_FALSE(pp.layer(SoundSlot::a)->speech_reversed);
    CHECK(pp.layer(SoundSlot::b)->speech_reversed);
    // The modulation on DIRECTION moves each sound's own: +0.5 takes FWD to
    // REV and keeps REV.
    Pool m(make(PlayDirection::forward, PlayDirection::reverse));
    ZoneModFrame frame;
    frame.speech_direction = 0.5f;
    m.pool.set_modulation(0, &frame, 1, 0, 32, false);
    REQUIRE(m.on(60, SpeechNote{0, 0}) == KeySource::speech);
    CHECK(m.layer(SoundSlot::a)->speech_reversed);
    CHECK(m.layer(SoundSlot::b)->speech_reversed);
}

TEST_CASE("direction per sound: a keymap keeps its own direction", "[direction][ab][keymap]")
{
    KeymapZone kz;
    kz.sample = ramp();
    kz.key_lo = 0;
    kz.key_hi = 127;
    kz.root_key = 60;
    // A a REV keymap, B a FWD sample.
    SamplerZone z = ab_zone(PlayDirection::reverse, PlayDirection::forward);
    z.sample = nullptr;
    z.keymap = Keymap::make({kz});
    // A keymap's loops are its zones': P-P is never refused on it.
    SamplerZone pp = z;
    pp.direction = PlayDirection::ping_pong;
    CHECK(direction_refusal(pp, SoundSlot::a) == nullptr);
    Pool p(z);
    REQUIRE(p.on(60) == KeySource::root);
    p.render(256);
    REQUIRE(p.layer(SoundSlot::a).has_value());
    REQUIRE(p.layer(SoundSlot::b).has_value());
    CHECK(p.layer(SoundSlot::a)->keymap_zone == 0);
    CHECK(p.layer(SoundSlot::a)->rate < 0.0);
    CHECK(p.layer(SoundSlot::b)->rate > 0.0);
    // B the keymap, FWD, under a REV sample A.
    SamplerZone y = ab_zone(PlayDirection::reverse, PlayDirection::forward);
    y.b.sample = nullptr;
    y.b.keymap = Keymap::make({kz});
    Pool q(y);
    REQUIRE(q.on(60) == KeySource::root);
    q.render(256);
    CHECK(q.layer(SoundSlot::a)->rate < 0.0);
    CHECK(q.layer(SoundSlot::b)->keymap_zone == 0);
    CHECK(q.layer(SoundSlot::b)->rate > 0.0);
}

TEST_CASE("direction per sound: the set's track keeps both, a new sound keeps its slot's", "[direction][ab][sets]")
{
    SamplerZone z = ab_zone(PlayDirection::reverse, PlayDirection::ping_pong);
    const SetTrack t = set_track_of(z);
    CHECK(t.direction == PlayDirection::reverse);
    CHECK(t.b_direction == PlayDirection::ping_pong);
    const SamplerZone back = zone_of(t);
    CHECK(back.direction == PlayDirection::reverse);
    CHECK(back.b_direction == PlayDirection::ping_pong);
    // A sound put into a slot plays in that slot's direction.
    SamplerZone replaced = z;
    set_sound(replaced, SoundSlot::b, SamplerSound{});
    CHECK(direction_of(replaced, SoundSlot::b) == PlayDirection::ping_pong);
    set_sound(replaced, SoundSlot::a, SamplerSound{});
    CHECK(direction_of(replaced, SoundSlot::a) == PlayDirection::reverse);
}

TEST_CASE("direction per sound: A and B in other directions, turning and looping, don't allocate or lock",
          "[direction][ab][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 2);
        config.voices = 4;
        config.steal_fade_slots = 2;
        config.live_shifters = 2;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        const auto snapshot = [](PlayDirection a, PlayDirection b) {
            auto s = std::make_unique<ProjectSnapshot>();
            s->zone = ab_zone(a, b);
            s->zone.loop = ZoneLoop{true, 1000, 3000};
            s->zone.b.loop = ZoneLoop{true, 500, 2500};
            s->zone.b_offset_semitones = 7;
            return s;
        };
        engine.publish(snapshot(PlayDirection::forward, PlayDirection::reverse));
        (void)pun::test::fill_pitch_cache(engine);
        (void)engine.pitch_cache(SoundSlot::b).render_all();
        const auto options = [&engine] {
            pun::test::OfflineRenderOptions o;
            const std::int64_t t0 = engine.sample_time();
            for (int i = 0; i < 24; ++i) {
                const auto note = static_cast<std::uint8_t>(55 + (i * 5) % 13);
                o.script.push_back({t0 + i * 200, Command::make_note_on(note, 0.7f)});
                o.script.push_back({t0 + i * 200 + 1500, Command::make_note_off(note)});
            }
            o.blocks = pun::test::BlockSizes::random(1, 128, 23);
            return o;
        };
        (void)pun::test::render_offline(engine, 6000, options());
        engine.publish(snapshot(PlayDirection::ping_pong, PlayDirection::forward));
        (void)pun::test::render_offline(engine, 6000, options());
        engine.publish(snapshot(PlayDirection::reverse, PlayDirection::ping_pong));
        (void)pun::test::render_offline(engine, 6000, options());
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
