// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// TRACK FX (issue #42, ADR 0060, 0245): a chain of up to 8 effect slots per track
// on the track's bus, before Level / Pan / MUTE. ON / OFF and Mix per slot,
// a chain BYPASS that keeps the effects running, and add, remove, replace,
// duplicate and move while playing, click-free. Tested with the
// pass-through test effect (gain, offset, tail).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::MeterEvent;
using pun::engine::FxChain;
using pun::engine::FxUnit;
using pun::engine::PassThroughEffect;
using pun::engine::ProjectSnapshot;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t fade = 960; // 20 ms at 48 kHz (EngineConfig::fx_fade_ms)
constexpr EffectType test_fx = EffectType::pass_through;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A root note (60) of this outputs exactly `value` on both sides from its first frame.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60, pun::test::instant_envelope());
}

void render(Engine& engine, Stereo& out, std::size_t blocks)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.left.size();
        out.left.resize(at + block);
        out.right.resize(at + block);
        float* outputs[] = {out.left.data() + at, out.right.data() + at};
        engine.render(outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

Stereo render(Engine& engine, std::size_t blocks)
{
    Stereo out;
    render(engine, out, blocks);
    return out;
}

// An engine playing a DC of `value` on track 0.
std::unique_ptr<Engine> dc_engine(float value = 0.5f)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine->prepare(rate, block);
    engine->publish(0, dc_instrument(value));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    return engine;
}

const PassThroughEffect& instance(const std::shared_ptr<FxUnit>& u, int i)
{
    return static_cast<const PassThroughEffect&>(*u->instance[i]);
}

// Every step between neighbouring frames is at most `max_step`: no click.
void check_smooth(const std::vector<float>& s, float max_step)
{
    for (std::size_t i = 1; i < s.size(); ++i) {
        CAPTURE(i);
        REQUIRE(std::fabs(s[i] - s[i - 1]) <= max_step);
    }
}

} // namespace

TEST_CASE("track fx: the pass-through effect leaves the signal exactly as it is", "[fx]")
{
    PassThroughEffect e;
    e.prepare(rate, block);
    e.set_params(pun::engine::default_effect_params(test_fx));
    std::vector<float> l = {0.1f, -0.7f, 0.3f};
    std::vector<float> r = {0.2f, 0.9f, -1e-30f};
    const auto l0 = l;
    const auto r0 = r;
    e.process(l.data(), r.data(), 3);
    CHECK(l == l0);
    CHECK(r == r0);
    CHECK(e.tail_frames() == 0);
    CHECK(e.frames_processed() == 3);

    pun::engine::EffectParams p = pun::engine::default_effect_params(test_fx);
    p.values[PassThroughEffect::gain] = 0.5f;
    p.values[PassThroughEffect::offset] = 0.25f;
    p.values[PassThroughEffect::tail_ms] = 10.0f;
    e.set_params(p);
    e.process(l.data(), r.data(), 3);
    CHECK(l[0] == 0.1f * 0.5f + 0.25f);
    CHECK(e.tail_frames() == 480);
    PassThroughEffect other;
    other.prepare(rate, block);
    other.copy_state_from(e);
    CHECK(other.frames_processed() == 6);
    other.reset();
    CHECK(other.frames_processed() == 0);
    CHECK(pun::engine::make_effect(EffectType::none) == nullptr);
}

