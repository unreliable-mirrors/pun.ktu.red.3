// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Synced lengths as modulation targets (issue #300, ADR 0345, 0346): the
// LFO's division, STEP's length and RANDOM's division. The sum moves along
// the list and rounds to an entry; a modulated change waits for the next grid
// line of the shorter of the two lengths, and from there the modulator is
// where an unmodulated one at that length is.
//
// Most cases drive the matrix directly: M1, a MACRO that jumps, on M2's
// length; M2 on track 0's Level, 0..1, so the sub-block's sum is its value.
// At 120 BPM and 48 kHz a beat is 24000 frames: 750 sub-blocks.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t beat_subs = 750;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

ModulatorSettings macro(float value)
{
    ModulatorSettings s = default_modulator_settings(ModType::macro);
    s.values[at(MacroSetting::value)] = value;
    s.values[at(MacroSetting::smoothing_ms)] = 0.0f;
    return s;
}

// The three types with a length, every step value and cycle position apart.
ModulatorSettings with_length(ModType type, std::size_t length, LfoFeel feel = LfoFeel::straight)
{
    ModulatorSettings s = default_modulator_settings(type);
    if (const std::size_t i = modulator_length_setting(type); i < mod_setting_count) { // GCC sees the bound
        s.values[i] = static_cast<float>(length);
    }
    if (type == ModType::lfo) {
        s.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::saw);
        s.values[at(LfoSetting::feel)] = static_cast<float>(feel);
    }
    if (type == ModType::step) {
        s.values[at(StepSetting::feel)] = static_cast<float>(feel);
        for (std::size_t i = 0; i < step_max_count; ++i) {
            s.values[step_value_setting(i)] = static_cast<float>((i * 7) % 16 + 1) / 17.0f;
        }
    }
    return s;
}

std::size_t entries(ModType type)
{
    return type == ModType::lfo ? lfo_division_count : type == ModType::step ? step_length_count : random_division_count;
}

ModAssignment on_length(std::uint8_t from, std::uint8_t to, ModType type, float depth)
{
    ModAssignment a;
    a.modulator = from;
    a.target = modulator_setting_address(to, modulator_length_setting(type));
    a.to = depth;
    return a;
}

ModAssignment on_level(std::uint8_t from, float depth = 1.0f)
{
    ModAssignment a;
    a.modulator = from;
    a.target = channel_address(0, ChannelParam::level);
    a.to = depth;
    return a;
}

ModRequest set_request(std::uint8_t m, const ModulatorSettings& s)
{
    ModRequest r;
    r.op = ModOp::set_modulator;
    r.modulator = m;
    r.settings = s;
    return r;
}

ModRequest assign_request(const ModAssignment& a, ModOp op = ModOp::assign)
{
    ModRequest r;
    r.op = op;
    r.modulator = a.modulator;
    r.assignment = a;
    return r;
}

struct Rig {
    ModMatrix matrix;
    ModBank bank;
    ModParamIndex index{2};
    std::uint32_t beats_per_bar = 4;
    double new_meter = -1.0; // 3/4 from this beat on
    std::int64_t frame = 0;
    std::vector<float> level; // each sub-block's
    std::vector<int> length;  // M2's length playing at the end of each block

    Rig() { matrix.init(2); }
    Rig(const ModulatorSettings& m2, float depth, std::uint32_t meter = 4) : Rig()
    {
        beats_per_bar = meter;
        add(set_request(0, macro(0.0f)));
        add(set_request(1, m2));
        if (depth != 0.0f) {
            add(assign_request(on_length(0, 1, m2.type, depth)));
        }
        add(assign_request(on_level(1)));
        start();
    }

    void add(const ModRequest& r) { REQUIRE(bank.apply(r, index) == ModResult::ok); }
    void start() { matrix.prepare(rate, 512, bank); }
    void setting(std::uint8_t m, std::size_t s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = m;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }
    void turn(float v) { setting(0, at(MacroSetting::value), v); } // M1
    void note() { matrix.note(ModNote{0, 60, 1.0f, true}, 0); }

