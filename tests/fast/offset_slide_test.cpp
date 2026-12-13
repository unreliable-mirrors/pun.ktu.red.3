// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// OFFSET slides held notes (issue #323, ADR 0358). When the shift changes
// while notes are held, each held note moves to its key + the new shift as
// GLIDE moves a note: the new pitch's note on marked legato from the pitch it
// went out at, over SLIDE (0-2000 ms, default 80), with its velocity, then
// the old pitch's note off. On the chain: the mark, its frames and the
// velocity; SLIDE 0; a change during a slide; out of range and back; the
// note off; several held notes and one key held twice; the mode and the
// nudge; modulation (only when the rounded shift changes); GLIDE, ARP and
// CHORD after it; BYPASS, OFF and delete. Through the engine: an oscillator
// slides, SLIDE 0 jumps without restarting, a sample voice keeps its place
// and lands clean, an LFO on Offset, a held clip note, and it all runs under
// the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
using O = OffsetMidiEffect;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

struct Out {
    std::uint8_t pitch = 0;
    bool on = false;
    int from = -1;
    std::uint32_t frames = 0;
    float velocity = 0.0f;
    friend bool operator==(const Out&, const Out&) = default;
};

Out on(std::uint8_t p, float v = 0.8f, int from = -1, std::uint32_t frames = 0) { return {p, true, from, frames, v}; }
Out off(std::uint8_t p) { return {p, false, -1, 0, 0.0f}; }

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    std::vector<Out> log;
    void midi_fx_out(const MidiNote& n, std::int64_t /*now*/) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        log.push_back({n.pitch, n.on, n.glide_from, n.glide_frames, n.velocity});
    }
    std::vector<Out> take() { return std::exchange(log, {}); }
    [[nodiscard]] bool balanced() const
    {
        return std::all_of(down.begin(), down.end(), [](int d) { return d == 0; });
    }
};

MidiFxTime time_at(std::int64_t now)
{
    MidiFxTime t;
    t.now = now;
    t.sample_rate = rate;
    return t;
}

// A chain with OFFSET in slot 0 (and what the test adds after it). Every
// change is taken up as the engine does: sync(), then advance() if due.
struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;

    explicit Rig(float offset = 0.0f, float slide_ms = O::default_slide_ms)
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::offset));
        REQUIRE(chain.set_param(0, O::offset, offset));
        REQUIRE(chain.set_param(0, O::slide, slide_ms));
        sync();
    }
    void advance()
    {
        if (chain.next_due() <= now) {
            chain.advance(time_at(now), sink);
        }
    }
    void sync()
    {
        chain.sync(time_at(now), sink);
        advance();
    }
    void set(std::size_t i, float v, std::size_t slot = 0)
    {
        REQUIRE(chain.set_param(slot, i, v));
        sync();
    }
    void key(std::uint8_t p, bool down, float velocity = 0.8f)
    {
        chain.note(MidiNote{p, down ? velocity : 0.0f, down}, time_at(now), sink);
        advance();
    }
    void modulate(float offset_sum)
    {
        std::array<float, midi_fx_mod_size> sums{};
        sums[O::offset] = offset_sum;
        chain.modulate(sums.data());
        advance();
    }
};

EngineConfig manual_config(int range = 12)
{
    EngineConfig config = pun::test::manual_pitch_cache({}, range);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

SamplerZone osc_zone()
{
    SamplerZone z;
    z.osc.wave = OscWave::sine;
    z.amp = pun::test::instant_envelope();
    return z;
}

std::unique_ptr<ProjectSnapshot> snapshot_of(const SamplerZone& z)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    return s;
}

// An engine with OFFSET on track 0 (an oscillator, or `sample` at `root`).
struct Player {
    Engine engine;
    std::vector<float> out;

