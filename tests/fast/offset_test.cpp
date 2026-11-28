// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The semitone offset (issue #57, ADR 0059): every note moved by -24..24
// semitones, or by whole octaves; notes pushed off the keyboard dropped with
// their note offs; a note off goes to the pitch its note on played, so a
// change while notes are held hangs nothing.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::MidiFxChain;
using pun::engine::MidiFxTime;
using pun::engine::MidiFxType;
using pun::engine::MidiNote;
using pun::engine::MidiNoteSink;
using pun::engine::OffsetMidiEffect;

namespace {

constexpr double rate = 48000.0;
using O = OffsetMidiEffect;
using V = std::vector<int>;

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    V ons;
    V offs;
    void midi_fx_out(const MidiNote& n, std::int64_t /*now*/) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        (n.on ? ons : offs).push_back(n.pitch);
    }
    [[nodiscard]] bool balanced() const
    {
        return std::all_of(down.begin(), down.end(), [](int d) { return d == 0; });
    }
};

struct Rig {
    MidiFxChain chain;
    Sink sink;

    explicit Rig(float offset = 0.0f, float mode = 0.0f)
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::offset));
        REQUIRE(chain.set_param(0, O::offset, offset));
        REQUIRE(chain.set_param(0, O::mode, mode));
        chain.sync(MidiFxTime{}, sink);
    }
    void set(std::size_t i, float v)
    {
        REQUIRE(chain.set_param(0, i, v));
        chain.sync(MidiFxTime{}, sink);
    }
    void key(std::uint8_t p, bool on) { chain.note(MidiNote{p, on ? 0.8f : 0.0f, on}, MidiFxTime{}, sink); }
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

} // namespace

TEST_CASE("offset: semitones and octaves", "[midi-fx][offset]")
{
    CHECK(std::string(pun::engine::midi_fx_type_name(MidiFxType::offset)) == "OFFSET");
    CHECK(std::string(O::mode_name(O::octaves)) == "OCTAVES");
    CHECK(O::shift_of(7.0f, O::semitones) == 7);
    CHECK(O::shift_of(-24.0f, O::semitones) == -24);
    CHECK(O::shift_of(30.0f, O::semitones) == 24); // clamped
    CHECK(O::shift_of(-2.6f, O::semitones) == -3);
    CHECK(O::shift_of(5.0f, O::octaves) == 0);
    CHECK(O::shift_of(6.0f, O::octaves) == 12);
    CHECK(O::shift_of(-6.0f, O::octaves) == -12);
    CHECK(O::shift_of(17.0f, O::octaves) == 12);
    CHECK(O::shift_of(-18.0f, O::octaves) == -24);
    CHECK(O::shift_of(40.0f, O::octaves) == 24);

    Rig none;
    none.key(60, true);
    none.key(60, false);
    CHECK(none.sink.ons == V{60}); // default: unchanged
    CHECK(none.sink.offs == V{60});

    Rig up(7.0f);
    up.key(60, true);
    up.key(60, false);
    CHECK(up.sink.ons == V{67});
    CHECK(up.sink.offs == V{67});

    Rig down(-24.0f);
    down.key(60, true);
    CHECK(down.sink.ons == V{36});

    Rig oct(-7.0f, 1.0f); // OCTAVES: -7 snaps to -12
    oct.key(60, true);
    CHECK(oct.sink.ons == V{48});
    oct.set(O::offset, 20.0f); // 24
    oct.key(62, true);
    CHECK(oct.sink.ons == V{48, 86});
    oct.set(O::mode, 0.0f); // SEMITONES: 20
    oct.key(64, true);
    CHECK(oct.sink.ons == V{48, 86, 84});
    oct.key(60, false);
    oct.key(62, false);
    oct.key(64, false);
    CHECK(oct.sink.offs == V{48, 86, 84});
    CHECK(oct.sink.balanced());
}

TEST_CASE("offset: notes pushed out of range are dropped, with their note offs", "[midi-fx][offset]")
{
    Rig rig(24.0f);
    rig.key(110, true); // 134: dropped
    rig.key(100, true); // 124
    CHECK(rig.sink.ons == V{124});
    rig.set(O::offset, 0.0f);
    rig.key(110, false); // nothing: its note on never went out
    rig.key(100, false);
    CHECK(rig.sink.offs == V{124});
    rig.set(O::offset, -24.0f);
    rig.key(10, true);
    rig.key(10, false);
    rig.key(30, true);
    rig.key(30, false);
    CHECK(rig.sink.ons == V{124, 6});
    CHECK(rig.sink.offs == V{124, 6});
    CHECK(rig.sink.balanced());
    CHECK(rig.chain.held_total(0) == 0);
    CHECK(rig.chain.held_total(1) == 0);
}