TEST_CASE("track fx: slots fill, empty, duplicate and move on the control side", "[fx]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    CHECK_FALSE(engine.set_track_fx(16, 0, test_fx));
    CHECK_FALSE(engine.set_track_fx(0, pun::engine::fx_slot_count, test_fx)); // 8 slots (ADR 0245)
    CHECK_FALSE(engine.set_track_fx(0, 0, static_cast<EffectType>(99)));
    CHECK_FALSE(engine.remove_track_fx(0, 0)); // empty
    CHECK_FALSE(engine.set_track_fx_on(0, 0, false));
    CHECK_FALSE(engine.duplicate_track_fx(0, 0));
    CHECK_FALSE(engine.move_track_fx(0, 0, 1));

    REQUIRE(engine.set_track_fx(0, 0, test_fx));
    REQUIRE(engine.set_track_fx(0, 2, test_fx));
    FxChain& chain = *engine.track_fx_chain(0);
    const auto a = chain.unit(0);
    const auto b = chain.unit(2);
    REQUIRE(engine.set_track_fx_mix(0, 0, 0.25f));
    REQUIRE(engine.set_track_fx_on(0, 0, false));
    REQUIRE(engine.set_track_fx_param(0, 0, PassThroughEffect::gain, 0.5f));
    CHECK_FALSE(engine.set_track_fx_mix(0, 0, std::nanf("")));
    CHECK_FALSE(engine.set_track_fx_param(0, 0, pun::engine::effect_param_count, 1.0f));
    REQUIRE(engine.set_track_fx_mix(0, 2, 7.0f)); // clamped
    auto s = engine.track_fx(0);
    CHECK(s.slots[0].type == test_fx);
    CHECK_FALSE(s.slots[0].on);
    CHECK(s.slots[0].mix == 0.25f);
    CHECK(s.slots[1].type == EffectType::none);
    CHECK(s.slots[2].mix == 1.0f);
    CHECK_FALSE(s.bypass);

    SECTION("duplicate: right after, the effects after it move right")
    {
        REQUIRE(engine.duplicate_track_fx(0, 0)); // [a, a', b, _]: the empty slot 1 takes it
        CHECK(chain.unit(2) == b);
        const auto copy = chain.unit(1);
        REQUIRE(copy != nullptr);
        CHECK(copy != a);
        CHECK_FALSE(copy->on.load());
        CHECK(copy->mix.load() == 0.25f);
        CHECK(copy->params[PassThroughEffect::gain].load() == 0.5f);
        REQUIRE(engine.duplicate_track_fx(0, 0)); // [a, a'', a', b, _, _, _, _]
        CHECK(chain.unit(2) == copy);
        CHECK(chain.unit(3) == b);
        for (std::size_t n = 4; n < pun::engine::fx_slot_count; ++n) { // up to slot 8 (ADR 0245)
            REQUIRE(engine.duplicate_track_fx(0, 0));
            CHECK(chain.unit(n) == b);
        }
        CHECK_FALSE(engine.duplicate_track_fx(0, 0)); // full
        CHECK_FALSE(engine.duplicate_track_fx(0, 7)); // nothing after it
    }
    SECTION("move swaps with the neighbour, empty or not")
    {
        CHECK_FALSE(engine.move_track_fx(0, 0, -1));
        CHECK_FALSE(engine.move_track_fx(0, 0, 2));
        CHECK_FALSE(engine.move_track_fx(0, 1, 1)); // empty
        REQUIRE(engine.move_track_fx(0, 2, 1));     // [a, _, _, b, ...]
        CHECK(chain.unit(3) == b);
        CHECK(chain.unit(2) == nullptr);
        for (std::size_t n = 3; n + 1 < pun::engine::fx_slot_count; ++n) { // on through slots 5-8 (ADR 0245)
            REQUIRE(engine.move_track_fx(0, n, 1));
            CHECK(chain.unit(n + 1) == b);
        }
        CHECK_FALSE(engine.move_track_fx(0, 7, 1)); // the last slot
        REQUIRE(engine.move_track_fx(0, 7, -1));
        CHECK(chain.unit(6) == b);
        REQUIRE(engine.move_track_fx(0, 0, 1)); // [_, a, _, _, _, _, b, _]
        CHECK(chain.unit(1) == a);
    }
    SECTION("replace and remove")
    {
        REQUIRE(engine.set_track_fx(0, 0, test_fx));
        CHECK(chain.unit(0) != a);
        CHECK(chain.unit(0)->on.load()); // a new effect: defaults
        REQUIRE(engine.set_track_fx(0, 0, EffectType::none));
        CHECK(engine.track_fx(0).slots[0].type == EffectType::none);
        REQUIRE(engine.remove_track_fx(0, 2));
        CHECK(engine.track_fx(0).slots[2].type == EffectType::none);
    }
    REQUIRE(engine.set_track_fx_bypass(0, true));
    CHECK(engine.track_fx(0).bypass);
    CHECK_FALSE(engine.set_track_fx_bypass(16, true));
}

