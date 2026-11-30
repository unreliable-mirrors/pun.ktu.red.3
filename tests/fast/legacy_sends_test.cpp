// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// 3.0.1 sets: sends move into slots on load (issue #222, ADR 0245). A send
// above -inf becomes a DELAY (A) or a REVERB (B) with the return's settings,
// in the first empty slots after the track's last effect, A before B; Mix
// k / (1 + k), k = the send's gain x the Return level's x the return's wet;
// PRE moves as POST; a send into an OFF return is dropped (and one into a
// silent return, or with no slot left), and the note says what moved and
// what was dropped. The moved DELAY's and REVERB's wet / dry is k, as the
// old send's was. Opened sets, recovered sets and saved sounds all get it;
// saved again, nothing is left to move. Platform test.

#include "support/stored_sets.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/reverb_network.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/track_channel.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/set_file.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::DelayEffect;
using pun::engine::EffectType;
using pun::engine::SetFxSlot;
using pun::engine::SetState;
using pun::platform::LegacyMigration;
using pun::platform::SetFile;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("legacy-sends");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

double gain(float db) { return static_cast<double>(pun::engine::level_gain(db)); }
float mix_of(double k) { return static_cast<float>(k / (1.0 + k)); }

// The stored 3.0.1 set (tests/data/sets/0245-sends-before.json):
//   T1  A -6 POST, B -10 PRE, no effects   -> DELAY in 1, REVERB in 2
//   T2  A 0 PRE; FILTER, -, TREMOLO        -> DELAY in 4 (2 stays empty)
//   T3  B -3; 4 full slots                 -> REVERB in 5
//   T4  no sends                           -> as it was
// Return A -2 dB, its DELAY ON at Mix 0.5 (1/16T, FREE 300, Fdbk 0.5, HP 120,
// LP 9k, PING, Tail on Stop off); return B +1.5 dB, REVERB ON (0.7, 3 s,
// 20 ms, 0.3, 0.8, no Freeze, Tail on Stop on).
void check_stored_301(const SetState& s, const LegacyMigration& m)
{
    CHECK(m.tracks == 3);
    CHECK(m.moved == 4);
    CHECK(m.dropped() == 0);
    CHECK(pun::platform::legacy_sends_note(m) == "SENDS MOVED INTO SLOTS ON 3 TRACKS");
    REQUIRE(s.channels.size() == 4);

    using D = DelayEffect;
    const auto delay_params = [] {
        auto p = pun::engine::default_effect_params(EffectType::delay).values;
        p[D::time_mode] = 0.0f;
        p[D::rate] = 10.0f; // 1/16 (division 3) x T (feel 1)
        p[D::free_ms] = 300.0f;
        p[D::feedback] = 0.5f;
        p[D::hp_hz] = 120.0f;
        p[D::lp_hz] = 9000.0f;
        p[D::ping_pong] = 1.0f;
        p[D::tail_on_stop] = 0.0f;
        return p;
    }();
    const auto reverb_params = [] {
        auto p = pun::engine::default_effect_params(EffectType::reverb).values;
        p[0] = 0.7f;
        p[1] = 3.0f;
        p[2] = 20.0f;
        p[3] = 0.3f;
        p[4] = 0.8f;
        p[5] = 0.0f;
        p[6] = 1.0f;
        return p;
    }();
    CHECK(std::string(DelayEffect::rate_name(10)) == "1/16T");

    const auto& t1 = s.channels[0].fx.slots;
    CHECK(t1[0].type == EffectType::delay);
    CHECK(t1[0].on);
    CHECK(t1[0].params == delay_params);
    CHECK(t1[0].mix == Catch::Approx(mix_of(gain(-6.0f) * gain(-2.0f) * 0.5)).epsilon(1e-6));
    CHECK(t1[1].type == EffectType::reverb);
    CHECK(t1[1].on);
    CHECK(t1[1].params == reverb_params);
    CHECK(t1[1].mix == Catch::Approx(mix_of(gain(-10.0f) * gain(1.5f))).epsilon(1e-6)); // PRE moved as POST
    for (std::size_t i = 2; i < t1.size(); ++i) {
        CHECK(t1[i] == SetFxSlot{});
    }
    CHECK(s.channels[0].level_db == -3.0f);

    const auto& t2 = s.channels[1].fx.slots;
    CHECK(t2[0].type == EffectType::filter);
    CHECK(t2[1] == SetFxSlot{}); // a gap before the last effect stays empty
    CHECK(t2[2].type == EffectType::tremolo);
    CHECK(t2[3].type == EffectType::delay);
    CHECK(t2[3].params == delay_params);
    CHECK(t2[3].mix == Catch::Approx(mix_of(gain(-2.0f) * 0.5)).epsilon(1e-6));
    CHECK(t2[4] == SetFxSlot{});

    const auto& t3 = s.channels[2].fx.slots;
    CHECK(t3[0].type == EffectType::distortion);
    CHECK(t3[3].type == EffectType::autopan);
    CHECK_FALSE(t3[3].on);
    CHECK(t3[4].type == EffectType::reverb);
    CHECK(t3[4].params == reverb_params);
    CHECK(t3[4].mix == Catch::Approx(mix_of(gain(-3.0f) * gain(1.5f))).epsilon(1e-6));
    CHECK(t3[5] == SetFxSlot{});

    CHECK(s.channels[3].fx == pun::engine::SetFxChain{});
    CHECK(s.channels[3].pan == 0.5f);
}