    explicit Player(float slide_ms, std::shared_ptr<const Sample> sample = nullptr, std::uint8_t root = 60,
                    int range = 12)
        : engine(manual_config(range))
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, 128);
        if (sample) {
            engine.publish(0, pun::test::sampler_snapshot(std::move(sample), root, pun::test::instant_envelope()));
        } else {
            engine.publish(0, snapshot_of(osc_zone()));
        }
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::offset));
        param(O::slide, slide_ms);
    }
    void param(std::size_t i, float v) { REQUIRE(engine.set_track_midi_fx_param(0, 0, i, v)); }
    void key(std::uint8_t p, bool down)
    {
        REQUIRE(engine.push_command(down ? Command::make_note_on(p, 1.0f, 0, 0) : Command::make_note_off(p, 0, 0)));
    }
    // Renders `frames` frames in blocks of 128, keeping the left channel.
    void run(std::size_t frames)
    {
        std::vector<float> l(128);
        std::vector<float> r(128);
        for (std::size_t done = 0; done < frames;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(128, frames - done));
            float* outputs[] = {l.data(), r.data()};
            engine.render(outputs, 2, n);
            out.insert(out.end(), l.begin(), l.begin() + n);
            done += n;
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
    }
    [[nodiscard]] std::vector<VoiceInfo> voices() const
    {
        std::vector<VoiceInfo> v;
        for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
            const VoiceInfo i = engine.voices().info(s);
            if (i.stage != AmpEnvelope::Stage::idle) {
                v.push_back(i);
            }
        }
        return v;
    }
    [[nodiscard]] VoiceInfo voice() const
    {
        const auto v = voices();
        REQUIRE(v.size() == 1);
        return v[0];
    }
};

// The mean frequency of `v` over [from, from + n), from its upward zero crossings.
double frequency(const std::vector<float>& v, std::size_t from, std::size_t n)
{
    double first = -1.0;
    double last = -1.0;
    int count = 0;
    for (std::size_t i = from + 1; i < from + n && i < v.size(); ++i) {
        if (v[i - 1] < 0.0f && v[i] >= 0.0f) {
            const double x = static_cast<double>(i - 1) + v[i - 1] / static_cast<double>(v[i - 1] - v[i]);
            if (first < 0.0) {
                first = x;
            } else {
                ++count;
            }
            last = x;
        }
    }
    return count > 0 ? static_cast<double>(count) * rate / (last - first) : 0.0;
}

double semitones_of(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }

} // namespace

TEST_CASE("offset slide: a held note moves on a change, with the mark, its SLIDE frames and its velocity",
          "[midi-fx][offset][offset-slide]")
{
    CHECK(O::defaults().values[O::slide] == 80.0f);
    CHECK(default_midi_fx_params(MidiFxType::offset).values[O::slide] == 80.0f);
    const ModParamSpec* spec = midi_fx_mod_spec(MidiFxType::offset, O::slide);
    REQUIRE(spec != nullptr); // a modulation target
    CHECK(spec->min == 0.0f);
    CHECK(spec->max == 2000.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::offset, O::mode) == nullptr);

    Rig rig;
    rig.key(60, true, 0.6f);
    CHECK(rig.sink.take() == std::vector<Out>{on(60, 0.6f)});
    rig.set(O::offset, 7.0f); // 80 ms: 3840 frames
    CHECK(rig.sink.take() == std::vector<Out>{on(67, 0.6f, 60, 3840), off(60)});
    rig.set(O::slide, 250.0f); // the same shift: nothing moves
    CHECK(rig.sink.take().empty());
    rig.set(O::offset, 5.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(65, 0.6f, 67, 12000), off(67)});
    rig.set(O::slide, 5000.0f); // clamped to 2000 ms
    rig.set(O::offset, 6.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(66, 0.6f, 65, 96000), off(65)});
    // Its note off stops the pitch it is at now.
    rig.key(60, false);
    CHECK(rig.sink.take() == std::vector<Out>{off(66)});
    CHECK(rig.sink.balanced());
    CHECK(rig.chain.held_total(1) == 0);
    // With nothing held a change sends nothing; the next key takes the new shift.
    rig.set(O::offset, -3.0f);
    CHECK(rig.sink.take().empty());
    rig.key(60, true);
    CHECK(rig.sink.take() == std::vector<Out>{on(57)});
}