TEST_CASE("offset: a change while notes are held leaves no hanging notes", "[midi-fx][offset]")
{
    SECTION("the note off goes to the pitch played")
    {
        Rig rig(5.0f);
        rig.key(60, true); // 65
        rig.set(O::offset, 12.0f);
        rig.key(60, true); // the same key again: 72
        rig.key(64, true); // 76
        rig.set(O::mode, 1.0f);
        rig.set(O::offset, -12.0f);
        CHECK(rig.sink.offs.empty()); // a change ends nothing held
        rig.key(60, false); // the last 60 first: 72
        rig.key(60, false); // 65
        rig.key(64, false); // 76
        CHECK(rig.sink.ons == V{65, 72, 76});
        CHECK(rig.sink.offs == V{72, 65, 76});
        CHECK(rig.sink.balanced());
        rig.key(60, false); // stray: nothing
        CHECK(rig.sink.offs.size() == 3);
    }
    SECTION("more than 8 note ons on one key: the rest dropped with their offs")
    {
        Rig rig(1.0f);
        for (int i = 0; i < 10; ++i) {
            rig.key(60, true);
        }
        for (int i = 0; i < 10; ++i) {
            rig.key(60, false);
        }
        CHECK(rig.sink.ons.size() == O::depth);
        CHECK(rig.sink.offs.size() == O::depth);
        CHECK(rig.sink.balanced());
    }
    SECTION("random notes and offset changes: nothing left on")
    {
        for (std::uint32_t seed = 1; seed <= 20; ++seed) {
            std::mt19937 rng(seed);
            Rig rig;
            std::array<int, 128> keys{};
            for (int step = 0; step < 500; ++step) {
                const auto r = rng() % 10;
                const auto p = static_cast<std::uint8_t>(rng() % 128);
                if (r < 4) {
                    rig.key(p, true);
                    ++keys[p];
                } else if (r < 7) {
                    if (keys[p] > 0) {
                        rig.key(p, false);
                        --keys[p];
                    }
                } else if (r < 9) {
                    rig.set(O::offset, static_cast<float>(static_cast<int>(rng() % 61) - 30));
                } else {
                    rig.set(O::mode, static_cast<float>(rng() % 2));
                }
            }
            for (std::uint8_t p = 0; p < 128; ++p) {
                for (; keys[p] > 0; --keys[p]) {
                    rig.key(p, false);
                }
            }
            CHECK(rig.sink.balanced());
            CHECK(rig.chain.held_total(0) == 0);
            CHECK(rig.chain.held_total(1) == 0);
        }
    }
}

TEST_CASE("offset: 16 tracks x 4 offsets changing while notes play don't allocate or lock",
          "[midi-fx][offset][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.01f, 480000), 60,
                                                          pun::test::instant_envelope()));
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_midi_fx(t, s, MidiFxType::offset));
            }
        }
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % 4;
                switch (k % 5) {
                case 0: (void)engine.set_track_midi_fx_param(t, slot, O::offset, static_cast<float>(k % 49) - 24.0f); break;
                case 1: (void)engine.set_track_midi_fx_param(t, slot, O::mode, static_cast<float>(k % 2)); break;
                case 2: (void)engine.set_track_midi_fx_bypass(t, (round & 2) != 0); break;
                case 3: (void)engine.set_track_midi_fx_on(t, slot, (round & 1) == 0); break;
                default: (void)engine.move_track_midi_fx(t, slot, slot == 3 ? -1 : 1); break;
                }
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto pitch = static_cast<std::uint8_t>(55 + (k % 9));
                REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.8f, static_cast<std::uint32_t>(k % 300), t8)));
                REQUIRE(engine.push_command(Command::make_note_off(pitch, static_cast<std::uint32_t>(300 + k % 200), t8)));
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            std::vector<float> left(128);
            std::vector<float> right(128);
            for (int b = 0; b < 4; ++b) {
                float* outputs[] = {left.data(), right.data()};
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