// A 48 kHz FxChain with one slot as a set holds it, run block by block at
// 120 bpm (an 1/8D is 18000 frames).
struct Rig {
    static constexpr double rate = 48000.0;
    static constexpr std::uint32_t block = 128;
    pun::engine::FxChain chain{16, 0};
    pun::engine::FxScratch scratch;
    double beat = 0.0;

    explicit Rig(const SetFxSlot& s)
    {
        scratch.prepare(block);
        chain.prepare(rate, block, 960);
        REQUIRE(chain.set(0, s.type));
        for (std::size_t i = 0; i < pun::engine::effect_param_count; ++i) {
            REQUIRE(chain.set_param(0, i, s.params[i]));
        }
        REQUIRE(chain.set_mix(0, s.mix));
    }
    void run(std::vector<float>& l, std::vector<float>& r)
    {
        for (std::size_t at = 0; at + block <= l.size(); at += block) {
            bool has = false;
            for (std::uint32_t i = 0; i < block; ++i) {
                has = has || l[at + i] != 0.0f || r[at + i] != 0.0f;
            }
            (void)chain.process(l.data() + at, r.data() + at, block, has, scratch, {beat, 2.0 / rate, false},
                                nullptr);
            beat += 2.0 / rate * block;
        }
    }
};

double energy(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double e = 0.0;
    for (std::size_t i = from; i < to && i < x.size(); ++i) {
        e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    }
    return e;
}

// A 3.0.1 set of one channel with the given sends and returns (JSON text).
std::string one_channel(const std::string& sends, const std::string& fx, const std::string& returns)
{
    return R"({ "format": 1, "channels": [ { "sends": )" + sends + R"(, "fx": { "slots": )" + fx +
           R"( } } ], "returns": )" + returns + " }";
}

} // namespace

TEST_CASE("3.0.1 sends move into slots: A a DELAY, B a REVERB, with the return's settings and Mix k / (1 + k)",
          "[sets][file][migration][legacy-sends]")
{
    TempDir t;
    const fs::path path = t.dir / "old.punk3";
    pun::test::pack_set(path, pun::test::stored_set_json("0245-sends-before"));
    const auto r = SetFile::read(path);
    INFO(r.reason);
    REQUIRE(r.state.has_value());
    check_stored_301(*r.state, r.migrated);
    // The JSON half alone does the same.
    const auto j = SetFile::from_json(pun::test::stored_set_json("0245-sends-before"));
    REQUIRE(j.state.has_value());
    check_stored_301(*j.state, j.migrated);

    // Saved, it is in the new format: no sends, nothing to move again.
    REQUIRE(SetFile::write(t.dir / "again.punk3", *r.state).ok);
    const auto again = SetFile::read(t.dir / "again.punk3");
    REQUIRE(again.state.has_value());
    CHECK_FALSE(again.legacy.present);
    CHECK_FALSE(again.migrated.any());
    CHECK(pun::platform::legacy_sends_note(again.migrated).empty());
    CHECK(*again.state == *r.state);
}