TEST_CASE("track fx: an empty chain, OFF, BYPASS and default effects are bit-exact", "[fx][engine]")
{
    // A sine with an ADSR on two tracks, notes inside blocks.
    const auto scene = [](auto setup) {
        Engine engine(manual_config());
        engine.prepare(rate, block);
        pun::engine::AmpEnvelopeSettings amp;
        amp.attack_seconds = 0.004;
        amp.decay_seconds = 0.03;
        amp.sustain_level = 0.7f;
        amp.release_seconds = 0.02;
        engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 1.0, 0.4), 60, amp));
        engine.publish(1, pun::test::sampler_snapshot(pun::test::sine_sample(330.0, rate, 1.0, 0.3), 60, amp));
        setup(engine);
        Stereo out;
        render(engine, out, 2); // silent: the chains settle
        Command on0 = Command::make_note_on(60, 0.9f, 0, 0);
        on0.sample_offset = 37;
        Command on1 = Command::make_note_on(60, 0.7f, 0, 1);
        on1.sample_offset = 90;
        REQUIRE(engine.push_command(on0));
        REQUIRE(engine.push_command(on1));
        render(engine, out, 40);
        Command off = Command::make_note_off(60, 0, 0);
        off.sample_offset = 11;
        REQUIRE(engine.push_command(off));
        render(engine, out, 20);
        return out;
    };
    const Stereo reference = scene([](Engine&) {});

    SECTION("four default effects on each track")
    {
        const Stereo out = scene([](Engine& e) {
            for (std::size_t t = 0; t < 2; ++t) {
                for (std::size_t s = 0; s < 4; ++s) {
                    REQUIRE(e.set_track_fx(t, s, test_fx));
                }
            }
        });
        CHECK(out.left == reference.left);
        CHECK(out.right == reference.right);
    }
    SECTION("effects that change the sound, OFF")
    {
        const Stereo out = scene([](Engine& e) {
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(e.set_track_fx(0, s, test_fx));
                REQUIRE(e.set_track_fx_param(0, s, PassThroughEffect::gain, 0.3f));
                REQUIRE(e.set_track_fx_param(0, s, PassThroughEffect::offset, 0.01f));
                REQUIRE(e.set_track_fx_on(0, s, false));
            }
        });
        CHECK(out.left == reference.left);
        CHECK(out.right == reference.right);
    }
    SECTION("effects that change the sound, BYPASS (they keep running)")
    {
        std::shared_ptr<FxUnit> unit;
        const Stereo out = scene([&](Engine& e) {
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(e.set_track_fx(1, s, test_fx));
                REQUIRE(e.set_track_fx_param(1, s, PassThroughEffect::gain, 0.3f));
                REQUIRE(e.set_track_fx_mix(1, s, 0.6f));
            }
            REQUIRE(e.set_track_fx_bypass(1, true));
            unit = e.track_fx_chain(1)->unit(3);
        });
        CHECK(out.left == reference.left);
        CHECK(out.right == reference.right);
        CHECK(instance(unit, unit->live).frames_processed() > 40 * block); // running, silently
    }
}

TEST_CASE("track fx: Mix blends dry and wet linearly", "[fx][engine]")
{
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::gain, 0.0f)); // wet: silence
    REQUIRE(engine->set_track_fx_mix(0, 0, 0.25f));
    Stereo out = render(*engine, 10);
    CHECK(out.left.back() == 0.5f * 0.75f);
    CHECK(out.right.back() == 0.5f * 0.75f);

    REQUIRE(engine->set_track_fx_mix(0, 0, 0.0f)); // ON at Mix 0: the input exactly
    out = render(*engine, 10);
    check_smooth(out.left, 0.125f / fade * 1.01f);
    CHECK(out.left.back() == 0.5f);

    // Two in series: 0.5 -> (Mix 0.5, gain 0) 0.25 -> (Mix 1, gain 2) 0.5.
    REQUIRE(engine->set_track_fx_mix(0, 0, 0.5f));
    REQUIRE(engine->set_track_fx(0, 1, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 1, PassThroughEffect::gain, 2.0f));
    out = render(*engine, 10);
    CHECK(out.left.back() == 0.5f);
    REQUIRE(engine->set_track_fx_param(0, 1, PassThroughEffect::gain, 3.0f));
    out = render(*engine, 1);
    CHECK(out.left.back() == 0.75f); // parameters are read at block start
}