    // `before(k)`: at the first frame of each block, k being its sub-block
    // (from the rig's start).
    void run(std::size_t subs, const std::function<void(std::size_t)>& before = {},
             const std::vector<std::uint32_t>& sizes = {32})
    {
        const std::size_t dense = matrix.index().channel(0, ChannelParam::level);
        const std::int64_t end = frame + static_cast<std::int64_t>(subs) * 32;
        for (std::size_t b = 0; frame < end; ++b) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[b % sizes.size()], end - frame));
            GridState g;
            g.beat_position = static_cast<double>(frame) / 24000.0;
            g.beats_per_bar = beats_per_bar;
            if (new_meter >= 0.0 && g.beat_position >= new_meter) {
                g.beats_per_bar = 3;
                g.meter_beat = static_cast<std::int64_t>(new_meter);
            }
            g.next_beats_per_bar = g.beats_per_bar;
            matrix.begin_block(frames, 0);
            matrix.set_time(0, g);
            if (before) {
                before(static_cast<std::size_t>(frame / 32));
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(dense);
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                level.push_back(o != nullptr ? o[k] : 0.0f);
            }
            length.push_back(matrix.length_index(1));
            matrix.end_block();
            frame += frames;
        }
    }
};

// `s` alone, unmodulated.
std::vector<float> lone(const ModulatorSettings& s, std::size_t subs, std::uint32_t meter = 4)
{
    Rig rig(s, 0.0f, meter);
    rig.run(subs);
    return rig.level;
}

// The sub-blocks in from..to where the two differ.
std::size_t apart(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to)
{
    std::size_t n = 0;
    for (std::size_t k = from; k < to; ++k) {
        n += std::abs(a[k] - b[k]) > 1e-6f ? 1u : 0u;
    }
    return n;
}

// The first sub-block from `from` on where M2 plays `index` (blocks of 32).
std::size_t lands(const std::vector<int>& length, std::size_t from, std::size_t index)
{
    const auto it = std::find(length.begin() + static_cast<std::ptrdiff_t>(from), length.end(), static_cast<int>(index));
    return static_cast<std::size_t>(it - length.begin());
}

constexpr ModType types[] = {ModType::lfo, ModType::step, ModType::random};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> dc_instrument()
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 96000), 60, pun::test::instant_envelope(), 0.0, 1.0f);
}

std::vector<float> render(Engine& engine, std::size_t blocks)
{
    std::vector<float> out;
    std::vector<float> l(128);
    std::vector<float> r(128);
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[] = {l.data(), r.data()};
        engine.render(nullptr, 0, outputs, 2, 128);
        out.insert(out.end(), l.begin(), l.end());
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

} // namespace

TEST_CASE("modulation lengths: a MACRO steps through every entry, rounded to the nearest, up to the ends",
          "[modulation][lengths]")
{
    for (const ModType type : types) {
        const std::size_t setting = modulator_length_setting(type);
        const std::size_t last = entries(type) - 1;
        const auto top = static_cast<float>(last);
        const ModParamSpec* spec = modulator_setting_mod_spec(type, setting);
        REQUIRE(spec != nullptr);
        CHECK(spec->min == 0.0f);
        CHECK(spec->max == top);
        CHECK(modulator_setting_effective(type, setting, 1.0f, 0.45f / top) == 1.0f);
        CHECK(modulator_setting_effective(type, setting, 1.0f, 0.55f / top) == 2.0f);
        CHECK(modulator_setting_effective(type, setting, 2.0f, -0.45f / top) == 2.0f);
        CHECK(modulator_setting_effective(type, setting, 2.0f, -0.55f / top) == 1.0f);
        CHECK(modulator_setting_effective(type, setting, 1.0f, 1.0f) == top);
        CHECK(modulator_setting_effective(type, setting, 1.0f, -1.0f) == 0.0f);

        Rig rig(with_length(type, 0), 1.0f);
        for (std::size_t i = 0; i <= 2 * last; ++i) { // up, then down
            const std::size_t entry = i <= last ? i : 2 * last - i;
            rig.turn(static_cast<float>(entry) / top);
            rig.run(16 * beat_subs + 2, {}, {512}); // at most the 4 bars of 4 -> 8 bars
            CHECK(rig.matrix.length_index(1) == static_cast<int>(entry));
            CHECK(rig.matrix.effective_setting(1, setting) == static_cast<float>(entry));
            CHECK(rig.matrix.bank().modulator(1).values[setting] == 0.0f); // the player's
        }
    }
    CHECK(modulator_length_setting(ModType::env) == mod_setting_count);
    CHECK(modulator_length_setting(ModType::none) == mod_setting_count);
}