TEST_CASE("3.0.1 sends: into an OFF return, a silent return or a full chain they are dropped, and listed",
          "[sets][file][migration][legacy-sends]")
{
    const std::string nulls = "[ null ]";
    SECTION("the DELAY OFF, return B at -inf")
    {
        const auto r = SetFile::from_json(R"({ "format": 1, "channels": [
            { "sends": [ { "amount_db": -3 }, { "amount_db": -3 } ] },
            { "sends": [ { "amount_db": 0, "tap": "pre" } ] } ],
          "returns": { "level_db": [ 0, "-inf" ], "delay": { "on": false } } })");
        REQUIRE(r.state.has_value());
        CHECK(r.migrated.tracks == 0);
        CHECK(r.migrated.moved == 0);
        CHECK(r.migrated.off_return == 2);
        CHECK(r.migrated.silent == 1);
        CHECK(r.state->channels[0].fx == pun::engine::SetFxChain{});
        CHECK(r.state->channels[1].fx == pun::engine::SetFxChain{});
        CHECK(pun::platform::legacy_sends_note(r.migrated) ==
              "2 SENDS INTO AN OFF RETURN DROPPED \xc2\xb7 1 SEND INTO A SILENT RETURN DROPPED");
    }
    SECTION("a return DELAY at Mix 0 sounds like nothing: dropped as silent; B moves")
    {
        const auto r = SetFile::from_json(one_channel(R"([ { "amount_db": 0 }, { "amount_db": 0 } ])", nulls,
                                                      R"({ "delay": { "mix": 0 } })"));
        REQUIRE(r.state.has_value());
        CHECK(r.migrated.silent == 1);
        CHECK(r.migrated.moved == 1);
        CHECK(r.state->channels[0].fx.slots[0].type == EffectType::reverb);
        CHECK(r.state->channels[0].fx.slots[0].mix == 0.5f); // k = 1
        CHECK(pun::platform::legacy_sends_note(r.migrated) ==
              "SENDS MOVED INTO SLOTS ON 1 TRACK \xc2\xb7 1 SEND INTO A SILENT RETURN DROPPED");
    }
    SECTION("a chain with its last slot taken: no room, the slots unchanged")
    {
        std::string full = "[";
        for (int i = 0; i < 8; ++i) {
            full += std::string(i == 0 ? "" : ", ") + R"({ "type": "filter" })";
        }
        full += "]";
        const auto r =
            SetFile::from_json(one_channel(R"([ { "amount_db": -6 }, { "amount_db": -6 } ])", full, "{}"));
        REQUIRE(r.state.has_value());
        CHECK(r.migrated.no_room == 2);
        CHECK(r.migrated.tracks == 0);
        for (const auto& s : r.state->channels[0].fx.slots) {
            CHECK(s.type == EffectType::filter);
        }
        CHECK(pun::platform::legacy_sends_note(r.migrated) == "2 SENDS WITHOUT A FREE SLOT DROPPED");

        // Slot 8 alone taken: no room either (only slots after the last effect).
        const auto last = SetFile::from_json(one_channel(
            R"([ { "amount_db": -6 } ])", R"([ null, null, null, null, null, null, null, { "type": "eq" } ])", "{}"));
        REQUIRE(last.state.has_value());
        CHECK(last.migrated.no_room == 1);
        CHECK(last.state->channels[0].fx.slots[0] == SetFxSlot{});

        // Slot 7 the last: A takes 8, B has no room.
        const auto one = SetFile::from_json(one_channel(R"([ { "amount_db": -6 }, { "amount_db": -6 } ])",
                                                        R"([ null, null, null, null, null, null, { "type": "eq" } ])",
                                                        "{}"));
        REQUIRE(one.state.has_value());
        CHECK(one.state->channels[0].fx.slots[7].type == EffectType::delay);
        CHECK(one.migrated.moved == 1);
        CHECK(one.migrated.no_room == 1);
        CHECK(pun::platform::legacy_sends_note(one.migrated) ==
              "SENDS MOVED INTO SLOTS ON 1 TRACK \xc2\xb7 1 SEND WITHOUT A FREE SLOT DROPPED");
    }
    SECTION("values out of range are clamped into the effect's; the defaults where missing")
    {
        const auto r = SetFile::from_json(one_channel(
            R"([ { "amount_db": 20 }, { "amount_db": 0 } ])", nulls,
            R"({ "level_db": [ 30, 0 ], "delay": { "time_mode": 3, "division": 9, "feel": -1, "free_ms": 5000,
                 "feedback": 2, "hp_hz": 1, "lp_hz": 99999, "mix": 4, "ping_pong": 0.4, "tail_on_stop": 7 },
                 "reverb": { "size": 2, "decay_seconds": 100, "pre_delay_ms": -5, "freeze": 0.7 } })"));
        REQUIRE(r.state.has_value());
        const auto& d = r.state->channels[0].fx.slots[0];
        REQUIRE(d.type == EffectType::delay);
        CHECK(d.params[DelayEffect::time_mode] == 1.0f);
        CHECK(d.params[DelayEffect::rate] == 12.0f); // 1/32 (4) x straight (0)
        CHECK(d.params[DelayEffect::free_ms] == 2000.0f);
        CHECK(d.params[DelayEffect::feedback] == 0.95f);
        CHECK(d.params[DelayEffect::hp_hz] == 20.0f);
        CHECK(d.params[DelayEffect::lp_hz] == 20000.0f);
        CHECK(d.params[DelayEffect::ping_pong] == 0.0f);
        CHECK(d.params[DelayEffect::tail_on_stop] == 1.0f);
        // +6 dB at most for the send and the Return level, wet at most 1: k about 4.
        CHECK(d.mix == Catch::Approx(mix_of(gain(6.0f) * gain(6.0f))).epsilon(1e-6));
        const auto& v = r.state->channels[0].fx.slots[1];
        REQUIRE(v.type == EffectType::reverb);
        CHECK(v.params[0] == 1.0f);
        CHECK(v.params[1] == 20.0f);
        CHECK(v.params[2] == 0.0f);
        CHECK(v.params[3] == 0.4f); // missing: the 3.0.1 default
        CHECK(v.params[5] == 1.0f); // Freeze rounded
        CHECK(v.mix == 0.5f);

        // No "returns" at all (a saved sound's channel): the 3.0.1 defaults,
        // 0 dB returns and the DELAY wet only, so k is the send's gain.
        const auto bare = SetFile::from_json(R"({ "format": 1, "channels": [ { "sends": [ { "amount_db": -6 } ] } ] })");
        REQUIRE(bare.state.has_value());
        const auto& b = bare.state->channels[0].fx.slots[0];
        CHECK(b.type == EffectType::delay);
        CHECK(b.params == pun::engine::default_effect_params(EffectType::delay).values); // 1/8D, 375, 0.35, 80, 8k
        CHECK(b.mix == Catch::Approx(mix_of(gain(-6.0f))).epsilon(1e-6));
    }
}

