// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The chorder (issue #56, ADR 0059 / 0097): a MIDI effect that plays a chord
// on each key. Shape (MAJ, MIN, 7TH, SUS4, POWER, CUSTOM), a CUSTOM chord
// taken by playing it, Inversion, Voicing, Strum (ms or synced), Vel Tilt;
// note offs match, also for chords sharing a pitch.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

using pun::engine::ChorderMidiEffect;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::MidiFxChain;
using pun::engine::MidiFxTime;
using pun::engine::MidiFxType;
using pun::engine::MidiNote;
using pun::engine::MidiNoteSink;
using Catch::Matchers::WithinAbs;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
using C = ChorderMidiEffect;

MidiFxTime grid(std::int64_t now)
{
    MidiFxTime t;
    t.now = now;
    t.sample_rate = rate;
    t.beat_frames = static_cast<double>(beat);
    t.grid_beat = static_cast<double>(now) / static_cast<double>(beat);
    t.next_beat = (now + beat - 1) / beat;
    t.frames_to_next_beat = t.next_beat * beat - now;
    return t;
}

struct Out {
    std::int64_t at;
    MidiNote note;
};

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    std::vector<Out> log;
    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        log.push_back({now, n});
    }
    [[nodiscard]] std::vector<int> ons() const
    {
        std::vector<int> v;
        for (const Out& o : log) {
            if (o.note.on) {
                v.push_back(o.note.pitch);
            }
        }
        return v;
    }
    [[nodiscard]] std::vector<int> offs() const
    {
        std::vector<int> v;
        for (const Out& o : log) {
            if (!o.note.on) {
                v.push_back(o.note.pitch);
            }
        }
        return v;
    }
    [[nodiscard]] int sounding() const
    {
        int c = 0;
        for (const int d : down) {
            c += d;
        }
        return c;
    }
    [[nodiscard]] bool balanced() const
    {
        return std::all_of(down.begin(), down.end(), [](int d) { return d == 0; });
    }
};

// A chain with a chorder in slot 0.
struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;

    explicit Rig(std::initializer_list<std::pair<std::size_t, float>> params = {})
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::chord));
        for (const auto& [i, v] : params) {
            REQUIRE(chain.set_param(0, i, v));
        }
        chain.sync(grid(0), sink);
    }
    C& chorder() { return static_cast<C&>(*chain.unit(0)->effect); }
    void set(std::size_t i, float v)
    {
        REQUIRE(chain.set_param(0, i, v));
        chain.sync(grid(now), sink);
    }
    float param(std::size_t i) const { return chain.status().slots[0].params.values[i]; }
    void key(std::uint8_t p, bool on, float v = 0.8f) { chain.note(MidiNote{p, on ? v : 0.0f, on}, grid(now), sink); }
    void run(std::int64_t until)
    {
        for (std::int64_t due = chain.next_due(); due < until; due = chain.next_due()) {
            REQUIRE(due >= now);
            now = due;
            chain.advance(grid(now), sink);
        }
        now = until;
    }
};

std::vector<int> iv(int shape, int inversion, int voicing = C::voicing_close, std::uint32_t mask = C::major_mask)
{
    std::array<int, C::max_notes> out{};
    const std::size_t n = C::intervals(shape, mask, inversion, voicing, out);
    return {out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n)};
}

using V = std::vector<int>;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

} // namespace