TEST_CASE("offset slide: SLIDE 0 jumps without restarting", "[midi-fx][offset][offset-slide][engine][osc]")
{
    Rig rig(0.0f, 0.0f);
    rig.key(60, true);
    rig.set(O::offset, 12.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(60), on(72, 0.8f, 60, 0), off(60)});

    Player p(0.0f);
    p.run(256);
    p.key(60, true);
    p.run(2048);
    const VoiceInfo before = p.voice();
    p.param(O::offset, 12.0f);
    p.run(128);
    const VoiceInfo after = p.voice(); // the same voice, at 72 at once
    CHECK(after.note == 72);
    CHECK(after.glide_semitones == 0.0);
    CHECK(after.glide_left == 0);
    CHECK(after.start_time == before.start_time);
    CHECK(after.frames_played == before.frames_played + 128);
    CHECK(after.stage == AmpEnvelope::Stage::sustain);
    const std::size_t moved = p.out.size() - 128;
    p.run(4800);
    CHECK(semitones_of(frequency(p.out, moved - 1500, 1400)) == Approx(60.0).margin(0.02));
    CHECK(semitones_of(frequency(p.out, moved, 4800)) == Approx(72.0).margin(0.02));
    p.key(60, false);
    p.run(256);
    CHECK(p.voices().empty());
}

TEST_CASE("offset slide: an oscillator's pitch slides over SLIDE; a change during a slide starts where it is",
          "[midi-fx][offset][offset-slide][engine][osc]")
{
    Player p(100.0f); // 4800 frames
    p.run(256);
    p.key(60, true);
    p.run(2048);
    p.param(O::offset, 12.0f);
    p.run(1280); // the move at the block's first frame: 1280 of 4800
    VoiceInfo v = p.voice();
    CHECK(v.note == 72);
    CHECK(v.glide_semitones == Approx(-12.0 * (1.0 - 1280.0 / 4800.0)).margin(1e-6));
    CHECK(v.glide_left == 4800 - 1280);
    p.run(2400 - 1280); // half-way: at 66
    v = p.voice();
    CHECK(v.glide_semitones == Approx(-6.0).margin(1e-6));
    // Back to 0 from 66: a new slide of 4800 frames, from +6.
    p.param(O::offset, 0.0f);
    p.run(128);
    v = p.voice();
    CHECK(v.note == 60);
    CHECK(v.glide_semitones == Approx(6.0 * (1.0 - 128.0 / 4800.0)).margin(1e-6));
    CHECK(v.glide_left == 4800 - 128);
    p.run(4800);
    const std::size_t end = p.out.size();
    p.run(4800);
    CHECK(semitones_of(frequency(p.out, end, 4800)) == Approx(60.0).margin(0.02));
    CHECK(p.engine.voices().active_voices() == 1);

    // On the chain: the second move is marked from the pitch of the first.
    Rig rig(0.0f, 100.0f);
    rig.key(60, true);
    rig.set(O::offset, 12.0f);
    rig.set(O::offset, 0.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(60), on(72, 0.8f, 60, 4800), off(60), on(60, 0.8f, 72, 4800), off(72)});
}