TEST_CASE("modulation lengths: a change lands on the next line of the shorter length, in phase from there",
          "[modulation][lengths]")
{
    struct Case {
        ModType type;
        std::size_t from;
        std::size_t to;
        LfoFeel feel;
        std::uint32_t meter;
        double line; // the beat, after a change at beat 0.3
    };
    const auto s = LfoFeel::straight;
    const auto t = LfoFeel::triplet;
    const auto d = LfoFeel::dotted;
    const std::vector<Case> cases{
        {ModType::lfo, 3, 1, s, 4, 0.5},       // 1/4 -> 1/16
        {ModType::lfo, 1, 3, s, 4, 0.5},       // 1/16 -> 1/4
        {ModType::lfo, 5, 6, s, 4, 4.0},       // 1 bar -> 2 bars
        {ModType::lfo, 3, 2, t, 4, 1.0 / 3.0}, // 1/4T -> 1/8T
        {ModType::lfo, 4, 3, t, 4, 2.0 / 3.0}, // 1/2T -> 1/4T
        {ModType::lfo, 3, 1, d, 4, 0.375},     // 1/4D -> 1/16D
        {ModType::lfo, 5, 4, s, 3, 2.0},       // a 3/4 bar -> 1/2
        {ModType::lfo, 6, 5, s, 3, 3.0},       // 2 bars -> 1 bar of 3/4
        {ModType::step, 2, 0, s, 4, 0.5},
        {ModType::step, 0, 2, s, 4, 0.5},
        {ModType::step, 2, 3, t, 4, 2.0 / 3.0},
        {ModType::step, 0, 2, d, 4, 0.375},
        {ModType::step, 4, 3, s, 3, 2.0},
        {ModType::step, 3, 4, s, 3, 2.0},
        {ModType::random, 2, 0, s, 4, 0.5},
        {ModType::random, 0, 2, s, 4, 0.5},
        {ModType::random, 4, 3, s, 3, 2.0},
        {ModType::random, 3, 4, s, 3, 2.0},
    };
    const std::size_t subs = 14 * beat_subs;
    for (const Case& c : cases) {
        CAPTURE(static_cast<int>(c.type), c.from, c.to, static_cast<int>(c.feel), c.meter);
        const auto line = static_cast<std::size_t>(std::ceil(c.line * static_cast<double>(beat_subs) - 1e-6));
        const float depth =
            (static_cast<float>(c.to) - static_cast<float>(c.from)) / static_cast<float>(entries(c.type) - 1);
        Rig rig(with_length(c.type, c.from, c.feel), depth, c.meter);
        rig.run(subs, [&](std::size_t k) {
            if (k == 225) {
                rig.turn(1.0f);
            }
        });
        CHECK(lands(rig.length, 0, c.to) == line);
        CHECK(apart(rig.level, lone(with_length(c.type, c.from, c.feel), subs, c.meter), 0, line) == 0);
        CHECK(apart(rig.level, lone(with_length(c.type, c.to, c.feel), subs, c.meter), line, subs) == 0);
    }
}