TEST_CASE("chorder: intervals for each shape and inversion", "[midi-fx][chorder]")
{
    CHECK(iv(C::shape_maj, 0) == V{0, 4, 7});
    CHECK(iv(C::shape_maj, 1) == V{4, 7, 12});
    CHECK(iv(C::shape_maj, 2) == V{7, 12, 16});
    CHECK(iv(C::shape_maj, 9) == V{7, 12, 16}); // clamped to notes - 1
    CHECK(iv(C::shape_min, 0) == V{0, 3, 7});
    CHECK(iv(C::shape_min, 1) == V{3, 7, 12});
    CHECK(iv(C::shape_min, 2) == V{7, 12, 15});
    CHECK(iv(C::shape_7th, 0) == V{0, 4, 7, 10});
    CHECK(iv(C::shape_7th, 1) == V{4, 7, 10, 12});
    CHECK(iv(C::shape_7th, 2) == V{7, 10, 12, 16});
    CHECK(iv(C::shape_7th, 3) == V{10, 12, 16, 19});
    CHECK(iv(C::shape_sus4, 0) == V{0, 5, 7});
    CHECK(iv(C::shape_sus4, 1) == V{5, 7, 12});
    CHECK(iv(C::shape_sus4, 2) == V{7, 12, 17});
    CHECK(iv(C::shape_power, 0) == V{0, 7});
    CHECK(iv(C::shape_power, 1) == V{7, 12});
    CHECK(iv(C::shape_power, 3) == V{7, 12});
    // CUSTOM: bit i - 1 is interval i. m7 (0 3 7 10), a 9th (14), and 24.
    const std::uint32_t m7 = (1u << 2) | (1u << 6) | (1u << 9);
    CHECK(iv(C::shape_custom, 0, C::voicing_close, m7) == V{0, 3, 7, 10});
    CHECK(iv(C::shape_custom, 2, C::voicing_close, m7) == V{7, 10, 12, 15});
    CHECK(iv(C::shape_custom, 0, C::voicing_close, (1u << 13) | (1u << 23)) == V{0, 14, 24});
    CHECK(iv(C::shape_custom, 0, C::voicing_close, 0) == V{0}); // the root alone
    CHECK(iv(C::shape_custom, 1, C::voicing_close, 1u << 11) == V{12}); // 0 and 12: inverted, one note
    // Voicing, after the inversion: OPEN lifts the second-lowest, DROP-2
    // lowers the second-highest; no effect on 2-note chords.
    CHECK(iv(C::shape_maj, 0, C::voicing_open) == V{0, 7, 16});
    CHECK(iv(C::shape_maj, 1, C::voicing_open) == V{4, 12, 19});
    CHECK(iv(C::shape_maj, 0, C::voicing_drop2) == V{-8, 0, 7});
    CHECK(iv(C::shape_7th, 0, C::voicing_open) == V{0, 7, 10, 16});
    CHECK(iv(C::shape_7th, 0, C::voicing_drop2) == V{-5, 0, 4, 10});
    CHECK(iv(C::shape_power, 0, C::voicing_open) == V{0, 7});
    CHECK(iv(C::shape_power, 0, C::voicing_drop2) == V{0, 7});

    // Through the chain: names, defaults, and notes off the keyboard left out.
    CHECK(std::string(pun::engine::midi_fx_type_name(MidiFxType::chord)) == "CHORD");
    CHECK(std::string(C::shape_name(C::shape_7th)) == "7TH");
    CHECK(std::string(C::voicing_name(C::voicing_drop2)) == "DROP-2");
    Rig rig;
    rig.key(60, true);
    CHECK(rig.sink.ons() == V{60, 64, 67});
    rig.key(60, false);
    CHECK(rig.sink.offs() == V{60, 64, 67});
    rig.sink.log.clear();
    rig.set(C::shape, static_cast<float>(C::shape_7th));
    rig.set(C::inversion, 1.0f);
    rig.key(60, true);
    CHECK(rig.sink.ons() == V{64, 67, 70, 72});
    rig.key(60, false);
    rig.sink.log.clear();
    rig.set(C::inversion, 0.0f);
    rig.key(120, true); // 7TH: 120 124 127; 130 left out
    CHECK(rig.sink.ons() == V{120, 124, 127});
    rig.set(C::voicing, static_cast<float>(C::voicing_drop2));
    rig.key(3, true); // 7TH DROP-2 (-5 0 4 10): -2 left out, 3 7 13
    CHECK(rig.sink.ons() == V{120, 124, 127, 3, 7, 13});
    rig.key(120, false);
    rig.key(3, false);
    CHECK(rig.sink.balanced());
    CHECK(rig.chain.held_total(1) == 0);
}