TEST_CASE("offset slide: a sample voice keeps its place in the sample and lands clean",
          "[midi-fx][offset][offset-slide][engine]")
{
    // Four partials (a shifter changes their phases), 2 s, root G2 (43); B2
    // (47) has a copy. G2 held with OFFSET at 0, then OFFSET +4: the voice
    // slides onto a live shifter and lands on B2's copy, where a plain B2
    // started with it is: the same output from there.
    std::vector<float> w(96000);
    for (std::size_t i = 0; i < w.size(); ++i) {
        const double t = 2.0 * std::numbers::pi * static_cast<double>(i) / rate;
        w[i] = static_cast<float>(0.4 * std::sin(98.0 * t) + 0.3 * std::sin(196.0 * t + 1.0) +
                                  0.2 * std::sin(301.0 * t + 2.0) + 0.1 * std::sin(587.0 * t));
    }
    const auto sample = Sample::make_mono(rate, w);
    Player slide(50.0f, sample, 43, 0);
    Player ref(50.0f, sample, 43, 0);
    (void)pun::test::fill_pitch_cache(slide.engine, {47});
    (void)pun::test::fill_pitch_cache(ref.engine, {47});
    ref.param(O::offset, 4.0f); // a plain B2 from the start
    const auto both = [&](std::size_t frames) {
        slide.run(frames);
        ref.run(frames);
    };
    both(256);
    slide.key(43, true);
    ref.key(43, true);
    both(4096);
    CHECK(slide.voice().source == KeySource::root);
    CHECK(ref.voice().source == KeySource::cached);
    const std::size_t moved = slide.out.size();
    slide.param(O::offset, 4.0f);
    both(1024);
    CHECK(slide.voice().source == KeySource::live);
    CHECK(slide.voice().note == 47);
    CHECK(slide.voice().will_land);
    both(5120);
    const VoiceInfo v = slide.voice();
    CHECK(v.source == KeySource::cached);
    CHECK(v.note == 47);
    CHECK_FALSE(v.landing);
    CHECK(slide.engine.voices().live_shifters_in_use() == 0);
    CHECK(v.position == Approx(ref.voice().position).margin(1e-9)); // its place in the sample
    const std::size_t landed = slide.out.size();
    both(4000);
    float diff = 0.0f;
    for (std::size_t i = landed; i < slide.out.size(); ++i) {
        diff = std::max(diff, std::fabs(slide.out[i] - ref.out[i]));
    }
    CHECK(diff < 1e-6f);
    // No gap while it moves: the level holds.
    const auto rms = [&](std::size_t from, std::size_t n) {
        double s = 0.0;
        for (std::size_t i = from; i < from + n; ++i) {
            s += static_cast<double>(slide.out[i]) * slide.out[i];
        }
        return std::sqrt(s / static_cast<double>(n));
    };
    const double steady = rms(moved - 2048, 2048);
    for (std::size_t from = moved; from + 873 <= landed; from += 64) {
        INFO("at " << from - moved);
        CHECK(rms(from, 873) > 0.6 * steady);
        CHECK(rms(from, 873) < 1.5 * steady);
    }
}

TEST_CASE("offset slide: out of range stops a held note; back in range starts it again",
          "[midi-fx][offset][offset-slide]")
{
    Rig rig;
    rig.key(120, true);
    rig.key(100, true);
    rig.sink.take();
    rig.set(O::offset, 12.0f); // 132: stopped; 112 slides
    CHECK(rig.sink.take() == std::vector<Out>{off(120), on(112, 0.8f, 100, 3840), off(100)});
    rig.set(O::offset, 24.0f); // still out: nothing for it
    CHECK(rig.sink.take() == std::vector<Out>{on(124, 0.8f, 112, 3840), off(112)});
    rig.set(O::offset, 0.0f); // back in: a new note, not marked
    CHECK(rig.sink.take() == std::vector<Out>{on(100, 0.8f, 124, 3840), off(124), on(120)});
    rig.key(120, false);
    rig.key(100, false);
    CHECK(rig.sink.take() == std::vector<Out>{off(120), off(100)});
    CHECK(rig.sink.balanced());

    // Dropped when it came in, and in range later: it starts then.
    Rig low(-24.0f);
    low.key(10, true);
    CHECK(low.sink.take().empty());
    low.set(O::offset, 0.0f);
    CHECK(low.sink.take() == std::vector<Out>{on(10)});
    low.key(10, false);
    CHECK(low.sink.take() == std::vector<Out>{off(10)});
    CHECK(low.sink.balanced());
}

