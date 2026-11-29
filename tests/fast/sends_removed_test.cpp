// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Issue #221 (ADR 0245): the sends A / B and the two return buses are gone
// from the engine; DELAY and REVERB are TRACK FX. Checked at compile time
// (the calls, the set state's fields, the meter channels, the modulation
// targets and the export's return stems don't exist), and in a render: a
// DELAY and a REVERB in a chain ring on the track's own bus into MAIN, MUTE
// takes them with the dry, and nothing reaches MAIN but the tracks.

#include "support/test_samples.hpp"

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using pun::engine::Engine;

template <typename E>
concept has_track_send = requires(E e) { e.set_track_send(std::size_t{0}, std::size_t{0}, 0.0f); };
template <typename E>
concept has_track_sends = requires(const E e) { e.track_sends(std::size_t{0}); };
template <typename E>
concept has_return_level = requires(E e) { e.set_return_level(std::size_t{0}, 0.0f); };
template <typename E>
concept has_return_delay = requires(E e) { e.set_return_delay_on(true); };
template <typename E>
concept has_return_reverb = requires(E e) { e.set_return_reverb_on(true); };
template <typename C>
concept has_sends = requires(C c) { c.sends; };
template <typename S>
concept has_returns = requires(S s) { s.returns; };
template <typename M>
concept has_return_meter = requires { M::return_a_channel; };
template <typename B>
concept has_return_stems = requires(B b) { b.returns; };
template <typename R>
concept has_return_peaks = requires(R r) { r.return_peaks; };

static_assert(!has_track_send<Engine>);
static_assert(!has_track_sends<Engine>);
static_assert(!has_return_level<Engine>);
static_assert(!has_return_delay<Engine>);
static_assert(!has_return_reverb<Engine>);
static_assert(!has_sends<pun::engine::SetChannel>);
static_assert(!has_returns<pun::engine::SetState>);
static_assert(!has_return_meter<pun::engine::MeterEvent>);
static_assert(!has_return_stems<pun::engine::ExportBlock>);
static_assert(!has_return_stems<pun::engine::ExportStart>);
static_assert(!has_return_peaks<pun::engine::ExportResult>);
// The modulation registry: the channel's Level and Pan only, no returns domain.
static_assert(pun::engine::channel_param_count == 2);
static_assert(pun::engine::mod_domain_count == 7);
static_assert(static_cast<int>(pun::engine::ModDomain::master) == 5);

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

// Renders `blocks` blocks of MAIN's left side onto `out`.
void render(Engine& engine, std::vector<float>& out, std::size_t blocks)
{
    std::vector<float> right(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.size();
        out.resize(at + block);
        float* outputs[2] = {out.data() + at, right.data()};
        engine.render(nullptr, 0, outputs, 2, block);
        pun::engine::Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

float peak(const std::vector<float>& v, std::size_t from)
{
    float p = 0.0f;
    for (std::size_t i = from; i < v.size(); ++i) {
        p = std::max(p, std::fabs(v[i]));
    }
    return p;
}

} // namespace

TEST_CASE("sends removed: a DELAY and a REVERB in a chain ring on the track's bus; MUTE takes them along",
          "[engine][sends-removed]")
{
    pun::engine::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    Engine engine(config);
    engine.set_master_limit_on(false); // exact levels
    REQUIRE(engine.set_track_fx(0, 0, pun::engine::EffectType::delay));
    REQUIRE(engine.set_track_fx_param(0, 0, pun::engine::DelayEffect::time_mode, 1.0f)); // FREE
    REQUIRE(engine.set_track_fx_param(0, 0, pun::engine::DelayEffect::free_ms, 100.0f));
    REQUIRE(engine.set_track_fx_param(0, 0, pun::engine::DelayEffect::feedback, 0.6f));
    REQUIRE(engine.set_track_fx(0, 1, pun::engine::EffectType::reverb));
    engine.prepare(rate, block);
    auto amp = pun::test::instant_envelope();
    engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 2.0, 0.4), 60, amp));
    REQUIRE(engine.push_command(pun::engine::Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> out;
    render(engine, out, 40);
    REQUIRE(engine.push_command(pun::engine::Command::make_note_off(60, 0, 0)));
    render(engine, out, 4);
    // The note is over; its echoes and its reverb ring on, from the track.
    const std::size_t after = out.size();
    render(engine, out, 60);
    CHECK(peak(out, after) > 0.01f);
    // MUTE: the tails go with the dry (a send would have been cut the same
    // way; now there is nothing else to cut).
    REQUIRE(engine.set_track_mute(0, true));
    render(engine, out, 20); // the channel's fade
    const std::size_t muted = out.size();
    render(engine, out, 40);
    CHECK(peak(out, muted) == 0.0f);
}