TEST_CASE("chorder: strum timing is exact, in ms and synced, up and down", "[midi-fx][chorder]")
{
    SECTION("10 ms up: 480 frames apart, from the key's frame")
    {
        Rig rig({{C::strum, 10.0f}});
        rig.now = 1000;
        rig.key(60, true);
        rig.run(5000);
        REQUIRE(rig.sink.log.size() == 3);
        CHECK(rig.sink.log[0].at == 1000);
        CHECK(rig.sink.log[1].at == 1480);
        CHECK(rig.sink.log[2].at == 1960);
        CHECK(rig.sink.ons() == V{60, 64, 67});
    }
    SECTION("7 ms down, 7TH: 336 frames apart, highest first")
    {
        Rig rig({{C::strum, 7.0f}, {C::strum_dir, 1.0f}, {C::shape, static_cast<float>(C::shape_7th)}});
        rig.now = 77;
        rig.key(48, true);
        rig.run(5000);
        CHECK(rig.sink.ons() == V{58, 55, 52, 48});
        REQUIRE(rig.sink.log.size() == 4);
        for (std::size_t i = 0; i < 4; ++i) {
            CHECK(rig.sink.log[i].at == 77 + 336 * static_cast<std::int64_t>(i));
        }
    }
    SECTION("synced: 1/64 .. 1/8 notes on the grid's beat length")
    {
        for (int sync = 1; sync < C::sync_count; ++sync) {
            Rig rig({{C::strum_sync, static_cast<float>(sync)}, {C::strum, 100.0f}}); // ms ignored when synced
            rig.now = 500;
            rig.key(60, true);
            rig.run(500 + 4 * beat);
            const auto gap = static_cast<std::int64_t>(C::sync_beats(sync) * static_cast<double>(beat));
            REQUIRE(rig.sink.log.size() == 3);
            for (std::size_t i = 0; i < 3; ++i) {
                CHECK(rig.sink.log[i].at == 500 + gap * static_cast<std::int64_t>(i));
            }
        }
        CHECK(C::sync_beats(3) == 0.25); // 1/16: 6000 frames at 120 BPM
    }
    SECTION("released mid-strum: the notes not yet out are dropped, offs match")
    {
        Rig rig({{C::strum, 10.0f}});
        rig.key(60, true);
        rig.run(600); // 60 at 0, 64 at 480
        rig.key(60, false);
        rig.run(5000);
        CHECK(rig.sink.ons() == V{60, 64});
        CHECK(rig.sink.offs() == V{60, 64});
        CHECK(rig.chorder().pending() == 0);
        CHECK(rig.chain.next_due() == pun::engine::midi_fx_never);
    }
}

TEST_CASE("chorder: velocity tilt across the chord", "[midi-fx][chorder]")
{
    const auto velocities = [](float tilt, float dir) {
        Rig rig({{C::vel_tilt, tilt}, {C::strum_dir, dir}});
        rig.key(60, true, 0.5f);
        std::vector<float> v;
        for (const Out& o : rig.sink.log) {
            v.push_back(o.note.velocity);
        }
        return v;
    };
    auto v = velocities(1.0f, 0.0f); // lowest x 0.5, highest x 1.5
    REQUIRE(v.size() == 3);
    CHECK_THAT(v[0], WithinAbs(0.25, 1e-6));
    CHECK_THAT(v[1], WithinAbs(0.5, 1e-6));
    CHECK_THAT(v[2], WithinAbs(0.75, 1e-6));
    v = velocities(-0.5f, 1.0f); // DOWN: 67 first; tilt by pitch, not by strum order
    REQUIRE(v.size() == 3);
    CHECK_THAT(v[0], WithinAbs(0.5 * 0.75, 1e-6));
    CHECK_THAT(v[1], WithinAbs(0.5, 1e-6));
    CHECK_THAT(v[2], WithinAbs(0.5 * 1.25, 1e-6));
    v = velocities(0.0f, 0.0f);
    CHECK(v == std::vector<float>{0.5f, 0.5f, 0.5f});
    Rig loud({{C::vel_tilt, 1.0f}});
    loud.key(60, true, 1.0f);
    CHECK(loud.sink.log[2].note.velocity == 1.0f); // clamped
}