TEST_CASE("offset slide: several held notes and one key held twice all move; their note offs follow",
          "[midi-fx][offset][offset-slide]")
{
    Rig rig;
    rig.key(60, true, 0.5f);
    rig.key(62, true, 0.6f);
    rig.key(60, true, 0.7f);
    rig.sink.take();
    // Up: the highest first, so 62 leaves before 60 arrives.
    rig.set(O::offset, 2.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(64, 0.6f, 62, 3840), off(62), on(62, 0.5f, 60, 3840), off(60),
                                              on(62, 0.7f, 60, 3840), off(60)});
    CHECK(rig.sink.down[62] == 2);
    CHECK(rig.sink.down[64] == 1);
    CHECK(rig.sink.down[60] == 0);
    // Down: the lowest first.
    rig.set(O::offset, -1.0f);
    CHECK(rig.sink.take() == std::vector<Out>{on(59, 0.5f, 62, 3840), off(62), on(59, 0.7f, 62, 3840), off(62),
                                              on(61, 0.6f, 64, 3840), off(64)});
    rig.key(60, false);
    rig.key(62, false);
    rig.key(60, false);
    CHECK(rig.sink.take() == std::vector<Out>{off(59), off(61), off(59)});
    CHECK(rig.sink.balanced());
    CHECK(rig.chain.held_total(1) == 0);
}

TEST_CASE("offset slide: the mode and the nudge move held notes", "[midi-fx][offset][offset-slide]")
{
    Rig rig(7.0f);
    rig.key(60, true);
    CHECK(rig.sink.take() == std::vector<Out>{on(67)});
    rig.set(O::mode, 1.0f); // OCTAVES: 7 snaps to 12
    CHECK(rig.sink.take() == std::vector<Out>{on(72, 0.8f, 67, 3840), off(67)});
    rig.set(O::offset, 24.0f); // the nudge up an octave
    CHECK(rig.sink.take() == std::vector<Out>{on(84, 0.8f, 72, 3840), off(72)});
    rig.set(O::mode, 0.0f); // SEMITONES at 24: the same shift
    CHECK(rig.sink.take().empty());
    rig.set(O::offset, 23.0f); // the nudge down a semitone
    CHECK(rig.sink.take() == std::vector<Out>{on(83, 0.8f, 84, 3840), off(84)});
    rig.key(60, false);
    CHECK(rig.sink.take() == std::vector<Out>{off(83)});
    CHECK(rig.sink.balanced());
}

TEST_CASE("offset slide: modulation moves held notes when the rounded shift changes",
          "[midi-fx][offset][offset-slide][modulation]")
{
    Rig rig;
    rig.key(60, true);
    rig.sink.take();
    rig.modulate(0.005f); // 0.24 semitones: rounds to 0
    CHECK(rig.sink.take().empty());
    rig.modulate(0.25f); // of -24 .. 24: +12
    CHECK(rig.sink.take() == std::vector<Out>{on(72, 0.8f, 60, 3840), off(60)});
    rig.modulate(0.255f); // 12.24: still 12
    CHECK(rig.sink.take().empty());
    rig.chain.modulate(nullptr); // back to the base
    rig.advance();
    CHECK(rig.sink.take() == std::vector<Out>{on(60, 0.8f, 72, 3840), off(72)});
    rig.key(60, false);
    CHECK(rig.sink.balanced());

    // Through the engine: an LFO on Offset moves the held voice up and back.
    Player p(0.0f);
    ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
    lfo.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::square);
    lfo.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    lfo.values[at(LfoSetting::free_hz)] = 4.0f;
    REQUIRE(p.engine.set_modulator(0, lfo) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = midi_fx_address(0, 0, O::offset);
    a.from = 0.0f;
    a.to = 0.25f;
    REQUIRE(p.engine.assign_modulation(a) == ModResult::ok);
    p.run(256);
    p.key(60, true);
    std::array<bool, 128> seen{};
    for (int i = 0; i < 100; ++i) { // 0.27 s: a cycle of the LFO
        p.run(128);
        const VoiceInfo v = p.voice(); // one voice all along
        seen[v.note] = true;
    }
    CHECK(seen[60]);
    CHECK(std::count(seen.begin(), seen.end(), true) == 2);
    p.key(60, false);
    p.run(512);
    CHECK(p.voices().empty());
}