TEST_CASE("track fx: adding and removing while sounding fade over 20 ms", "[fx][engine]")
{
    auto engine = dc_engine(0.5f);
    render(*engine, 2);
    const float max_step = 0.5f / fade * 1.001f;

    // Add an effect that silences: the track fades out.
    REQUIRE(engine->set_track_fx(0, 1, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 1, PassThroughEffect::gain, 0.0f));
    Stereo out = render(*engine, 10);
    CHECK(out.left.front() > 0.49f); // a fade, not a cut
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        CHECK(out.left[i] <= out.left[i - 1]);
    }
    check_smooth(out.left, max_step);
    CHECK(out.left[fade - 1] == 0.0f);
    CHECK(out.right.back() == 0.0f);

    // Remove it: it keeps running, fading out, then leaves.
    const std::weak_ptr<FxUnit> removed = engine->track_fx_chain(0)->unit(1);
    REQUIRE(engine->remove_track_fx(0, 1));
    out = render(*engine, 10);
    CHECK(out.left.front() < 0.01f);
    check_smooth(out.left, max_step);
    CHECK(out.left[fade - 1] == 0.5f);
    CHECK(out.left.back() == 0.5f);
    CHECK(engine->track_fx_chain(0)->run_count() == 0);
    // Freed off the audio thread, once the audio thread let it go.
    for (int i = 0; i < 200 && !removed.expired(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(removed.expired());

    SECTION("replace: the old effect fades out as the new one fades in")
    {
        REQUIRE(engine->set_track_fx(0, 2, test_fx));
        REQUIRE(engine->set_track_fx_param(0, 2, PassThroughEffect::gain, 0.0f));
        render(*engine, 10);
        REQUIRE(engine->set_track_fx(0, 2, test_fx)); // defaults: gain 1
        REQUIRE(engine->set_track_fx_param(0, 2, PassThroughEffect::gain, 0.5f));
        out = render(*engine, 10);
        check_smooth(out.left, max_step);
        CHECK(out.left.back() == 0.25f);
        CHECK(engine->track_fx_chain(0)->run_count() == 1);
    }
}

TEST_CASE("track fx: a move crossfades from the old order to the new", "[fx][engine]")
{
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx)); // A: x 0.5
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::gain, 0.5f));
    REQUIRE(engine->set_track_fx(0, 1, test_fx)); // B: + 0.1
    REQUIRE(engine->set_track_fx_param(0, 1, PassThroughEffect::offset, 0.1f));
    Stereo out = render(*engine, 12);
    const float ab = 0.5f * 0.5f + 0.1f;
    const float ba = (0.5f + 0.1f) * 0.5f;
    CHECK(out.left.back() == ab);

    FxChain& chain = *engine->track_fx_chain(0);
    const auto a = chain.unit(0);
    const int live_before = a->live;

    REQUIRE(engine->move_track_fx(0, 0, 1)); // [B, A]
    out = render(*engine, 1);
    CHECK(chain.crossfading());
    // The second instance took the first's state and runs alongside it.
    CHECK(instance(a, 1 - live_before).frames_processed() == instance(a, live_before).frames_processed());
    render(*engine, out, 11);
    CHECK_FALSE(chain.crossfading());
    check_smooth(out.left, (ab - ba) / fade * 1.01f);
    CHECK(out.left.front() > ba);
    CHECK(out.left[fade - 1] == ba);
    CHECK(out.left.back() == ba);
    CHECK(a->live == 1 - live_before); // the second instance is now the one in use
    const auto old_frames = instance(a, live_before).frames_processed();
    render(*engine, 2);
    CHECK(instance(a, live_before).frames_processed() == old_frames); // the first one rests
    CHECK(instance(a, a->live).frames_processed() > old_frames);

    // Into an empty slot: the order stays, no crossfade.
    REQUIRE(engine->move_track_fx(0, 1, 1)); // [B, _, A]
    out = render(*engine, 1);
    CHECK_FALSE(chain.crossfading());
    CHECK(out.left.back() == ba);
}