TEST_CASE("modulation lengths: a modulator that steps on the line changes the length on that line",
          "[modulation][lengths]")
{
    // The sum is heard a sub-block late (ADR 0145); the line still counts.
    // A sub-block later it has passed: the next one.
    for (const std::size_t late : {std::size_t{0}, std::size_t{1}}) {
        Rig rig(with_length(ModType::lfo, 4), -0.25f); // 1/2 -> 1/8
        rig.run(3 * beat_subs, [&](std::size_t k) {
            if (k == beat_subs + late) {
                rig.turn(1.0f);
            }
        });
        CHECK(lands(rig.length, 0, 2) == (late == 0 ? beat_subs + 1 : beat_subs + beat_subs / 2));
    }

    // A STEP of 1/4s picks the LFO's length on every beat: 1/4, 1/16, 1/8, 1/2.
    ModulatorSettings picker = with_length(ModType::step, 2);
    picker.values[at(StepSetting::count)] = static_cast<float>(StepCount::four);
    const std::size_t picks[] = {3, 1, 2, 4};
    for (std::size_t i = 0; i < 4; ++i) {
        picker.values[step_value_setting(i)] = static_cast<float>(picks[i]) / 8.0f;
    }
    Rig rig(with_length(ModType::lfo, 0), 1.0f);
    rig.matrix.apply(set_request(0, picker));
    rig.run(8 * beat_subs);
    for (std::size_t b = 0; b < 8; ++b) {
        const std::size_t k = b * beat_subs;
        CHECK(rig.length[k + 1] == static_cast<int>(picks[b % 4]));
        CHECK(apart(rig.level, lone(with_length(ModType::lfo, picks[b % 4]), 8 * beat_subs), k + 1, k + beat_subs) == 0);
    }

    // With a glide, STEP's starts at the line's frame: 1/8 -> 1/16 on beat 1,
    // step 3 turning into step 5 a sub-block into the glide.
    ModulatorSettings s = with_length(ModType::step, 1);
    s.values[at(StepSetting::glide_ms)] = 10.0f; // 480 frames
    Rig glide(s, -0.25f);
    glide.run(beat_subs + 100, [&](std::size_t k) {
        if (k == beat_subs) {
            glide.turn(1.0f);
        }
    });
    const double from = s.values[step_value_setting(1)];
    const double to = s.values[step_value_setting(4)];
    for (std::size_t i = 1; i < 20; ++i) {
        CHECK(glide.level[beat_subs + i] ==
              Approx(from + (to - from) * std::min(1.0, 32.0 * static_cast<double>(i) / 480.0)).margin(1e-6));
    }
}

TEST_CASE("modulation lengths: STEP and RANDOM glide from the line's frame", "[modulation][lengths]")
{
    // 1/4D -> 1/16D at beat 0.375: frame 9000, 24 frames before sub-block 282.
    ModulatorSettings s = with_length(ModType::step, 2, LfoFeel::dotted);
    s.values[at(StepSetting::glide_ms)] = 5.0f; // 240 frames
    Rig rig(s, -0.5f);
    rig.run(300, [&](std::size_t k) {
        if (k == 100) {
            rig.turn(1.0f);
        }
    });
    const double from = s.values[step_value_setting(0)];
    const double to = s.values[step_value_setting(1)];
    CHECK(rig.level[281] == static_cast<float>(from));
    for (std::size_t k = 282; k < 300; ++k) {
        const double t = 24.0 + 32.0 * static_cast<double>(k - 282);
        CHECK(rig.level[k] == Approx(from + (to - from) * std::min(1.0, t / 240.0)).margin(1e-6));
    }

    // RANDOM, 1/16 -> 1/4 on beat 1.5 (inside the 1/4): from the line to the 1/4's value.
    ModulatorSettings r = with_length(ModType::random, 0);
    r.values[at(RandomSetting::smoothing_ms)] = 5.0f;
    Rig random(r, 0.5f);
    random.run(1300, [&](std::size_t k) {
        if (k == 1000) {
            random.turn(1.0f);
        }
    });
    const double was = random_value(0, 1, 5);
    const double is = random_value(0, 1, 1);
    for (std::size_t k = 1125; k < 1300; ++k) {
        const double t = 32.0 * static_cast<double>(k - 1125);
        CHECK(random.level[k] == Approx(was + (is - was) * std::min(1.0, t / 240.0)).margin(1e-6));
    }
}

