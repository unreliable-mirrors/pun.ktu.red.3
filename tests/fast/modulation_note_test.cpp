// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The NOTE modulator (issue #111, ADR 0064, 0139): the velocity, pitch (with
// the track's pitch bend), note number or channel pressure of a track's
// notes after its MIDI FX, mapped over a low-high window (0..127 units) to
// 0..1, with a linear glide of fixed time, and HOLD or FALL after the last
// note-off. The latest held note wins. A modulator's value in a sub-block is
// its value at the sub-block's first frame.
//
// Most cases drive the matrix directly: M1 on track 0's Level, UNI at depth
// 1, so the sub-block's sum is the modulator's value. Times are whole frames
// at 48 kHz (100 ms = 4800 frames).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

void set(ModulatorSettings& s, NoteSetting setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

ModulatorSettings note_mod(NoteSource source, float low = 0.0f, float high = 127.0f, float glide_ms = 0.0f,
                           NoteRelease release = NoteRelease::hold)
{
    ModulatorSettings s = default_modulator_settings(ModType::note);
    set(s, NoteSetting::source, static_cast<float>(source));
    set(s, NoteSetting::low, low);
    set(s, NoteSetting::high, high);
    set(s, NoteSetting::glide_ms, glide_ms);
    set(s, NoteSetting::release, static_cast<float>(release));
    return s;
}

enum class Kind { note, pressure, bend };

struct At {
    std::int64_t frame = 0; // absolute
    Kind kind = Kind::note;
    std::uint32_t track = 0;
    std::uint8_t pitch = 60;
    float value = 1.0f; // velocity, pressure or bend
    bool on = true;
};

At on(std::int64_t frame, std::uint8_t pitch, float velocity = 1.0f, std::uint32_t track = 0)
{
    return At{frame, Kind::note, track, pitch, velocity, true};
}

At off(std::int64_t frame, std::uint8_t pitch, std::uint32_t track = 0)
{
    return At{frame, Kind::note, track, pitch, 0.0f, false};
}

At pressure(std::int64_t frame, float value, std::uint32_t track = 0)
{
    return At{frame, Kind::pressure, track, 0, value, false};
}

At bend(std::int64_t frame, float value, std::uint32_t track = 0)
{
    return At{frame, Kind::bend, track, 0, value, false};
}

// The matrix with M1 on track 0's Level, UNI at depth 1.
struct Rig {
    ModMatrix matrix;
    std::size_t level = 0;
    std::int64_t frame = 0; // absolute frame of the next block

    explicit Rig(const ModulatorSettings& m1)
    {
        matrix.init(2);
        ModBank bank;
        const ModParamIndex index(2);
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = 0;
        r.settings = m1;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
        ModRequest a;
        a.op = ModOp::assign;
        a.modulator = 0;
        a.assignment.target = channel_address(0, ChannelParam::level);
        a.assignment.from = 0.0f;
        a.assignment.to = 1.0f;
        REQUIRE(bank.apply(a, index) == ModResult::ok);
        matrix.prepare(rate, 512, bank);
        level = matrix.index().channel(0, ChannelParam::level);
    }

    void setting(NoteSetting s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = 0;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }

    // Renders `total` frames in blocks of `sizes` (cycled), the events at
    // their frames; each sub-block's (first frame, value).
    std::vector<std::pair<std::int64_t, float>> run(std::int64_t total, std::vector<std::uint32_t> sizes,
                                                    const std::vector<At>& events = {})
    {
        std::vector<std::pair<std::int64_t, float>> out;
        const std::int64_t end = frame + total;
        std::size_t next = 0;
        for (std::size_t b = 0; frame < end; ++b) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[b % sizes.size()], end - frame));
            matrix.begin_block(frames, 0);
            while (next < events.size() && events[next].frame < frame + frames) {
                const At& e = events[next++];
                const auto at = static_cast<std::uint32_t>(e.frame - frame);
                matrix.advance(at);
                if (e.kind == Kind::note) {
                    matrix.note(ModNote{e.track, e.pitch, e.value, e.on}, at);
                } else if (e.kind == Kind::pressure) {
                    matrix.pressure(e.track, e.value, at);
                } else {
                    matrix.bend(e.track, e.value, at);
                }
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(level);
            REQUIRE(o != nullptr);
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                out.emplace_back(frame + k * mod_sub_block, o[k]);
            }
            matrix.end_block();
            frame += frames;
        }
        return out;
    }

    // The value of the last sub-block after `events` and 4096 more frames.
    float settle(const std::vector<At>& events)
    {
        std::vector<At> shifted = events;
        for (At& e : shifted) {
            e.frame += frame;
        }
        return run(4096, {512}, shifted).back().second;
    }
};