TEST_CASE("3.0.1 sends: a set without sends opens unchanged, with no note", "[sets][file][migration][legacy-sends]")
{
    // Written since ADR 0245: no sends.
    SetState s;
    s.channels.resize(2);
    s.channels[0].fx.slots[0].type = EffectType::filter;
    s.channels[0].fx.slots[0].params = pun::engine::default_effect_params(EffectType::filter).values;
    s.channels[1].pan = -0.25f;
    const auto now = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(now.state.has_value());
    CHECK_FALSE(now.migrated.any());
    CHECK(pun::platform::legacy_sends_note(now.migrated).empty());
    CHECK(now.state->channels == s.channels);

    // A 3.0.1 set whose sends are all at -inf: nothing moves, nothing said.
    const auto quiet = SetFile::from_json(one_channel(R"([ { "amount_db": "-inf", "tap": "pre" }, { "amount_db": "-inf" } ])",
                                                      R"([ { "type": "filter" } ])", R"({ "delay": { "on": false } })"));
    REQUIRE(quiet.state.has_value());
    CHECK(quiet.legacy.present);
    CHECK_FALSE(quiet.migrated.any());
    CHECK(pun::platform::legacy_sends_note(quiet.migrated).empty());
    CHECK(quiet.state->channels[0].fx.slots[0].type == EffectType::filter);
    CHECK(quiet.state->channels[0].fx.slots[1] == SetFxSlot{});

    // A sound library's sends are not moved (ADR 0245: a library sound has none).
    const auto lib = SetFile::library_from_json(R"({ "format": 1, "sounds": [ { "name": "X",
        "tracks": [ {} ], "channels": [ { "sends": [ { "amount_db": 0 } ] } ] } ] })");
    REQUIRE(lib);
    REQUIRE(lib.sounds.size() == 1);
    CHECK(lib.sounds[0].state.channels.at(0).fx == pun::engine::SetFxChain{});
}