TEST_CASE("offset slide: GLIDE, ARP and CHORD after OFFSET", "[midi-fx][offset][offset-slide][glide]")
{
    SECTION("GLIDE passes the mark on: the new pitch takes the old key's place")
    {
        Rig rig;
        REQUIRE(rig.chain.set(1, MidiFxType::glide));
        rig.set(GlideMidiEffect::time, 100.0f, 1);
        rig.key(60, true);
        rig.key(64, true);
        CHECK(rig.sink.take() == std::vector<Out>{on(60), on(64, 0.8f, 60, 4800), off(60)});
        rig.set(O::offset, 2.0f);
        CHECK(rig.sink.take() == std::vector<Out>{on(66, 0.8f, 64, 3840), off(64)}); // OFFSET's SLIDE
        // Back to the newest key still held: 60, now at 62 (GLIDE's TIME).
        rig.key(64, false);
        CHECK(rig.sink.take() == std::vector<Out>{on(62, 0.8f, 66, 4800), off(66)});
        rig.key(60, false);
        CHECK(rig.sink.take() == std::vector<Out>{off(62)});
        CHECK(rig.sink.balanced());
    }
    SECTION("ARP takes the new pitch in place of the old")
    {
        Rig rig;
        REQUIRE(rig.chain.set(1, MidiFxType::arp));
        rig.set(ArpMidiEffect::mode, static_cast<float>(ArpMidiEffect::as_played), 1);
        const auto& arp = *static_cast<const ArpMidiEffect*>(rig.chain.unit(1)->effect.get());
        rig.key(64, true);
        rig.key(60, true);
        REQUIRE(arp.pattern_size() == 2);
        CHECK(arp.pattern(0) == 64);
        CHECK(arp.pattern(1) == 60);
        rig.set(O::offset, 1.0f);
        CHECK(arp.notes_held() == 2);
        REQUIRE(arp.pattern_size() == 2);
        CHECK(arp.pattern(0) == 65); // the order kept
        CHECK(arp.pattern(1) == 61);
        rig.key(64, false);
        CHECK(arp.notes_held() == 1);
        CHECK(arp.pattern(0) == 61);
        rig.key(60, false);
        CHECK(arp.notes_held() == 0);
        CHECK(rig.chain.held_total(2) <= 1); // a step may still sound until its gate ends
    }
    SECTION("CHORD drops the mark: its chord restarts at the new pitch")
    {
        Rig rig;
        REQUIRE(rig.chain.set(1, MidiFxType::chord));
        rig.sync();
        rig.key(60, true);
        CHECK(rig.sink.take() == std::vector<Out>{on(60), on(64), on(67)});
        rig.set(O::offset, 2.0f);
        CHECK(rig.sink.take() == std::vector<Out>{on(62), on(66), on(69), off(60), off(64), off(67)});
        rig.key(60, false);
        CHECK(rig.sink.take() == std::vector<Out>{off(62), off(66), off(69)});
        CHECK(rig.sink.balanced());
    }
}

TEST_CASE("offset slide: BYPASS, OFF and delete don't move held notes", "[midi-fx][offset][offset-slide]")
{
    const auto unmarked = [](const std::vector<Out>& log) {
        return std::all_of(log.begin(), log.end(), [](const Out& o) { return o.from < 0; });
    };
    Rig rig(7.0f);
    rig.key(60, true);
    rig.sink.take();
    SECTION("BYPASS")
    {
        rig.chain.set_bypass(true);
        rig.sync();
        CHECK(rig.sink.take() == std::vector<Out>{off(67), on(60)}); // as before ADR 0358
        rig.set(O::offset, 12.0f); // not running: nothing
        CHECK(rig.sink.take().empty());
        rig.chain.set_bypass(false);
        rig.sync();
        const auto log = rig.sink.take();
        CHECK(log == std::vector<Out>{off(60), on(72)});
        CHECK(unmarked(log));
    }
    SECTION("OFF")
    {
        REQUIRE(rig.chain.set_on(0, false));
        rig.sync();
        CHECK(rig.sink.take() == std::vector<Out>{off(67), on(60)});
        rig.set(O::offset, 12.0f);
        CHECK(rig.sink.take().empty());
    }
    SECTION("delete")
    {
        REQUIRE(rig.chain.remove(0));
        rig.sync();
        CHECK(rig.sink.take() == std::vector<Out>{off(67), on(60)});
    }
    rig.key(60, false);
    CHECK(rig.sink.balanced());
}