const std::vector<std::vector<std::uint32_t>> block_sizes{{512}, {77}, {32, 500, 13, 128}};

} // namespace

TEST_CASE("note: settings default and clamp; the window", "[modulation][note]")
{
    const ModulatorSettings d = default_modulator_settings(ModType::note);
    const auto v = [&](NoteSetting s) { return d.values[static_cast<std::size_t>(s)]; };
    CHECK(v(NoteSetting::source) == 0.0f); // VELOCITY
    CHECK(v(NoteSetting::low) == 0.0f);
    CHECK(v(NoteSetting::high) == 127.0f);
    CHECK(v(NoteSetting::glide_ms) == 0.0f);
    CHECK(v(NoteSetting::release) == 0.0f); // HOLD
    CHECK(v(NoteSetting::note_track) == 0.0f);
    CHECK(pun::engine::default_mod_range(ModType::note) == pun::engine::ModRange{0.0f, 0.25f}); // ADR 0188

    const auto clamp = [](NoteSetting s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::note, static_cast<std::size_t>(s), x));
        return x;
    };
    CHECK(clamp(NoteSetting::source, 2.6f) == 3.0f);
    CHECK(clamp(NoteSetting::source, 9.0f) == 3.0f);
    CHECK(clamp(NoteSetting::low, -3.0f) == 0.0f);
    CHECK(clamp(NoteSetting::high, 200.0f) == 127.0f);
    CHECK(clamp(NoteSetting::low, 40.5f) == 40.5f);
    CHECK(clamp(NoteSetting::glide_ms, 9000.0f) == note_glide_max_ms);
    CHECK(clamp(NoteSetting::release, 1.2f) == 1.0f);
    CHECK(clamp(NoteSetting::note_track, 300.0f) == 255.0f);
    float nan = std::nanf("");
    CHECK_FALSE(clamp_modulator_setting(ModType::note, 1, nan));

    CHECK(note_window(64.0f, 0.0f, 128.0f) == 0.5f);
    CHECK(note_window(10.0f, 20.0f, 40.0f) == 0.0f);
    CHECK(note_window(50.0f, 20.0f, 40.0f) == 1.0f);
    CHECK(note_window(25.0f, 40.0f, 20.0f) == Approx(0.75f)); // inverted
    CHECK(note_window(59.9f, 60.0f, 60.0f) == 0.0f);            // a step
    CHECK(note_window(60.0f, 60.0f, 60.0f) == 1.0f);
}