TEST_CASE("modulation lengths: the latest value wins; a sweep there and back ends in phase", "[modulation][lengths]")
{
    const std::size_t subs = 20 * beat_subs;
    for (const ModType type : types) {
        const ModulatorSettings s = with_length(type, 2);
        const auto one = 1.0f / static_cast<float>(entries(type) - 1);
        const std::vector<float> still = lone(s, subs);

        Rig sweep(s, 1.0f);
        sweep.run(subs, [&](std::size_t k) {
            if (k < 10 * beat_subs && k % 37 == 0) { // up and down, 0..4 entries
                const std::size_t x = (k / 37) % 8;
                sweep.turn(one * static_cast<float>(x < 4 ? x : 8 - x));
            } else if (k == 10 * beat_subs + 10) {
                sweep.turn(0.0f);
            }
        });
        CHECK(apart(sweep.level, still, 0, 10 * beat_subs) > 100);
        CHECK(apart(sweep.level, still, 14 * beat_subs, subs) == 0);

        // Away and back before the line: nothing happened.
        Rig back(s, 1.0f);
        back.run(3 * beat_subs, [&](std::size_t k) {
            if (k == 100) {
                back.turn(one);
            } else if (k == 200) {
                back.turn(0.0f);
            }
        });
        CHECK(apart(back.level, still, 0, 3 * beat_subs) == 0);

        // Two changes before the line: only the second plays.
        Rig latest(s, 1.0f);
        latest.run(3 * beat_subs, [&](std::size_t k) {
            if (k == 100) {
                latest.turn(2.0f * one);
            } else if (k == 200) {
                latest.turn(one);
            }
        });
        CHECK(std::count(latest.length.begin(), latest.length.end(), 4) == 0);
        CHECK(latest.length.back() == 3);
    }
}

TEST_CASE("modulation lengths: after a NOTE or SCENE retrigger the lines count from it", "[modulation][lengths]")
{
    for (const bool scene : {false, true}) {
        for (const ModType type : {ModType::lfo, ModType::step}) {
            if (!scene && type == ModType::step) {
                continue; // STEP has no NOTE
            }
            CAPTURE(scene, static_cast<int>(type));
            const auto settings = [&](std::size_t length) {
                ModulatorSettings s = with_length(type, length);
                if (type == ModType::lfo) {
                    s.values[at(LfoSetting::retrigger)] =
                        static_cast<float>(scene ? LfoRetrigger::scene : LfoRetrigger::note);
                } else {
                    s.values[at(StepSetting::retrigger)] = static_cast<float>(StepRetrigger::scene);
                }
                return s;
            };
            const auto trigger = [&](Rig& rig) {
                if (scene) {
                    rig.matrix.scene_launch(0);
                } else {
                    rig.note();
                }
            };
            const std::size_t fast = type == ModType::lfo ? 1 : 0; // 1/16
            const std::size_t slow = type == ModType::lfo ? 4 : 3; // 1/2
            const float depth =
                (static_cast<float>(fast) - static_cast<float>(slow)) / static_cast<float>(entries(type) - 1);
            Rig ref(settings(fast), 0.0f);
            ref.run(2000, [&](std::size_t k) {
                if (k == 100) {
                    trigger(ref);
                }
            });
            Rig after(settings(slow), depth); // a 1/16 from the retrigger at 100: 187.5 sub-blocks
            after.run(2000, [&](std::size_t k) {
                if (k == 100) {
                    trigger(after);
                } else if (k == 150) {
                    after.turn(1.0f);
                }
            });
            CHECK(lands(after.length, 0, fast) == 288);
            CHECK(apart(after.level, ref.level, 288, 2000) == 0);

            // The retrigger is itself a line: one waiting lands there, and so
            // does one the same event makes.
            for (const std::size_t change : {std::size_t{50}, std::size_t{100}}) {
                Rig on(settings(slow), depth);
                on.run(2000, [&](std::size_t k) {
                    if (k == change) {
                        on.turn(1.0f);
                    }
                    if (k == 100) {
                        trigger(on);
                    }
                });
                const std::size_t line = change == 100 ? 101 : 100;
                CHECK(lands(on.length, 0, fast) == line);
                CHECK(apart(on.level, ref.level, line, 2000) == 0);
            }
        }
    }
}

TEST_CASE("modulation lengths: a new meter's bar line is a line", "[modulation][lengths][meter]")
{
    // 2 bars -> 4 bars would wait for beat 8; 3/4 starts at beat 4.
    Rig rig(with_length(ModType::lfo, 6), 0.125f);
    rig.new_meter = 4.0;
    rig.run(5 * beat_subs, [&](std::size_t k) {
        if (k == 225) {
            rig.turn(1.0f);
        }
    });
    CHECK(lands(rig.length, 0, 7) == 4 * beat_subs);
    CHECK(rig.level[4 * beat_subs] == 0.0f);
    CHECK(rig.level[4 * beat_subs + 375] == Approx(0.5 / 12.0).margin(1e-6));
}