TEST_CASE("chorder: note offs match, for shared pitches and through changes", "[midi-fx][chorder]")
{
    SECTION("two chords sharing pitches: counted per pitch")
    {
        Rig rig;
        rig.key(60, true); // C E G
        rig.set(C::shape, static_cast<float>(C::shape_min));
        rig.key(64, true); // E G B: E and G already on
        CHECK(rig.sink.ons() == V{60, 64, 67, 71});
        rig.key(60, false); // C goes; E and G stay for the E minor
        CHECK(rig.sink.offs() == V{60});
        rig.key(64, false);
        CHECK(rig.sink.offs() == V{60, 64, 67, 71});
        CHECK(rig.sink.balanced());
    }
    SECTION("a change while held: the held chord ends as it was played")
    {
        Rig rig;
        rig.key(60, true);
        rig.set(C::shape, static_cast<float>(C::shape_power));
        rig.set(C::inversion, 1.0f);
        rig.key(60, false);
        CHECK(rig.sink.offs() == V{60, 64, 67});
        CHECK(rig.sink.balanced());
    }
    SECTION("the same key twice (live and clip): one chord, off with the last")
    {
        Rig rig;
        rig.key(60, true);
        rig.key(60, true);
        rig.key(60, false);
        CHECK(rig.sink.offs().empty());
        rig.key(60, false);
        rig.key(60, false); // stray
        CHECK(rig.sink.ons() == V{60, 64, 67});
        CHECK(rig.sink.offs() == V{60, 64, 67});
    }
    SECTION("random notes, strums and edits: nothing left on")
    {
        for (std::uint32_t seed = 1; seed <= 20; ++seed) {
            std::mt19937 rng(seed);
            Rig rig;
            std::array<int, 128> keys{};
            for (int step = 0; step < 400; ++step) {
                const auto r = rng() % 10;
                const auto p = static_cast<std::uint8_t>(40 + rng() % 30);
                if (r < 4) {
                    rig.key(p, true, 0.1f + static_cast<float>(rng() % 9) / 10.0f);
                    ++keys[p];
                } else if (r < 7) {
                    if (keys[p] > 0) {
                        rig.key(p, false);
                        --keys[p];
                    }
                } else if (r == 7) {
                    rig.set(static_cast<std::size_t>(rng() % 7), static_cast<float>(rng() % 6));
                } else if (r == 8) {
                    rig.set(C::strum, static_cast<float>(rng() % 30));
                } else {
                    rig.set(C::custom, static_cast<float>(rng() % 5000));
                }
                rig.run(rig.now + static_cast<std::int64_t>(rng() % 3000));
            }
            for (std::uint8_t p = 0; p < 128; ++p) {
                for (; keys[p] > 0; --keys[p]) {
                    rig.key(p, false);
                }
            }
            rig.run(rig.now + 10 * beat);
            CHECK(rig.sink.balanced());
            CHECK(rig.chain.held_total(0) == 0);
            CHECK(rig.chain.held_total(1) == 0);
            CHECK(rig.chorder().pending() == 0);
            CHECK(rig.chain.dropped() == 0);
        }
    }
    SECTION("removed mid-strum: the chain ends what went out")
    {
        Rig rig({{C::strum, 10.0f}});
        rig.key(60, true);
        rig.run(600);
        REQUIRE(rig.chain.remove(0));
        rig.chain.sync(grid(rig.now), rig.sink);
        rig.key(60, false);
        rig.run(5000);
        CHECK(rig.sink.balanced());
        CHECK(rig.sink.ons() == V{60, 64, 60}); // the key itself goes on straight through
    }
}