TEST_CASE("note: each source over its window", "[modulation][note]")
{
    SECTION("VELOCITY")
    {
        Rig rig(note_mod(NoteSource::velocity));
        CHECK(rig.matrix.hears_notes());
        CHECK(rig.settle({}) == 0.0f); // nothing before the first note
        CHECK(rig.settle({on(0, 60, 0.5f)}) == Approx(0.5f));
        rig.setting(NoteSetting::low, 63.5f);
        rig.setting(NoteSetting::high, 127.0f);
        CHECK(rig.settle({on(0, 61, 0.75f)}) == Approx((0.75f * 127.0f - 63.5f) / 63.5f));
        CHECK(rig.settle({on(0, 62, 0.25f)}) == 0.0f); // under the window
    }
    SECTION("NOTE NUMBER, a bend ignored")
    {
        Rig rig(note_mod(NoteSource::note_number, 48.0f, 72.0f));
        CHECK(rig.settle({on(0, 60, 0.3f)}) == Approx(0.5f));
        CHECK(rig.settle({bend(0, 1.0f)}) == Approx(0.5f));
        CHECK(rig.settle({on(0, 30)}) == 0.0f);
        CHECK(rig.settle({on(0, 100)}) == 1.0f);
        rig.setting(NoteSetting::low, 72.0f); // inverted
        rig.setting(NoteSetting::high, 48.0f);
        CHECK(rig.settle({on(0, 66)}) == Approx(0.25f));
    }
    SECTION("PITCH, with the track's bend at +-2 semitones")
    {
        Rig rig(note_mod(NoteSource::pitch, 48.0f, 72.0f));
        CHECK(rig.settle({on(0, 60)}) == Approx(0.5f));
        CHECK(rig.settle({bend(0, 0.5f)}) == Approx(13.0f / 24.0f));
        CHECK(rig.settle({bend(0, -1.0f)}) == Approx(10.0f / 24.0f));
        CHECK(rig.settle({on(0, 66)}) == Approx(16.0f / 24.0f)); // the bend stays
        CHECK(rig.settle({bend(0, 0.5f, 1)}) == Approx(16.0f / 24.0f)); // another track's bend
    }
    SECTION("AFTERTOUCH, the track's pressure with or without a note")
    {
        Rig rig(note_mod(NoteSource::aftertouch));
        CHECK(rig.settle({pressure(0, 0.5f)}) == Approx(0.5f));
        CHECK(rig.settle({on(0, 60, 0.1f), pressure(10, 0.25f)}) == Approx(0.25f));
        CHECK(rig.settle({off(0, 60)}) == Approx(0.25f)); // the pressure, not the note
        CHECK(rig.settle({pressure(0, 0.9f, 1)}) == Approx(0.25f)); // another track's
        rig.setting(NoteSetting::high, 63.5f);
        CHECK(rig.settle({}) == Approx(0.5f)); // 0.25 x 127 over 0..63.5
        // A NOTE typed after the pressure starts at it.
        ModMatrix& m = rig.matrix;
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = 1;
        r.settings = note_mod(NoteSource::aftertouch);
        m.apply(r);
        (void)rig.settle({});
        CHECK(m.output(1) == Approx(0.25f));
    }
}

TEST_CASE("note: the glide at the frame, retargeted mid-way, at any block size", "[modulation][note]")
{
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(note_mod(NoteSource::velocity, 0.0f, 127.0f, 100.0f));
        const std::int64_t first = 1000;
        const std::int64_t second = 3013;
        const auto out = rig.run(12000, sizes, {on(first, 60, 1.0f), on(second, 62, 0.5f)});
        const double at_second = (second - first) / 4800.0;
        for (const auto& [f, v] : out) {
            INFO("frame " << f);
            double expected = 0.0;
            if (f >= second) {
                expected = at_second + (0.5 - at_second) * std::min(1.0, static_cast<double>(f - second) / 4800.0);
            } else if (f >= first) {
                expected = std::min(1.0, static_cast<double>(f - first) / 4800.0);
            }
            REQUIRE(v == Approx(expected).margin(1e-6));
        }
        CHECK(out.back().second == 0.5f); // lands exactly
    }
}