TEST_CASE("modulation lengths: at once where no grid counts; each LFO rate only in its mode", "[modulation][lengths]")
{
    ModulatorSettings hz = with_length(ModType::lfo, 8);
    hz.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    ModulatorSettings note = with_length(ModType::random, 4);
    note.values[at(RandomSetting::trigger)] = static_cast<float>(RandomTrigger::note);
    for (const ModulatorSettings& s : {hz, note}) {
        const auto play = [](Rig& rig) {
            rig.run(400, [&](std::size_t k) {
                if (k == 50) {
                    rig.note();
                } else if (k == 100) {
                    rig.turn(1.0f);
                }
            });
        };
        Rig moved(s, -1.0f);
        Rig still(s, 0.0f);
        play(moved);
        play(still);
        CHECK(lands(moved.length, 0, 0) == 101);
        CHECK(moved.level == still.level); // and nothing is heard of it
    }

    // The FREE Rate's assignment does nothing to a synced LFO.
    const ModulatorSettings synced = with_length(ModType::lfo, 3);
    Rig rig(synced, 0.0f);
    ModAssignment a = on_length(0, 1, ModType::lfo, 1.0f);
    a.target = modulator_setting_address(1, at(LfoSetting::free_hz));
    rig.matrix.apply(assign_request(a));
    rig.turn(1.0f);
    rig.run(1000);
    CHECK(rig.level == lone(synced, 1000));
}

TEST_CASE("modulation lengths: the player's own change is as without modulation, also under it", "[modulation][lengths]")
{
    for (const ModType type : types) {
        CAPTURE(static_cast<int>(type));
        const std::size_t setting = modulator_length_setting(type);
        const auto one = 1.0f / static_cast<float>(entries(type) - 1);
        const auto settings = [&](std::size_t length) {
            ModulatorSettings s = with_length(type, length);
            if (type == ModType::step) {
                s.values[at(StepSetting::glide_ms)] = 20.0f;
            } else if (type == ModType::random) {
                s.values[at(RandomSetting::smoothing_ms)] = 20.0f;
            }
            return s;
        };
        // One entry up by the MACRO from the start; the player's 0 -> 2 is 1 -> 3.
        Rig rig(settings(0), one);
        Rig ref(settings(1), 0.0f);
        rig.turn(1.0f);
        rig.run(3000, [&](std::size_t k) {
            if (k == 1000) {
                rig.setting(1, setting, 2.0f);
            }
        });
        ref.run(3000, [&](std::size_t k) {
            if (k == 1000) {
                ref.setting(1, setting, 3.0f);
            }
        });
        CHECK(lands(rig.length, 500, 3) == 1000); // at once
        CHECK(apart(rig.level, ref.level, 500, 3000) == 0);

        // With a modulated change waiting: another setting leaves it waiting,
        // the length itself takes effect at once, with the sum.
        Rig wait(settings(2), one);
        wait.run(40, [&](std::size_t k) {
            if (k == 10) {
                wait.turn(1.0f);
            } else if (k == 20) {
                wait.setting(1, at(GateSetting::low), 0.2f);
            } else if (k == 30) {
                wait.setting(1, setting, 0.0f);
            }
        });
        CHECK(wait.length[29] == 2);
        CHECK(wait.length[30] == 1);
        CHECK(wait.length[39] == 1);
    }
}

TEST_CASE("modulation lengths: an assignment removed goes back to the player's length, on the line",
          "[modulation][lengths]")
{
    for (const ModType type : types) {
        const ModulatorSettings s = with_length(type, 2);
        const float depth = -2.0f / static_cast<float>(entries(type) - 1);
        Rig rig(s, depth);
        rig.turn(1.0f);
        rig.run(4 * beat_subs, [&](std::size_t k) {
            if (k == 800) {
                rig.matrix.apply(assign_request(on_length(0, 1, type, depth), ModOp::remove));
            }
        });
        CHECK(rig.length[799] == 0);
        const std::size_t line = type == ModType::lfo ? 844 : 938; // the next 1/32, 1/16
        CHECK(lands(rig.length, 800, 2) == line);
        CHECK(apart(rig.level, lone(s, 4 * beat_subs), line, 4 * beat_subs) == 0);
    }
}