TEST_CASE("3.0.1 sends: the moved DELAY's wet / dry is the old send's k", "[sets][file][migration][legacy-sends]")
{
    // A clean return DELAY (filters OFF, no feedback, 1/8D: 18000 frames at
    // 120 bpm) at Mix 0.8, Return A +2 dB, a send at -6 dB. In 3.0.1 the
    // track's dry went on as it was and the send added g x r x 0.8 of the
    // repeat: wet / dry = k. The moved slot's dry is (1 - Mix), its repeat Mix.
    const auto r = SetFile::from_json(one_channel(
        R"([ { "amount_db": -6, "tap": "post" } ])", "[ null ]",
        R"({ "level_db": [ 2, 0 ], "delay": { "feedback": 0, "hp_hz": 20, "lp_hz": 20000, "mix": 0.8 } })"));
    REQUIRE(r.state.has_value());
    const SetFxSlot& slot = r.state->channels[0].fx.slots[0];
    REQUIRE(slot.type == EffectType::delay);
    const double k = gain(-6.0f) * gain(2.0f) * 0.8;
    CAPTURE(k);

    Rig rig(slot);
    constexpr std::size_t at = Rig::block * 10;
    constexpr std::size_t d = 18000;
    std::vector<float> l(Rig::block * 300, 0.0f), rr(Rig::block * 300, 0.0f);
    // A short burst (a Hann-windowed 1 kHz tone, 256 frames): its energy dry,
    // and its energy one 1/8D later.
    for (std::size_t i = 0; i < 256; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) / 256.0);
        l[at + i] = static_cast<float>(0.5 * w * std::sin(2.0 * 3.14159265358979323846 * 1000.0 *
                                                           static_cast<double>(i) / Rig::rate));
        rr[at + i] = l[at + i];
    }
    const double input = energy(l, at, at + 256);
    rig.run(l, rr);
    const double dry = energy(l, at, at + 256);
    const double wet = energy(l, at + d, at + d + 256);
    REQUIRE(dry > 0.0);
    CHECK(dry / input == Catch::Approx((1.0 - slot.mix) * (1.0 - slot.mix)).epsilon(1e-4));
    // Energy goes as the square of the amplitude: wet / dry energy is k^2.
    CHECK(std::sqrt(wet / dry) == Catch::Approx(k).epsilon(1e-3));
    CHECK(energy(l, at + 256, at + d) == 0.0); // nothing between
}