TEST_CASE("note: HOLD keeps the value after the last note-off, FALL glides to 0", "[modulation][note]")
{
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig hold(note_mod(NoteSource::note_number, 0.0f, 127.0f, 10.0f, NoteRelease::hold));
        Rig fall(note_mod(NoteSource::note_number, 0.0f, 127.0f, 10.0f, NoteRelease::fall));
        const std::vector<At> events{on(100, 64), off(5000, 64)};
        const auto held = hold.run(8000, sizes, events);
        const auto fallen = fall.run(8000, sizes, events);
        REQUIRE(held.size() == fallen.size());
        const double top = 64.0 / 127.0;
        for (std::size_t i = 0; i < held.size(); ++i) {
            const std::int64_t f = held[i].first;
            INFO("frame " << f);
            const double rise = f < 100 ? 0.0 : top * std::min(1.0, static_cast<double>(f - 100) / 480.0);
            REQUIRE(held[i].second == Approx(rise).margin(1e-6));
            const double down = f < 5000 ? rise : top * (1.0 - std::min(1.0, static_cast<double>(f - 5000) / 480.0));
            REQUIRE(fallen[i].second == Approx(down).margin(1e-6));
        }
        CHECK(held.back().second == Approx(top));
        CHECK(fallen.back().second == 0.0f);
    }
    // Switched to FALL while held after the last note-off: it falls then.
    Rig rig(note_mod(NoteSource::velocity));
    CHECK(rig.settle({on(0, 60, 0.5f), off(100, 60)}) == Approx(0.5f));
    rig.setting(NoteSetting::release, 1.0f);
    CHECK(rig.settle({}) == 0.0f);
}

TEST_CASE("note: the latest held note wins; letting it go returns to the latest still held",
          "[modulation][note]")
{
    Rig rig(note_mod(NoteSource::note_number));
    const auto at = [](std::uint8_t p) { return Approx(p / 127.0); };
    CHECK(rig.settle({on(0, 60)}) == at(60));
    CHECK(rig.settle({on(0, 64)}) == at(64));
    CHECK(rig.settle({on(0, 62)}) == at(62));
    CHECK(rig.settle({off(0, 62)}) == at(64));
    CHECK(rig.settle({off(0, 60)}) == at(64)); // not the latest: no change
    CHECK(rig.settle({on(0, 60)}) == at(60));  // pressed again: the latest
    CHECK(rig.settle({off(0, 60)}) == at(64));
    CHECK(rig.settle({off(0, 70)}) == at(64)); // never held: ignored
    CHECK(rig.settle({off(0, 64)}) == at(64)); // HOLD keeps the last one let go
    // Velocity follows the same note.
    Rig vel(note_mod(NoteSource::velocity));
    CHECK(vel.settle({on(0, 60, 0.25f), on(10, 64, 0.75f)}) == Approx(0.75f));
    CHECK(vel.settle({off(0, 64)}) == Approx(0.25f));
}

TEST_CASE("note: notes on other tracks are ignored; a new track starts afresh", "[modulation][note]")
{
    Rig rig(note_mod(NoteSource::note_number));
    CHECK(rig.settle({on(0, 60, 1.0f, 1), off(100, 60, 1)}) == 0.0f);
    CHECK(rig.settle({on(0, 64)}) == Approx(64.0 / 127.0));
    rig.setting(NoteSetting::note_track, 1.0f);
    CHECK(rig.settle({}) == 0.0f); // track 1 holds nothing
    CHECK(rig.settle({off(0, 64), on(10, 50, 1.0f, 0)}) == 0.0f);
    CHECK(rig.settle({on(0, 50, 1.0f, 1)}) == Approx(50.0 / 127.0));
}

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Renders 32 frames; the peak of the left channel.
float render32(Engine& engine)
{
    float l[32];
    float r[32];
    float* outputs[] = {l, r};
    engine.render(nullptr, 0, outputs, 2, 32);
    Event e{};
    while (engine.pop_event(e)) {
    }
    float peak = 0.0f;
    for (const float x : l) {
        peak = std::max(peak, std::fabs(x));
    }
    return peak;
}

} // namespace