TEST_CASE("modulation lengths: the same at any block size (whole sub-blocks)", "[modulation][lengths]")
{
    const auto run = [](const std::vector<std::uint32_t>& sizes) {
        Rig rig;
        ModulatorSettings sweep = with_length(ModType::lfo, 3);
        sweep.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::sine);
        sweep.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
        sweep.values[at(LfoSetting::free_hz)] = 1.7f;
        rig.add(set_request(0, sweep));
        for (std::uint8_t i = 0; i < 3; ++i) {
            const auto m = static_cast<std::uint8_t>(i + 1);
            rig.add(set_request(m, with_length(types[i], 0, LfoFeel::triplet)));
            rig.add(assign_request(on_length(0, m, types[i], 1.0f)));
            rig.add(assign_request(on_level(m, 0.3f)));
        }
        rig.start();
        rig.run(16 * beat_subs, {}, sizes);
        return rig.level;
    };
    const std::vector<float> a = run({512});
    const std::vector<float> b = run({32});
    const std::vector<float> c = run({32, 96, 256, 160});
    REQUIRE(a.size() == 16 * beat_subs);
    CHECK(apart(a, b, 0, a.size()) == 0);
    CHECK(apart(a, c, 0, a.size()) == 0);
}

TEST_CASE("modulation lengths: through the engine: the readout, a set, and bit for bit when nothing moves",
          "[modulation][lengths][engine]")
{
    const auto make = [](float value, bool assigned) {
        auto e = std::make_unique<Engine>(manual_config());
        for (std::uint8_t i = 0; i < 3; ++i) {
            REQUIRE(e->set_modulator(i, with_length(types[i], 2)) == ModResult::ok);
            REQUIRE(e->assign_modulation(on_level(i, -0.2f)) == ModResult::ok);
        }
        REQUIRE(e->set_modulator(3, macro(value)) == ModResult::ok);
        for (std::uint8_t i = 0; assigned && i < 3; ++i) {
            REQUIRE(e->assign_modulation(on_length(3, i, types[i], -1.0f)) == ModResult::ok);
        }
        e->prepare(rate, 128);
        e->publish(0, dc_instrument());
        REQUIRE(e->push_command(Command::make_note_on(60, 1.0f)));
        return e;
    };
    auto plain = make(0.0f, false);
    auto zero = make(0.0f, true);
    auto moved = make(1.0f, true);
    const std::vector<float> a = render(*plain, 600);
    CHECK(a == render(*zero, 600));
    CHECK(a != render(*moved, 600));
    const ModReadout& r = moved->mod_readout();
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(r.modulators[i].length == 0);
    }
    CHECK(r.modulators[3].length == -1);
    CHECK(zero->mod_readout().modulators[1].length == 2);

    const SetState s = moved->capture_set();
    CHECK(s.modulators.assignments.size() == 6);
    Engine fresh(manual_config());
    fresh.prepare(rate, 128);
    REQUIRE(fresh.restore_set(s));
    CHECK(fresh.capture_set().modulators == s.modulators);
    (void)render(fresh, 600);
    CHECK(fresh.mod_readout().modulators[0].length == 0);
}

TEST_CASE("modulation lengths: modulated lengths while rendering do not allocate or lock",
          "[modulation][lengths][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument());
        ModulatorSettings sweep = with_length(ModType::lfo, 0);
        sweep.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
        sweep.values[at(LfoSetting::free_hz)] = 9.0f;
        REQUIRE(engine.set_modulator(3, sweep) == ModResult::ok);
        for (std::uint8_t i = 0; i < 3; ++i) {
            REQUIRE(engine.set_modulator(i, with_length(types[i], 0)) == ModResult::ok);
            REQUIRE(engine.assign_modulation(on_level(i, 0.1f)) == ModResult::ok);
            REQUIRE(engine.assign_modulation(on_length(3, i, types[i], 1.0f)) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 300; ++round) {
            const auto m = static_cast<std::size_t>(round % 3);
            if (round % 7 == 0) {
                REQUIRE(engine.set_modulator_setting(m, modulator_length_setting(types[m]),
                                                     static_cast<float>(round % 4)) == ModResult::ok);
            }
            if (round == 200) {
                (void)engine.remove_modulation(3, modulator_setting_address(0, at(LfoSetting::division)), false);
            }
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
    }
}