TEST_CASE("3.0.1 sends: the moved REVERB's wet / dry is the old send's k", "[sets][file][migration][legacy-sends]")
{
    // Return B at -1 dB, a send at -4 dB; the return REVERB was all wet. The
    // slot at its Mix against the same REVERB at Mix 1 (the network alone):
    // its dry is (1 - Mix) of the input and its tail Mix of the network's.
    const auto r = SetFile::from_json(one_channel(R"([ { "amount_db": "-inf" }, { "amount_db": -4, "tap": "pre" } ])",
                                                  "[ null ]", R"({ "level_db": [ 0, -1 ] })"));
    REQUIRE(r.state.has_value());
    const SetFxSlot& slot = r.state->channels[0].fx.slots[0];
    REQUIRE(slot.type == EffectType::reverb);
    const double k = gain(-4.0f) * gain(-1.0f);
    CAPTURE(k);
    SetFxSlot all_wet = slot;
    all_wet.mix = 1.0f;

    constexpr std::size_t at = Rig::block * 10;
    constexpr std::size_t n = Rig::block * 400;
    auto render = [&](const SetFxSlot& s, std::vector<float>& l) {
        Rig rig(s);
        l.assign(n, 0.0f);
        std::vector<float> rr(n, 0.0f);
        l[at] = 1.0f;
        rr[at] = 1.0f;
        rig.run(l, rr);
    };
    std::vector<float> mixed, network;
    render(slot, mixed);
    render(all_wet, network);
    const double dry = mixed[at];
    CHECK(network[at] == 0.0f); // 10 ms of Pre: the network says nothing yet
    CHECK(dry == Catch::Approx(1.0 - slot.mix).epsilon(1e-6));
    const double wet = std::sqrt(energy(mixed, at + 1, n));
    const double alone = std::sqrt(energy(network, at + 1, n));
    REQUIRE(alone > 0.0);
    // The tail relative to the dry, against the old send's: k x the network.
    CHECK((wet / dry) / alone == Catch::Approx(k).epsilon(1e-4));
}

TEST_CASE("3.0.1 sends: a recovered set and a saved sound get them moved too", "[sets][file][migration][legacy-sends]")
{
    TempDir t;
    {
        // A recovery file left by 3.0.1.
        const fs::path folder = pun::platform::RecoveryFiles::folder(t.dir);
        fs::create_directories(folder);
        pun::test::pack_set(pun::platform::RecoveryFiles::set_file(folder),
                            pun::test::stored_set_json("0245-sends-before"));
        const auto r = SetFile::read(pun::platform::RecoveryFiles::found_set_file(folder));
        REQUIRE(r.state.has_value());
        check_stored_301(*r.state, r.migrated);
    }
    {
        // A saved sound from 3.0.1: its channel's sends, no returns (the
        // 3.0.1 defaults: 0 dB, the DELAY wet only, the REVERB's).
        const std::string sound = R"({ "format": 1, "kind": "sound", "app": "pun.ktu.red.3",
            "samples": [ { "name": "0001.wav", "sample_rate": 48000, "channels": 1, "frames": 4800 } ],
            "tracks": [ { "a": { "audio": "0001.wav", "root": { "key": 69 } } } ],
            "channels": [ { "sends": [ { "amount_db": -12, "tap": "pre" }, { "amount_db": -6 } ],
                            "fx": { "slots": [ { "type": "filter" } ] } } ] })";
        const fs::path path = t.dir / "old.punk3sound";
        pun::test::pack_set(path, sound, true, "sound.json");
        const auto r = SetFile::read_sound(path);
        INFO(r.reason);
        REQUIRE(r.state.has_value());
        CHECK(r.migrated.tracks == 1);
        CHECK(r.migrated.moved == 2);
        const auto& slots = r.state->channels.at(0).fx.slots;
        CHECK(slots[0].type == EffectType::filter);
        CHECK(slots[1].type == EffectType::delay);
        CHECK(slots[1].mix == Catch::Approx(mix_of(gain(-12.0f))).epsilon(1e-6));
        CHECK(slots[2].type == EffectType::reverb);
        CHECK(slots[2].params == pun::engine::default_effect_params(EffectType::reverb).values);
        CHECK(slots[2].mix == Catch::Approx(mix_of(gain(-6.0f))).epsilon(1e-6));
    }
}