TEST_CASE("note: through the engine, a track's velocity, pressure and bend move another track's Level",
          "[modulation][note][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 96000), 60,
                                                  pun::test::instant_envelope()));
    engine.publish(1, pun::test::sampler_snapshot(pun::test::dc_sample(0.0f, 96000), 60,
                                                  pun::test::instant_envelope()));
    ModulatorSettings s = note_mod(NoteSource::velocity, 0.0f, 127.0f, 10.0f);
    set(s, NoteSetting::note_track, 1.0f);
    REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    a.from = 0.0f;
    a.to = -1.0f; // pulls track 0 down
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0))); // track 0 sounds; not heard
    float before = 0.0f;
    float pulled = 0.0f;
    std::int64_t on_at = 0;
    for (int b = 0; b < 400; ++b) {
        const std::int64_t start = static_cast<std::int64_t>(b) * 32;
        if (b == 100) {
            REQUIRE(engine.push_command(Command::make_note_on(64, 0.5f, 11, 1)));
            on_at = start + 11;
        }
        if (b == 200) {
            REQUIRE(engine.push_command(Command::make_note_off(64, 3, 1))); // HOLD
        }
        const float peak = render32(engine);
        if (b == 100) {
            continue; // the block's first frame is before the note
        }
        const double expected = b < 100 ? 0.0 : 0.5 * std::min(1.0, static_cast<double>(start - on_at) / 480.0);
        REQUIRE(engine.modulator_output(0) == Approx(expected).margin(1e-6));
        if (b == 90) {
            before = peak;
        }
        if (b == 390) {
            pulled = peak;
        }
    }
    CHECK(before > 0.1f);
    CHECK(pulled < before * 0.1f);

    // Live pressure and bend go to the selected track.
    ModulatorSettings p = note_mod(NoteSource::aftertouch);
    set(p, NoteSetting::note_track, 1.0f);
    REQUIRE(engine.set_modulator(1, p) == ModResult::ok);
    ModulatorSettings q = note_mod(NoteSource::pitch, 48.0f, 72.0f);
    set(q, NoteSetting::note_track, 1.0f);
    REQUIRE(engine.set_modulator(2, q) == ModResult::ok);
    REQUIRE(engine.push_command(Command::make_set_parameter(midi_pressure_parameter, 0.75f, 0)));
    (void)render32(engine);
    CHECK(engine.modulator_output(1) == 0.0f); // track 0 selected
    REQUIRE(engine.select_track(1));
    REQUIRE(engine.push_command(Command::make_set_parameter(midi_pressure_parameter, 0.75f, 5)));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 1)));
    REQUIRE(engine.push_command(Command::make_set_parameter(midi_pitch_parameter, 0.5f, 0)));
    (void)render32(engine);
    (void)render32(engine);
    CHECK(engine.modulator_output(1) == Approx(0.75f));
    CHECK(engine.modulator_output(2) == Approx(13.0f / 24.0f));
}

TEST_CASE("note: running, fed and changed does not allocate or lock", "[modulation][note][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 60,
                                                      pun::test::instant_envelope()));
        for (std::uint8_t m = 0; m < 8; ++m) {
            ModulatorSettings s = note_mod(static_cast<NoteSource>(m % 4), 10.0f * m, 120.0f, 5.0f * m,
                                           static_cast<NoteRelease>(m % 2));
            REQUIRE(engine.set_modulator(m, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, static_cast<ChannelParam>(m % pun::engine::channel_param_count));
            a.from = 0.0f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 300; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 8);
            REQUIRE(engine.set_modulator_setting(m, static_cast<std::size_t>(round % 6),
                                                 static_cast<float>(round % 4)) == ModResult::ok);
            const auto pitch = static_cast<std::uint8_t>(60 + round % 5);
            const auto at = static_cast<std::uint32_t>(round * 7 % 300);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.7f, at, 0)));
            REQUIRE(engine.push_command(Command::make_set_parameter(midi_pressure_parameter, static_cast<float>(round % 10) / 10.0f, at + 10)));
            REQUIRE(engine.push_command(Command::make_set_parameter(midi_pitch_parameter, static_cast<float>(round % 5) / 5.0f - 0.5f, at + 20)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, at + 50, 0)));
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
    }
}