TEST_CASE("track fx: OFF and BYPASS fade, BYPASS keeps the effects running", "[fx][engine]")
{
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::gain, 0.0f));
    render(*engine, 10);
    const auto u = engine->track_fx_chain(0)->unit(0);
    const float max_step = 0.5f / fade * 1.001f;

    SECTION("BYPASS")
    {
        REQUIRE(engine->set_track_fx_bypass(0, true));
        Stereo out = render(*engine, 10);
        check_smooth(out.left, max_step);
        CHECK(out.left.front() < 0.01f);
        CHECK(out.left[fade - 1] == 0.5f);
        const auto frames = instance(u, u->live).frames_processed();
        render(*engine, 4);
        CHECK(instance(u, u->live).frames_processed() == frames + 4 * block);
        REQUIRE(engine->set_track_fx_bypass(0, false));
        out = render(*engine, 10);
        check_smooth(out.left, max_step);
        CHECK(out.left.back() == 0.0f);
    }
    SECTION("OFF stops it, ON starts it from a reset")
    {
        REQUIRE(engine->set_track_fx_on(0, 0, false));
        Stereo out = render(*engine, 10);
        check_smooth(out.left, max_step);
        CHECK(out.left[fade - 1] == 0.5f);
        const auto frames = instance(u, u->live).frames_processed();
        render(*engine, 4);
        CHECK(instance(u, u->live).frames_processed() == frames); // not processed
        REQUIRE(engine->set_track_fx_on(0, 0, true));
        out = render(*engine, 10);
        check_smooth(out.left, max_step);
        CHECK(out.left.back() == 0.0f);
        CHECK(instance(u, u->live).frames_processed() == 10 * block); // reset when turned on
    }
}

TEST_CASE("track fx: a chain runs for its tail on a silent bus, then rests", "[fx][engine]")
{
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::offset, 0.1f)); // "sounds" while it runs
    float tail_ms = 0.0f;
    std::size_t expected_low = 0;
    std::size_t expected_high = 0;
    SECTION("no tail")
    {
        expected_high = 0;
    }
    SECTION("a 10 ms tail")
    {
        tail_ms = 10.0f; // 480 frames: the chain runs on for 4 silent blocks
        expected_low = 480;
        expected_high = 4 * block;
    }
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::tail_ms, tail_ms));
    Stereo out = render(*engine, 4);
    CHECK(out.left.back() == 0.5f + 0.1f);
    REQUIRE(engine->push_command(Command::make_note_off(60, 0, 0)));
    out = render(*engine, 10); // the note ends at the first frame (no release)
    std::size_t tail = 0;
    for (const float v : out.left) {
        tail += v == 0.1f ? 1u : 0u;
    }
    CHECK(tail >= expected_low);
    CHECK(tail <= expected_high);
    CHECK(out.left.back() == 0.0f);
}

namespace {

// Renders `blocks` blocks; returns the meter events of track `track`'s FX
// slot `slot` (issue #62).
std::vector<MeterEvent> slot_meters(Engine& engine, std::size_t blocks, std::uint32_t track, std::uint8_t slot,
                                    std::vector<MeterEvent>* channel = nullptr)
{
    std::vector<MeterEvent> m;
    std::vector<float> l(block);
    std::vector<float> r(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[] = {l.data(), r.data()};
        engine.render(outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
            if (e.type != EventType::meter || e.payload.meter.channel != track) {
                continue;
            }
            if (e.payload.meter.slot == slot) {
                m.push_back(e.payload.meter);
            } else if (channel != nullptr && !e.payload.meter.is_fx_slot()) {
                channel->push_back(e.payload.meter);
            }
        }
    }
    return m;
}

} // namespace