TEST_CASE("chorder: a CUSTOM chord taken by playing it", "[midi-fx][chorder]")
{
    Rig rig;
    rig.set(C::capture, 1.0f);
    CHECK(rig.chorder().armed());
    // A Cm7 played as overlapping keys: passes through as played.
    rig.key(60, true);
    rig.key(67, true);
    rig.key(63, true);
    rig.key(67, false); // still capturing: 60 and 63 down
    rig.key(70, true);
    CHECK(rig.chorder().capturing());
    rig.key(60, false);
    rig.key(63, false);
    CHECK(rig.chorder().armed());
    rig.key(70, false); // all keys up: taken
    CHECK(rig.sink.ons() == V{60, 67, 63, 70});
    CHECK(rig.sink.balanced());
    CHECK_FALSE(rig.chorder().armed());
    // Written back to the slot: the mask, shape CUSTOM, capture off.
    const std::uint32_t m7 = (1u << 2) | (1u << 6) | (1u << 9);
    CHECK(rig.param(C::custom) == static_cast<float>(m7));
    CHECK(rig.param(C::shape) == static_cast<float>(C::shape_custom));
    CHECK(rig.param(C::capture) == 0.0f);
    rig.sink.log.clear();
    rig.key(62, true);
    CHECK(rig.sink.ons() == V{62, 65, 69, 72});
    rig.key(62, false);
    // A later sync (any change) keeps it.
    rig.set(C::strum, 0.0f);
    rig.sink.log.clear();
    rig.key(50, true);
    CHECK(rig.sink.ons() == V{50, 53, 57, 60});
    rig.key(50, false);

    // Intervals above 24 are left out; disarming mid-capture takes nothing.
    rig.set(C::capture, 1.0f);
    rig.key(40, true);
    rig.key(52, true);
    rig.key(70, true); // 30 above 40
    rig.key(40, false);
    rig.key(52, false);
    rig.key(70, false);
    CHECK(rig.param(C::custom) == static_cast<float>(1u << 11));
    rig.set(C::capture, 1.0f);
    rig.key(40, true);
    rig.set(C::capture, 0.0f);
    rig.key(40, false);
    CHECK(rig.param(C::custom) == static_cast<float>(1u << 11));
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: 16 tracks x 4 strumming chorders changing while notes play don't allocate or lock",
          "[midi-fx][chorder][engine][realtime][rt-guard]")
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
                REQUIRE(engine.set_track_midi_fx(t, s, MidiFxType::chord));
                REQUIRE(engine.set_track_midi_fx_param(t, s, C::strum, 3.0f));
            }
        }
        for (int round = 0; round < 60; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                const std::size_t slot = k % 4;
                switch (k % 8) {
                case 0: (void)engine.set_track_midi_fx_param(t, slot, C::shape, static_cast<float>(k % 6)); break;
                case 1: (void)engine.set_track_midi_fx_param(t, slot, C::strum_sync, static_cast<float>(k % 5)); break;
                case 2: (void)engine.set_track_midi_fx_param(t, slot, C::capture, (round & 1) != 0 ? 1.0f : 0.0f); break;
                case 3: (void)engine.set_track_midi_fx_bypass(t, (round & 2) != 0); break;
                case 4: (void)engine.set_track_midi_fx_param(t, slot, C::inversion, static_cast<float>(k % 4)); break;
                case 5: (void)engine.set_track_midi_fx_on(t, slot, (round & 1) == 0); break;
                case 6: (void)engine.move_track_midi_fx(t, slot, slot == 3 ? -1 : 1); break;
                default: (void)engine.set_track_midi_fx_param(t, slot, C::voicing, static_cast<float>(k % 3)); break;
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

// ---- the played order (issue #289, ADR 0329, as built in ADR 0331) ----

namespace {

// Arms the capture and plays `keys` one frame apart, then lets them all go.
void capture(Rig& rig, std::initializer_list<std::uint8_t> keys)
{
    rig.set(C::capture, 1.0f);
    for (const std::uint8_t k : keys) {
        rig.key(k, true);
        ++rig.now;
    }
    for (const std::uint8_t k : keys) {
        rig.key(k, false);
    }
}

V sequence(std::uint32_t mask, std::uint32_t order_mask, std::uint32_t order, int inversion = 0,
           int voicing = C::voicing_close, int direction = C::dir_played, int shape = C::shape_custom)
{
    std::array<int, C::max_notes> out{};
    const std::size_t n = C::strum_sequence(shape, mask, inversion, voicing, direction, order_mask, order, out);
    return {out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n)};
}

constexpr std::uint32_t bit(int interval) { return 1u << (interval - 1); }
constexpr std::uint32_t maj = bit(4) | bit(7);

} // namespace

TEST_CASE("chorder: the order code is a Lehmer code of the 8 lowest notes' order", "[midi-fx][chorder]")
{
    const int up[] = {0, 4, 7};
    const int played[] = {4, 0, 7};
    const int down8[] = {12, 11, 9, 7, 5, 4, 2, 0};
    CHECK(C::encode_order(up, 3) == 0);
    CHECK(C::encode_order(played, 3) == 2); // ranks 1 0 2: digit 1 in the 2! place
    CHECK(C::encode_order(down8, 8) == C::order_count - 1);
    CHECK(C::direction_name(0) == std::string("UP"));
    CHECK(C::direction_name(1) == std::string("DOWN"));
    CHECK(C::direction_name(2) == std::string("PLAYED"));
    CHECK(C::defaults().values[C::order] == 0.0f);
    CHECK(C::defaults().values[C::order_mask] == 0.0f);
    // The code decodes back to the order.
    CHECK(sequence(maj, maj, 2) == V{4, 0, 7});
    CHECK(sequence(bit(2) | bit(4) | bit(5) | bit(7) | bit(9) | bit(11) | bit(12), bit(2) | bit(4) | bit(5) | bit(7) |
                                                                                    bit(9) | bit(11) | bit(12),
                   C::order_count - 1) == V{12, 11, 9, 7, 5, 4, 2, 0});
}

TEST_CASE("chorder: a capture played 64 60 67 strums 64 60 67, in ms and synced", "[midi-fx][chorder]")
{
    Rig rig;
    capture(rig, {64, 60, 67});
    CHECK(rig.sink.ons() == V{64, 60, 67}); // passed through as played
    CHECK(rig.sink.balanced());
    // Written back: the chord, CUSTOM, the order, PLAYED, capture off.
    CHECK(rig.param(C::custom) == static_cast<float>(maj));
    CHECK(rig.param(C::shape) == static_cast<float>(C::shape_custom));
    CHECK(rig.param(C::order) == 2.0f);
    CHECK(rig.param(C::order_mask) == static_cast<float>(maj));
    CHECK(rig.param(C::strum_dir) == static_cast<float>(C::dir_played));
    CHECK(rig.param(C::capture) == 0.0f);

    SECTION("10 ms")
    {
        rig.set(C::strum, 10.0f);
        rig.set(C::vel_tilt, 1.0f);
        rig.sink.log.clear();
        rig.now = 1000;
        rig.key(60, true, 0.8f);
        rig.run(5000);
        CHECK(rig.sink.ons() == V{64, 60, 67});
        REQUIRE(rig.sink.log.size() == 3);
        CHECK(rig.sink.log[0].at == 1000);
        CHECK(rig.sink.log[1].at == 1480);
        CHECK(rig.sink.log[2].at == 1960);
        // VEL TILT still by pitch: 60 softest, 67 loudest, whatever their turn.
        CHECK_THAT(rig.sink.log[0].note.velocity, WithinAbs(0.8, 1e-6));
        CHECK_THAT(rig.sink.log[1].note.velocity, WithinAbs(0.4, 1e-6));
        CHECK_THAT(rig.sink.log[2].note.velocity, WithinAbs(1.0, 1e-6));
        rig.key(60, false);
        CHECK(rig.sink.balanced());
    }
    SECTION("synced 1/16, on another key")
    {
        rig.set(C::strum_sync, 3.0f);
        rig.sink.log.clear();
        rig.now = 500;
        rig.key(62, true);
        rig.run(500 + 4 * beat);
        CHECK(rig.sink.ons() == V{66, 62, 69});
        REQUIRE(rig.sink.log.size() == 3);
        for (std::size_t i = 0; i < 3; ++i) {
            CHECK(rig.sink.log[i].at == 500 + 6000 * static_cast<std::int64_t>(i));
        }
        rig.key(62, false);
        CHECK(rig.sink.balanced());
    }
    SECTION("UP and DOWN still pick by pitch")
    {
        rig.set(C::strum, 10.0f);
        rig.set(C::strum_dir, 0.0f);
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        CHECK(rig.sink.ons() == V{60, 64, 67});
        rig.key(60, false);
        rig.set(C::strum_dir, 1.0f);
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        CHECK(rig.sink.ons() == V{67, 64, 60});
        rig.key(60, false);
        CHECK(rig.sink.balanced());
    }
}

TEST_CASE("chorder: PLAYED keeps each note's turn through inversion and voicing", "[midi-fx][chorder]")
{
    // Played 4, 0, 7: an inverted or dropped note moves but keeps its turn.
    CHECK(sequence(maj, maj, 2, 1) == V{4, 12, 7});
    CHECK(sequence(maj, maj, 2, 2) == V{16, 12, 7});
    CHECK(sequence(maj, maj, 2, 0, C::voicing_open) == V{16, 0, 7});
    CHECK(sequence(maj, maj, 2, 0, C::voicing_drop2) == V{-8, 0, 7});
    // Two notes on one pitch play once, at the first of their turns: played
    // 12, 7, 0; inverted, 0 lands on 12 (turns 0 and 2): 12 first.
    const int played[] = {12, 7, 0};
    const std::uint32_t code = C::encode_order(played, 3);
    const std::uint32_t m = bit(7) | bit(12);
    CHECK(sequence(m, m, code) == V{12, 7, 0});
    CHECK(sequence(m, m, code, 1) == V{12, 7});
    CHECK(sequence(m, m, code, 1, C::voicing_close, C::dir_up) == V{7, 12});

    Rig rig;
    capture(rig, {64, 60, 67});
    rig.set(C::inversion, 1.0f);
    rig.set(C::strum, 10.0f);
    rig.sink.log.clear();
    rig.key(60, true);
    rig.run(rig.now + 5000);
    CHECK(rig.sink.ons() == V{64, 72, 67});
    rig.key(60, false);
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: a captured chord of more than 8 notes", "[midi-fx][chorder]")
{
    // 10 notes played from the top down: the 8 lowest keep their order, the
    // 2 above them follow, ascending.
    Rig rig;
    capture(rig, {76, 74, 72, 71, 69, 67, 65, 64, 62, 60});
    CHECK(rig.param(C::order) == static_cast<float>(C::order_count - 1));
    rig.set(C::strum, 5.0f);
    rig.sink.log.clear();
    rig.key(60, true);
    rig.run(rig.now + 48000);
    CHECK(rig.sink.ons() == V{72, 71, 69, 67, 65, 64, 62, 60, 74, 76});
    rig.key(60, false);
    // The top played first: it is not among the 8 lowest, so it goes after.
    capture(rig, {76, 60, 62, 64, 65, 67, 69, 71, 72, 74});
    CHECK(rig.param(C::order) == 0.0f);
    rig.sink.log.clear();
    rig.key(60, true);
    rig.run(rig.now + 48000);
    CHECK(rig.sink.ons() == V{60, 62, 64, 65, 67, 69, 71, 72, 74, 76});
    rig.key(60, false);
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: a capture of simultaneous notes takes them lowest first", "[midi-fx][chorder]")
{
    Rig rig;
    rig.set(C::strum, 10.0f);
    SECTION("all on one frame")
    {
        rig.set(C::capture, 1.0f);
        rig.key(67, true);
        rig.key(60, true);
        rig.key(64, true);
        rig.key(67, false);
        rig.key(60, false);
        rig.key(64, false);
        CHECK(rig.param(C::order) == 0.0f);
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        CHECK(rig.sink.ons() == V{60, 64, 67});
    }
    SECTION("the second frame's two keys, lowest first")
    {
        rig.set(C::capture, 1.0f);
        rig.key(67, true);
        rig.now += 10;
        rig.key(64, true);
        rig.key(60, true);
        rig.key(67, false);
        rig.key(60, false);
        rig.key(64, false);
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        CHECK(rig.sink.ons() == V{67, 60, 64});
    }
    SECTION("a key played again keeps its first place")
    {
        rig.set(C::capture, 1.0f);
        rig.key(64, true);
        rig.now += 10;
        rig.key(60, true);
        rig.now += 10;
        rig.key(64, false);
        rig.key(67, true);
        rig.now += 10;
        rig.key(64, true);
        rig.key(60, false);
        rig.key(64, false);
        rig.key(67, false);
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        CHECK(rig.sink.ons() == V{64, 60, 67});
    }
    rig.key(60, false);
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: an interval added by hand after a capture plays after the captured ones", "[midi-fx][chorder]")
{
    Rig rig;
    capture(rig, {64, 60, 67});
    rig.set(C::strum, 10.0f);
    const auto strum = [&rig] {
        rig.sink.log.clear();
        rig.key(60, true);
        rig.run(rig.now + 5000);
        rig.key(60, false);
        return rig.sink.ons();
    };
    rig.set(C::custom, static_cast<float>(maj | bit(2) | bit(11)));
    CHECK(strum() == V{64, 60, 67, 62, 71}); // the added ones last, ascending
    rig.set(C::custom, static_cast<float>(bit(7) | bit(2))); // 4 removed: the rest keep their order
    CHECK(strum() == V{60, 67, 62});
    CHECK(sequence(bit(7) | bit(2), maj, 2) == V{0, 7, 2});
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: with no order (an old set) or another shape, PLAYED plays as UP", "[midi-fx][chorder]")
{
    const std::uint32_t m = bit(4) | bit(7) | bit(10) | bit(14);
    for (int inv = 0; inv < 4; ++inv) {
        for (int voicing = 0; voicing < C::voicing_count; ++voicing) {
            CHECK(sequence(m, 0, 0, inv, voicing) == sequence(m, 0, 0, inv, voicing, C::dir_up));
            CHECK(sequence(m, 0, 77, inv, voicing) == sequence(m, 0, 0, inv, voicing, C::dir_up));
            for (int shape = 0; shape < C::shape_custom; ++shape) {
                CHECK(sequence(m, maj, 2, inv, voicing, C::dir_played, shape) ==
                      sequence(m, maj, 2, inv, voicing, C::dir_up, shape));
            }
        }
    }
    // A set saved before #289: CUSTOM, no order; PLAYED picked by hand.
    Rig rig({{C::shape, static_cast<float>(C::shape_custom)}, {C::custom, static_cast<float>(m)},
             {C::strum_dir, 2.0f}, {C::strum, 10.0f}, {C::inversion, 1.0f}});
    rig.key(60, true);
    rig.run(5000);
    CHECK(rig.sink.ons() == V{64, 67, 70, 72, 74});
    rig.key(60, false);
    CHECK(rig.sink.balanced());
}

TEST_CASE("chorder: capturing and strumming PLAYED don't allocate or lock",
          "[midi-fx][chorder][engine][realtime][rt-guard]")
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
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::chord));
            REQUIRE(engine.set_track_midi_fx_param(t, 0, C::strum, 3.0f));
        }
        const auto render = [&engine](int blocks) {
            std::vector<float> left(128);
            std::vector<float> right(128);
            for (int b = 0; b < blocks; ++b) {
                float* outputs[] = {left.data(), right.data()};
                engine.render(outputs, 2, 128);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        };
        for (int round = 0; round < 20; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                REQUIRE(engine.set_track_midi_fx_param(t, 0, C::capture, 1.0f));
            }
            render(1);
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                for (int i = 0; i < 10; ++i) { // 10 keys, in an order of their own per round and track
                    const auto pitch = static_cast<std::uint8_t>(50 + (i * 7 + round + static_cast<int>(t)) % 20);
                    const auto at = static_cast<std::uint32_t>(i * 11);
                    REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.8f, at, t8)));
                    REQUIRE(engine.push_command(Command::make_note_off(pitch, 200 + at, t8)));
                }
            }
            render(4);
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                REQUIRE(engine.set_track_midi_fx_param(t, 0, C::inversion, static_cast<float>(round % 3)));
                REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 5, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(60, 400, t8)));
            }
            render(8);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
        CHECK(engine.track_midi_fx(0).slots[0].params.values[C::strum_dir] == static_cast<float>(C::dir_played));
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