TEST_CASE("offset slide: a held clip note follows like a held key", "[midi-fx][offset][offset-slide][engine][clips]")
{
    Player p(0.0f);
    ClipContents c;
    c.beats = 4;
    ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = ticks_per_beat * 2;
    c.notes = {n};
    const ClipId id = p.engine.clip_store().create(c);
    REQUIRE(p.engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(p.engine.push_command(Command::make_play_clip(0, id)));
    // The clip starts on a bar line: this one, or the next.
    p.run(256);
    if (p.voices().empty()) {
        p.run(4 * 24000 - 256);
    }
    p.run(6000);
    CHECK(p.voice().note == 60);
    const VoiceInfo before = p.voice();
    p.param(O::offset, 5.0f);
    p.run(128);
    const VoiceInfo after = p.voice();
    CHECK(after.note == 65);
    CHECK(after.start_time == before.start_time);
    p.run(2 * 24000); // the clip note ends at 65
    CHECK(p.voices().empty());
}

TEST_CASE("offset slide: moving held notes on 16 tracks doesn't allocate or lock",
          "[midi-fx][offset][offset-slide][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
        lfo.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
        lfo.values[at(LfoSetting::free_hz)] = 3.0f;
        REQUIRE(engine.set_modulator(0, lfo) == ModResult::ok);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            if (t % 2 == 0) {
                engine.publish(t, snapshot_of(osc_zone()));
            } else {
                engine.publish(t, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 4.0), 57,
                                                              pun::test::instant_envelope()));
            }
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::offset));
            const MidiFxType after[] = {MidiFxType::glide, MidiFxType::arp, MidiFxType::chord, MidiFxType::offset};
            REQUIRE(engine.set_track_midi_fx(t, 1, after[t % 4]));
            if (t % 3 == 0) {
                ModAssignment a;
                a.modulator = 0;
                a.target = midi_fx_address(t, 0, O::offset);
                a.from = 0.0f;
                a.to = 0.2f;
                REQUIRE(engine.assign_modulation(a) == ModResult::ok);
            }
        }
        std::vector<float> left(128);
        std::vector<float> right(128);
        const auto render = [&](int blocks) {
            for (int b = 0; b < blocks; ++b) {
                float* outputs[] = {left.data(), right.data()};
                engine.render(outputs, 2, 128);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        };
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto k = static_cast<std::uint32_t>(round * 7 + static_cast<int>(t) * 3);
                (void)engine.set_track_midi_fx_param(t, 0, O::offset, static_cast<float>(k % 49) - 24.0f);
                (void)engine.set_track_midi_fx_param(t, 0, O::slide, static_cast<float>((k % 3) * 60));
                (void)engine.set_track_midi_fx_param(t, 0, O::mode, static_cast<float>((round / 7) % 2));
                const auto p = static_cast<std::uint8_t>(t % 2 == 1 ? 57 : 50 + (round / 4 + static_cast<int>(t)) % 13);
                if (round % 4 == 0) {
                    REQUIRE(engine.push_command(Command::make_note_on(p, 0.8f, k % 100, t8)));
                    REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(p + 4), 0.7f, 0, t8)));
                }
                if (round % 4 == 3) {
                    REQUIRE(engine.push_command(Command::make_note_off(p, 0, t8)));
                    REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(p + 4), 10, t8)));
                }
                if (round % 9 == 5) {
                    (void)engine.set_track_midi_fx_bypass(t, (round & 1) != 0);
                }
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            render(4);
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