TEST_CASE("track fx: each slot meters its own output after Mix, at the meter rate", "[fx][engine][meters]")
{
    // 0.5 -> slot 0 (gain 2) 1.0 -> slot 1 (gain 0.25) 0.25 -> slot 2 empty
    // -> slot 3 (gain 0, Mix 0.5) 0.125.
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 0, PassThroughEffect::gain, 2.0f));
    REQUIRE(engine->set_track_fx(0, 1, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 1, PassThroughEffect::gain, 0.25f));
    REQUIRE(engine->set_track_fx(0, 3, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 3, PassThroughEffect::gain, 0.0f));
    REQUIRE(engine->set_track_fx_mix(0, 3, 0.5f));
    std::vector<MeterEvent> out;
    const auto s0 = slot_meters(*engine, 375, 0, 0, &out); // 1 s
    REQUIRE(s0.size() >= 29); // 30 Hz
    CHECK(s0.size() <= 31);
    CHECK(out.size() == s0.size());
    CHECK(s0.back().left == 1.0f); // the jump shows at its slot (above 0 dB is above 1.0)
    CHECK(s0.back().right == 1.0f);
    CHECK(s0.back().channel == 0u);
    CHECK_FALSE(s0.back().is_main());
    CHECK(out.back().left == 0.125f); // the channel's own output: after the whole chain

    const auto s1 = slot_meters(*engine, 30, 0, 1);
    REQUIRE_FALSE(s1.empty());
    CHECK(s1.back().left == 0.25f);
    CHECK(slot_meters(*engine, 30, 0, 2).empty()); // an empty slot posts nothing
    const auto s3 = slot_meters(*engine, 30, 0, 3);
    REQUIRE_FALSE(s3.empty());
    CHECK(s3.back().right == 0.125f);
    CHECK(slot_meters(*engine, 30, 1, 0).empty()); // a track without effects: no slot meters

    // Event encoding: the slot rides in the meter event; a channel's own is channel_output.
    const Event e = Event::make_meter(3, 0.5f, 0.25f, 7, 2);
    CHECK(e.payload.meter.slot == 2);
    CHECK(e.payload.meter.is_fx_slot());
    CHECK_FALSE(Event::make_meter(3, 0.5f, 0.25f).payload.meter.is_fx_slot());
    STATIC_REQUIRE(sizeof(Event) == 32);
}

TEST_CASE("track fx: a slot falling silent, OFF, emptied or BYPASSed posts one 0 / 0, then nothing",
          "[fx][engine][meters]")
{
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 0, test_fx));
    REQUIRE(engine->set_track_fx(0, 1, test_fx));
    REQUIRE_FALSE(slot_meters(*engine, 40, 0, 0).empty());
    const auto silent_once = [](const std::vector<MeterEvent>& m) {
        // The change falls in a window of its own, or at the end of the
        // window before, which then still had sound (or a fade).
        REQUIRE_FALSE(m.empty());
        CHECK(m.back().left == 0.0f);
        CHECK(m.back().right == 0.0f);
        for (std::size_t i = 0; i + 1 < m.size(); ++i) {
            CHECK(m[i].left > 0.0f);
        }
    };

    SECTION("the input falls silent")
    {
        REQUIRE(engine->push_command(Command::make_note_off(60, 0, 0)));
        const auto m = slot_meters(*engine, 100, 0, 0);
        CHECK(m.size() <= 2);
        silent_once(m);
        CHECK(slot_meters(*engine, 100, 0, 0).empty());
    }
    SECTION("OFF")
    {
        REQUIRE(engine->set_track_fx_on(0, 1, false));
        silent_once(slot_meters(*engine, 100, 0, 1)); // after its 20 ms fade
        CHECK(slot_meters(*engine, 100, 0, 1).empty());
        CHECK_FALSE(slot_meters(*engine, 40, 0, 0).empty()); // the other slot still meters
    }
    SECTION("emptied")
    {
        REQUIRE(engine->remove_track_fx(0, 1));
        const auto m = slot_meters(*engine, 100, 0, 1);
        CHECK(m.size() <= 2);
        silent_once(m);
        CHECK(slot_meters(*engine, 100, 0, 1).empty());
    }
    SECTION("BYPASS")
    {
        REQUIRE(engine->set_track_fx_bypass(0, true));
        silent_once(slot_meters(*engine, 100, 0, 0));
        CHECK(slot_meters(*engine, 100, 0, 0).empty());
        CHECK(slot_meters(*engine, 100, 0, 1).empty());
    }
}

TEST_CASE("track fx: slots 5-8 run, meter and fade like the first four", "[fx][engine][meters]")
{
    // ADR 0245 (issue #216): 0.5 -> slot 5 (gain 2) 1.0 -> slot 8 (gain
    // 0.25, Mix 0.5) 0.625; slots 1-4 and 6-7 empty.
    auto engine = dc_engine(0.5f);
    REQUIRE(engine->set_track_fx(0, 4, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 4, PassThroughEffect::gain, 2.0f));
    REQUIRE(engine->set_track_fx(0, 7, test_fx));
    REQUIRE(engine->set_track_fx_param(0, 7, PassThroughEffect::gain, 0.25f));
    REQUIRE(engine->set_track_fx_mix(0, 7, 0.5f));
    std::vector<MeterEvent> out;
    const auto s4 = slot_meters(*engine, 60, 0, 4, &out);
    REQUIRE_FALSE(s4.empty());
    CHECK(s4.back().left == 1.0f);
    CHECK(out.back().left == 0.625f); // the channel: after the whole chain
    const auto s7 = slot_meters(*engine, 30, 0, 7);
    REQUIRE_FALSE(s7.empty());
    CHECK(s7.back().right == 0.625f);
    CHECK(slot_meters(*engine, 30, 0, 5).empty()); // empty slots post nothing
    CHECK(slot_meters(*engine, 30, 0, 0).empty());

    const auto s = engine->track_fx(0);
    CHECK(s.slots[4].type == test_fx);
    CHECK(s.slots[7].mix == 0.5f);
    CHECK(s.slots[7].params.values[PassThroughEffect::gain] == 0.25f);

    SECTION("removing slot 8 fades it out, click-free")
    {
        REQUIRE(engine->remove_track_fx(0, 7));
        const Stereo o = render(*engine, 20);
        check_smooth(o.left, 0.5f / static_cast<float>(fade) * 1.01f);
        CHECK(o.left.back() == 1.0f);
        CHECK(engine->track_fx(0).slots[7].type == EffectType::none);
    }
    SECTION("moving slot 5 past slot 8's effect crossfades the orders")
    {
        REQUIRE(engine->move_track_fx(0, 4, 1));
        REQUIRE(engine->move_track_fx(0, 5, 1));
        REQUIRE(engine->move_track_fx(0, 6, 1)); // [_, _, _, _, _, _, b, a]: b first now
        const Stereo o = render(*engine, 20);
        // 0.5 -> b (0.25, Mix 0.5) 0.3125 -> a (2) 0.625: the same, in the new order.
        CHECK(o.left.back() == 0.625f);
        CHECK(engine->track_fx(0).slots[6].mix == 0.5f);
        CHECK(engine->track_fx(0).slots[7].params.values[PassThroughEffect::gain] == 2.0f);
    }
    SECTION("duplicating slot 5 fills slot 6")
    {
        REQUIRE(engine->duplicate_track_fx(0, 4));
        const Stereo o = render(*engine, 20);
        // 0.5 -> 1.0 -> 2.0 -> 1.25
        CHECK(o.left.back() == 1.25f);
        CHECK(engine->track_fx(0).slots[5].params.values[PassThroughEffect::gain] == 2.0f);
    }
}

TEST_CASE("track fx: 16 tracks x 8 effects changing while playing don't allocate or lock on the audio thread",
          "[fx][engine][realtime][rt-guard]")
{
    // All 8 slots of every track full (ADR 0245, issue #216).
    constexpr std::size_t n_slots = pun::engine::fx_slot_count;
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, dc_instrument(0.01f * static_cast<float>(t + 1)));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < n_slots; ++s) {
                REQUIRE(engine.set_track_fx(t, s, test_fx));
            }
        }
        Stereo out;
        render(engine, out, 3);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            REQUIRE(engine.track_fx_chain(t)->run_count() == n_slots); // all 8 running
        }
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % n_slots;
                switch (k % 7) {
                case 0: (void)engine.move_track_fx(t, slot, slot == n_slots - 1 ? -1 : 1); break;
                case 1: (void)engine.remove_track_fx(t, slot); break;
                case 2: (void)engine.set_track_fx(t, slot, test_fx); break;
                case 3: (void)engine.duplicate_track_fx(t, slot); break;
                case 4: (void)engine.set_track_fx_on(t, slot, (round & 1) != 0); break;
                case 5: (void)engine.set_track_fx_mix(t, slot, static_cast<float>(k % 10) / 9.0f); break;
                default: (void)engine.set_track_fx_bypass(t, (round & 2) != 0); break;
                }
                (void)engine.set_track_fx_param(t, (slot + 1) % n_slots, PassThroughEffect::gain,
                                                0.5f + static_cast<float>(k % 3) * 0.25f);
            }
            render(engine, out, 3);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0); // the per-slot meters (issue #62) fit the queue
        for (const float v : out.left) {
            REQUIRE(std::isfinite(v));
        }
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
