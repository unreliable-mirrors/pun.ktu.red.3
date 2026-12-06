// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GLIDE (issue #179, ADR 0205): a MIDI effect that makes the track
// monophonic with last-note priority and slides the pitch from note to note.
// On the chain: legato versus detached, HOLD, the return to a key still
// held, SYNC at a tempo, OFFSET after it keeps the legato mark (transposed),
// ARP after it drops it. In the voice pool: an oscillator's pitch curve
// (linear in semitones over TIME, the same at every block size), a slide
// retargeted mid-way, the FM operator following. Through the engine: a
// sample slides through a live shifter with its timing kept (it ends where
// it would have) and moves onto it with no click or dip (issue #213), STOP, STOP ALL and PANIC release HOLD, overlapping clip
// notes glide, renders repeat, and it all runs under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000; // 120 BPM at 48 kHz
using G = GlideMidiEffect;

MidiFxTime grid(std::int64_t now, double beat_frames = static_cast<double>(beat))
{
    MidiFxTime t;
    t.now = now;
    t.sample_rate = rate;
    t.beat_frames = beat_frames;
    t.grid_beat = static_cast<double>(now) / beat_frames;
    const auto len = static_cast<std::int64_t>(beat_frames);
    t.next_beat = (now + len - 1) / len;
    t.frames_to_next_beat = t.next_beat * len - now;
    t.tempo_bpm = 60.0 * rate / beat_frames;
    return t;
}

struct Out {
    std::uint8_t pitch = 0;
    bool on = false;
    int from = -1;
    std::uint32_t frames = 0;
    friend bool operator==(const Out&, const Out&) = default;
};

Out on(std::uint8_t p, int from = -1, std::uint32_t frames = 0) { return {p, true, from, frames}; }
Out off(std::uint8_t p) { return {p, false, -1, 0}; }

struct Sink final : MidiNoteSink {
    std::array<int, 128> down{};
    std::vector<Out> log;
    void midi_fx_out(const MidiNote& n, std::int64_t /*now*/) noexcept override
    {
        down[n.pitch] += n.on ? 1 : -1;
        log.push_back({n.pitch, n.on, n.glide_from, n.glide_frames});
    }
    [[nodiscard]] int sounding() const
    {
        int c = 0;
        for (const int d : down) {
            c += d;
        }
        return c;
    }
    std::vector<Out> take() { return std::exchange(log, {}); }
};

struct Rig {
    MidiFxChain chain;
    Sink sink;
    std::int64_t now = 0;
    double beat_frames = static_cast<double>(beat);
    explicit Rig(float time_ms = 100.0f)
    {
        chain.prepare(rate);
        REQUIRE(chain.set(0, MidiFxType::glide));
        REQUIRE(chain.set_param(0, G::time, time_ms));
        sync();
    }
    void sync() { chain.sync(grid(now, beat_frames), sink); }
    void set(std::size_t slot, std::size_t i, float v)
    {
        REQUIRE(chain.set_param(slot, i, v));
        sync();
    }
    void key(std::uint8_t p, bool down)
    {
        chain.note(MidiNote{p, down ? 0.8f : 0.0f, down}, grid(now, beat_frames), sink);
        chain.advance(grid(now, beat_frames), sink);
    }
    void advance()
    {
        if (chain.next_due() <= now) {
            chain.advance(grid(now, beat_frames), sink);
        }
    }
    [[nodiscard]] const G& glide() const { return *static_cast<const G*>(chain.unit(0)->effect.get()); }
};

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

SamplerZone osc_zone(OscWave wave = OscWave::sine)
{
    SamplerZone z;
    z.osc.wave = wave;
    z.amp = pun::test::instant_envelope();
    return z;
}

std::unique_ptr<ProjectSnapshot> snapshot_of(const SamplerZone& z)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    return s;
}

// Renders `frames` frames in blocks of `size`; returns channel 0.
std::vector<float> render(Engine& engine, std::int64_t frames, std::uint32_t size = 128)
{
    std::vector<float> out;
    std::vector<float> left(size);
    std::vector<float> right(size);
    for (std::int64_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, frames - done));
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, n);
        out.insert(out.end(), left.begin(), left.begin() + n);
        done += n;
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

// The voices held (not released) on `track`: their notes.
std::vector<std::uint8_t> held(const Engine& engine, std::size_t track)
{
    std::vector<std::uint8_t> notes;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        const auto v = engine.voices().info(s, SoundSlot::a);
        if (v.zone == track && (v.stage == AmpEnvelope::Stage::attack || v.stage == AmpEnvelope::Stage::decay ||
                                v.stage == AmpEnvelope::Stage::sustain)) {
            notes.push_back(v.note);
        }
    }
    return notes;
}

VoiceInfo first_voice(const VoicePool& pool, SoundSlot layer = SoundSlot::a)
{
    for (std::size_t s = 0; s < pool.voice_count(); ++s) {
        const VoiceInfo v = pool.info(s, layer);
        if (v.stage != AmpEnvelope::Stage::idle) {
            return v;
        }
    }
    return {};
}

// The mean frequency of `v` over [from, from + n), from its upward zero
// crossings (interpolated).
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

TEST_CASE("glide: a key played while another is held goes legato; after silence it starts fresh",
          "[midi-fx][glide]")
{
    CHECK(std::string(midi_fx_type_name(MidiFxType::glide)) == "GLIDE");
    CHECK(valid_midi_fx_type(MidiFxType::glide));
    CHECK(default_midi_fx_params(MidiFxType::glide).values[G::time] == 80.0f);

    Rig r; // TIME 100 ms: 4800 frames
    r.key(60, true);
    CHECK(r.sink.take() == std::vector<Out>{on(60)});
    r.key(64, true); // 60 still held: legato from it, and 60 ends
    CHECK(r.sink.take() == std::vector<Out>{on(64, 60, 4800), off(60)});
    r.key(67, true);
    CHECK(r.sink.take() == std::vector<Out>{on(67, 64, 4800), off(64)});
    CHECK(r.sink.sounding() == 1); // monophonic
    r.key(67, false); // back to the newest key still held, gliding
    CHECK(r.sink.take() == std::vector<Out>{on(64, 67, 4800), off(67)});
    r.key(60, false); // an older key: nothing
    CHECK(r.sink.take().empty());
    r.key(64, false);
    CHECK(r.sink.take() == std::vector<Out>{off(64)});
    CHECK(r.sink.sounding() == 0);

    r.key(62, true); // detached: fresh, no mark
    CHECK(r.sink.take() == std::vector<Out>{on(62)});
    r.key(62, true); // the same key again: it sounds on
    CHECK(r.sink.take().empty());
    r.key(62, false);
    CHECK(r.sink.take().empty()); // still held by the other note on
    r.key(62, false);
    CHECK(r.sink.take() == std::vector<Out>{off(62)});

    r.set(0, G::time, 0.0f); // TIME 0: legato, at once
    r.key(50, true);
    r.key(55, true);
    CHECK(r.sink.take() == std::vector<Out>{on(50), on(55, 50, 0), off(50)});
    r.key(50, false);
    r.key(55, false);
    CHECK(r.sink.take() == std::vector<Out>{off(55)});
    CHECK(r.chain.held_total(1) == 0);
}

TEST_CASE("glide: the return to a key still held follows the order the keys went down", "[midi-fx][glide]")
{
    Rig r;
    r.key(72, true);
    r.key(48, true);
    r.key(60, true);
    r.sink.take();
    r.key(48, true); // pressed again (a second note on): the newest now
    CHECK(r.sink.take() == std::vector<Out>{on(48, 60, 4800), off(60)});
    r.key(48, false); // one of its two note ons: still held
    CHECK(r.sink.take().empty());
    r.key(48, false);
    CHECK(r.sink.take() == std::vector<Out>{on(60, 48, 4800), off(48)});
    r.key(60, false);
    CHECK(r.sink.take() == std::vector<Out>{on(72, 60, 4800), off(60)});
    CHECK(r.glide().keys_held() == 1);
    r.key(72, false);
    CHECK(r.sink.take() == std::vector<Out>{off(72)});
}

TEST_CASE("glide: HOLD keeps the last note sounding; the next glides from it; HOLD OFF ends it",
          "[midi-fx][glide]")
{
    Rig r;
    r.set(0, G::hold, 1.0f);
    r.key(60, true);
    r.key(60, false);
    CHECK(r.sink.take() == std::vector<Out>{on(60)});
    CHECK(r.glide().latched());
    r.key(64, true); // detached, but HOLD kept 60: legato
    CHECK(r.sink.take() == std::vector<Out>{on(64, 60, 4800), off(60)});
    CHECK_FALSE(r.glide().latched());
    r.key(64, false);
    CHECK(r.sink.take().empty());
    r.set(0, G::hold, 0.0f); // HOLD OFF: ends at the next advance
    CHECK(r.chain.next_due() <= r.now);
    r.advance();
    CHECK(r.sink.take() == std::vector<Out>{off(64)});
    CHECK(r.chain.next_due() == midi_fx_never);

    SECTION("STOP and STOP ALL: release_holds")
    {
        r.set(0, G::hold, 1.0f);
        r.key(62, true);
        r.key(65, true);
        r.chain.release_holds(grid(r.now), r.sink); // keys down: nothing latched yet
        r.key(62, false);
        r.key(65, false);
        CHECK(r.sink.take() == std::vector<Out>{on(62), on(65, 62, 4800), off(62)});
        r.chain.release_holds(grid(r.now), r.sink);
        CHECK(r.sink.take() == std::vector<Out>{off(65)});
        r.key(67, true); // fresh after the release
        CHECK(r.sink.take() == std::vector<Out>{on(67)});
    }
    SECTION("PANIC: the latch is dropped")
    {
        r.set(0, G::hold, 1.0f);
        r.key(62, true);
        r.key(62, false);
        r.chain.panic();
        r.sink.take();
        CHECK(r.glide().sounding() < 0);
        r.key(67, true);
        CHECK(r.sink.take() == std::vector<Out>{on(67)});
    }
}

TEST_CASE("glide: TIME in ms, or SYNC to a note value at the tempo; TIME is modulatable", "[midi-fx][glide]")
{
    CHECK(std::string(G::sync_name(0)) == "OFF");
    CHECK(std::string(G::sync_name(7)) == "1 BAR");
    CHECK(G::sync_beats(1, 4) == 1.0 / 16.0);
    CHECK(G::sync_beats(5, 4) == 1.0);
    CHECK(G::sync_beats(7, 3) == 3.0);

    Rig r(80.0f); // default: 80 ms = 3840 frames
    r.key(60, true);
    r.key(62, true);
    CHECK(r.sink.take() == std::vector<Out>{on(60), on(62, 60, 3840), off(60)});
    r.set(0, G::time, 5000.0f); // clamped to 2000 ms
    r.key(64, true);
    CHECK(r.sink.take() == std::vector<Out>{on(64, 62, 96000), off(62)});

    r.set(0, G::sync, 3.0f); // 1/16 at 120 BPM: a quarter beat
    r.key(65, true);
    CHECK(r.sink.take() == std::vector<Out>{on(65, 64, 6000), off(64)});
    r.beat_frames = 32000.0; // 90 BPM
    r.set(0, G::sync, 4.0f); // 1/8
    r.key(67, true);
    CHECK(r.sink.take() == std::vector<Out>{on(67, 65, 16000), off(65)});
    r.set(0, G::sync, 7.0f); // 1 bar of 4
    r.key(69, true);
    CHECK(r.sink.take() == std::vector<Out>{on(69, 67, 128000), off(67)});

    // Modulation (ADR 0145): TIME over its 0..2000 ms.
    const ModParamSpec* spec = midi_fx_mod_spec(MidiFxType::glide, G::time);
    REQUIRE(spec != nullptr);
    CHECK(spec->min == 0.0f);
    CHECK(spec->max == 2000.0f);
    CHECK(midi_fx_mod_spec(MidiFxType::glide, G::sync) == nullptr);
    CHECK(midi_fx_mod_spec(MidiFxType::glide, G::hold) == nullptr);
    r.set(0, G::sync, 0.0f);
    r.set(0, G::time, 0.0f);
    std::array<float, midi_fx_mod_size> sums{};
    sums[G::time] = 0.25f; // + a quarter of the range: 500 ms
    r.chain.modulate(sums.data());
    r.key(71, true);
    CHECK(r.sink.take() == std::vector<Out>{on(71, 69, 24000), off(69)});
}

TEST_CASE("glide: OFFSET after it keeps the legato mark, transposed; ARP after it drops it", "[midi-fx][glide]")
{
    {
        Rig r;
        REQUIRE(r.chain.set(1, MidiFxType::offset));
        r.set(1, OffsetMidiEffect::offset, 7.0f);
        r.key(60, true);
        r.key(64, true);
        CHECK(r.sink.take() == std::vector<Out>{on(67), on(71, 67, 4800), off(67)});
        r.set(1, OffsetMidiEffect::offset, -12.0f); // a change while held: the mark follows what went out
        r.key(62, true);
        CHECK(r.sink.take() == std::vector<Out>{on(50, 71, 4800), off(71)});
        r.key(60, false);
        r.key(64, false);
        r.key(62, false);
        CHECK(r.sink.take() == std::vector<Out>{off(50)});
        CHECK(r.sink.sounding() == 0);
    }
    {
        Rig r;
        REQUIRE(r.chain.set(1, MidiFxType::arp));
        r.sync();
        r.key(60, true);
        r.key(64, true);
        for (std::int64_t t = 0; t < 4 * beat; t += 100) {
            r.now = t;
            r.advance();
        }
        const std::vector<Out> log = r.sink.take();
        REQUIRE(log.size() > 4);
        for (const Out& o : log) {
            CHECK(o.from == -1);
        }
    }
}

TEST_CASE("glide: an oscillator slides linearly in semitones over TIME, the same at every block size",
          "[midi-fx][glide][osc]")
{
    const SamplerZone zone = osc_zone();
    const std::int64_t at = 1000;
    const std::uint32_t len = 4800;
    std::vector<float> reference;
    for (const std::uint32_t block : {1u, 64u, 100u, 512u}) {
        INFO("block " << block);
        VoicePool pool(4, 2, 0);
        pool.prepare(rate);
        pool.set_osc(zone);
        REQUIRE(pool.note_on(zone, nullptr, nullptr, 60, 1.0f, 0) == KeySource::osc);
        std::vector<float> l(20000, 0.0f);
        std::vector<float> rr(20000, 0.0f);
        std::vector<double> curve;
        for (std::int64_t done = 0; done < 20000;) {
            if (done == at) {
                REQUIRE(pool.legato(0, zone, nullptr, 60, 72, len, done));
            }
            if (done >= at && (done - at) % 1200 == 0 && done - at <= len) {
                curve.push_back(first_voice(pool).glide_semitones);
            }
            std::int64_t n = std::min<std::int64_t>(block, 20000 - done);
            if (done < at) {
                n = std::min(n, at - done);
            }
            pool.render(l.data() + done, rr.data() + done, static_cast<std::uint32_t>(n), done);
            done += n;
        }
        if (block == 1u || block == 100u) {
            // At 0, 1/4, 1/2, 3/4, the end: -12, -9, -6, -3, 0 semitones.
            REQUIRE(curve.size() == 5);
            for (std::size_t i = 0; i < 5; ++i) {
                CHECK(curve[i] == Approx(-12.0 + 3.0 * static_cast<double>(i)).margin(1e-9));
            }
        }
        const VoiceInfo v = first_voice(pool);
        CHECK(v.note == 72);
        CHECK(v.glide_left == 0);
        CHECK(pool.active_voices() == 1);
        // Heard: C3 before, half-way F#3 (66) about the slide's middle, C4 after.
        CHECK(semitones_of(frequency(l, 0, 1000)) == Approx(60.0).margin(0.02));
        CHECK(semitones_of(frequency(l, static_cast<std::size_t>(at + len / 2 - 480), 960)) ==
              Approx(66.0).margin(0.05));
        CHECK(semitones_of(frequency(l, static_cast<std::size_t>(at + len + 100), 9000)) ==
              Approx(72.0).margin(0.02));
        if (reference.empty()) {
            reference = l;
        } else {
            CHECK(l == reference); // bit for bit, however the render is split
        }
    }
}

TEST_CASE("glide: a new note mid-glide starts from the pitch reached", "[midi-fx][glide][osc]")
{
    SamplerZone zone = osc_zone(OscWave::saw);
    zone.b.osc.wave = OscWave::sine; // B too, at its offset
    zone.b_offset_semitones = 7;
    VoicePool pool(4, 2, 0);
    pool.prepare(rate);
    pool.set_osc(zone);
    REQUIRE(pool.note_on(zone, nullptr, nullptr, 60, 1.0f, 0) == KeySource::osc);
    std::vector<float> l(8000);
    std::vector<float> r(8000);
    pool.render(l.data(), r.data(), 1000, 0);
    REQUIRE(pool.legato(0, zone, nullptr, 60, 72, 4800, 1000));
    pool.render(l.data(), r.data(), 2400, 1000); // half-way: at 66
    CHECK(first_voice(pool).glide_semitones == Approx(-6.0));
    REQUIRE(pool.legato(0, zone, nullptr, 72, 48, 2400, 3400)); // from 66 to 48
    VoiceInfo a = first_voice(pool, SoundSlot::a);
    VoiceInfo b = first_voice(pool, SoundSlot::b);
    CHECK(a.note == 48);
    CHECK(a.glide_semitones == Approx(18.0));
    CHECK(a.glide_left == 2400);
    CHECK(b.note == 48);
    CHECK(b.shift_semitones == Approx(48.0 + 7.0 - 60.0)); // B at its offset: 55
    CHECK(b.glide_semitones == Approx(18.0));
    pool.render(l.data(), r.data(), 1200, 3400);
    CHECK(first_voice(pool).glide_semitones == Approx(9.0));
    pool.render(l.data(), r.data(), 1200, 4600);
    CHECK(first_voice(pool).glide_semitones == 0.0);
    // No held voice of the note it glides from: nothing changes (played fresh).
    CHECK_FALSE(pool.legato(0, zone, nullptr, 60, 64, 4800, 5800));
    pool.note_off(0, 72, 5800); // the old key: not this voice's now
    CHECK(pool.active_voices() == 1);
    pool.note_off(0, 48, 5800);
    pool.render(l.data(), r.data(), 10, 5800);
    CHECK(pool.active_voices() == 0);
}

TEST_CASE("glide: the FM operator follows the slide", "[midi-fx][glide][fm]")
{
    SamplerZone zone = osc_zone();
    zone.fm.amount = 0.5; // the phase still rises: one upward zero crossing a period
    zone.fm.ratio = 1.0;
    zone.fm.envelope = pun::test::instant_envelope();
    std::vector<float> reference;
    for (const std::uint32_t block : {64u, 333u}) {
        VoicePool pool(4, 2, 0);
        pool.prepare(rate);
        pool.set_osc(zone);
        pool.set_fm(zone);
        REQUIRE(pool.note_on(zone, nullptr, nullptr, 60, 1.0f, 0) == KeySource::osc);
        std::vector<float> l(16000, 0.0f);
        std::vector<float> r(16000, 0.0f);
        for (std::int64_t done = 0; done < 16000;) {
            if (done == 1000) {
                REQUIRE(pool.legato(0, zone, nullptr, 60, 67, 4800, done));
            }
            std::int64_t n = std::min<std::int64_t>(block, 16000 - done);
            if (done < 1000) {
                n = std::min<std::int64_t>(n, 1000 - done);
            }
            pool.render(l.data() + done, r.data() + done, static_cast<std::uint32_t>(n), done);
            done += n;
        }
        // At ratio 1 the sine stays periodic at the note: its pitch is the note's.
        CHECK(semitones_of(frequency(l, 0, 1000)) == Approx(60.0).margin(0.05));
        CHECK(semitones_of(frequency(l, 7000, 9000)) == Approx(67.0).margin(0.05));
        if (reference.empty()) {
            reference = l;
        } else {
            CHECK(l == reference);
        }
    }
}

TEST_CASE("glide: a sample slides through a live shifter, keeps its timing and stays on it with no copy",
          "[midi-fx][glide][engine]")
{
    // A 440 Hz sine of 1 s at its root (69): the root plays as it is; at
    // frame 4000 a legato note moves it onto a live shifter, sliding up.
    const auto sample = pun::test::sine_sample(440.0, rate, 1.0);
    const auto frames = static_cast<std::int64_t>(sample->frames());
    const auto play = [&](bool glide, std::uint32_t block) {
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(sample, 69, pun::test::instant_envelope()));
        if (glide) {
            REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
            REQUIRE(engine.set_track_midi_fx_param(0, 0, G::time, 50.0f));
        }
        std::vector<float> out = render(engine, 1000, block);
        REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f, 0, 0)));
        auto more = render(engine, 4000, block);
        out.insert(out.end(), more.begin(), more.end());
        if (glide) {
            REQUIRE(engine.push_command(Command::make_note_on(76, 1.0f, 0, 0))); // 69 still held
            more = render(engine, 1000, block);
            out.insert(out.end(), more.begin(), more.end());
            const VoiceInfo v = first_voice(engine.voices());
            CHECK(v.source == KeySource::live);
            CHECK(v.note == 76);
            CHECK(v.shift_semitones == Approx(7.0));
            CHECK(v.glide_left == 2400 - 1000);
            CHECK(held(engine, 0) == std::vector<std::uint8_t>{76});
            CHECK(engine.voices().active_voices() == 1);
        } else {
            more = render(engine, 1000, block);
            out.insert(out.end(), more.begin(), more.end());
        }
        more = render(engine, frames, block);
        out.insert(out.end(), more.begin(), more.end());
        CHECK(engine.voices().active_voices() == 0);
        return out;
    };
    const auto last_sound = [](const std::vector<float>& v) {
        std::size_t last = 0;
        for (std::size_t i = 0; i < v.size(); ++i) {
            if (std::fabs(v[i]) > 1e-4f) {
                last = i;
            }
        }
        return last;
    };
    const std::vector<float> plain = play(false, 128);
    const std::vector<float> glided = play(true, 128);
    // The note starts at 1000 and ends where its sample does, with or without the slide.
    const std::size_t end = static_cast<std::size_t>(1000 + frames);
    CHECK(last_sound(plain) + 1 >= end - 64);
    CHECK(last_sound(plain) < end);
    CHECK(last_sound(glided) + 1 >= end - 64);
    CHECK(last_sound(glided) < end);
    // No gap where it moves onto the shifter: the level holds around 5000.
    const auto rms = [&](std::size_t from, std::size_t n) {
        double s = 0.0;
        for (std::size_t i = from; i < from + n; ++i) {
            s += static_cast<double>(glided[i]) * glided[i];
        }
        return std::sqrt(s / static_cast<double>(n));
    };
    const double steady = rms(2000, 2000);
    for (std::size_t from = 4600; from < 9000; from += 200) {
        INFO("from " << from);
        CHECK(rms(from, 200) > 0.6 * steady);
        CHECK(rms(from, 200) < 1.4 * steady);
    }
    // Before the slide: the root as is; well after: B4 (76), from the shifter.
    CHECK(semitones_of(frequency(glided, 2000, 2000)) == Approx(69.0).margin(0.02));
    CHECK(semitones_of(frequency(glided, 12000, 8000)) == Approx(76.0).margin(0.05));
    // Determinism: the same at another block size.
    CHECK(play(true, 500) == glided);
}

TEST_CASE("glide: a root or cached voice moves onto the shifter with no click and its level kept",
          "[midi-fx][glide][engine]")
{
    // Issue #213 (ADR 0243): what the voice played crossfades into the
    // shifter (no pre-roll), so the move neither clicks nor dips. A sound of
    // four partials (their phases matter), from its root and from a cached key.
    std::vector<float> wave(96000);
    for (std::size_t i = 0; i < wave.size(); ++i) {
        const double t = 2.0 * std::numbers::pi * static_cast<double>(i) / rate;
        wave[i] = static_cast<float>(0.4 * std::sin(220.0 * t) + 0.3 * std::sin(440.0 * t + 1.0) +
                                     0.2 * std::sin(661.0 * t + 2.0) + 0.1 * std::sin(1320.0 * t));
    }
    const auto sample = Sample::make_mono(rate, wave);
    for (const std::uint8_t from : {std::uint8_t{69}, std::uint8_t{72}}) {
        for (const float time : {0.0f, 50.0f, 2000.0f}) {
            INFO("from " << int(from) << ", TIME " << time);
            Engine engine(manual_config());
            engine.set_master_limit_on(false);
            engine.prepare(rate, 512);
            engine.publish(0, pun::test::sampler_snapshot(sample, 69, pun::test::instant_envelope()));
            REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
            REQUIRE(engine.set_track_midi_fx_param(0, 0, G::time, time));
            (void)render(engine, 1024);
            if (from != 69) {
                (void)pun::test::fill_pitch_cache(engine, {from});
                (void)render(engine, 256);
            }
            REQUIRE(engine.push_command(Command::make_note_on(from, 1.0f, 0, 0)));
            std::vector<float> out = render(engine, 4096);
            CHECK(first_voice(engine.voices()).source == (from == 69 ? KeySource::root : KeySource::cached));
            const std::size_t move = out.size();
            REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(from + 3), 1.0f, 0, 0)));
            std::vector<float> more = render(engine, 256);
            out.insert(out.end(), more.begin(), more.end());
            CHECK(first_voice(engine.voices()).source == KeySource::live);
            // Issue #293: a slide that lands on a cached key leaves the shifter later.
            more = render(engine, 8192 - 256);
            out.insert(out.end(), more.begin(), more.end());
            // No click: no step between frames over the move larger than the sound's own.
            const auto max_step = [&](std::size_t from_frame, std::size_t n) {
                float m = 0.0f;
                for (std::size_t i = from_frame; i < from_frame + n; ++i) {
                    m = std::max(m, std::fabs(out[i] - out[i - 1]));
                }
                return m;
            };
            CHECK(max_step(move, 2048) < 2.0f * max_step(move - 2048, 2048));
            // The level holds (four periods of the lowest partial at a time).
            const auto rms = [&](std::size_t from_frame, std::size_t n) {
                double s = 0.0;
                for (std::size_t i = from_frame; i < from_frame + n; ++i) {
                    s += static_cast<double>(out[i]) * out[i];
                }
                return std::sqrt(s / static_cast<double>(n));
            };
            const double steady = rms(move - 2048, 2048);
            for (std::size_t at = move; at < move + 4000; at += 64) {
                INFO("at " << at - move);
                CHECK(rms(at, 873) > 0.8 * steady);
                CHECK(rms(at, 873) < 1.2 * steady);
            }
        }
    }
}

TEST_CASE("glide: samples moving onto live shifters at once move two per 128 frames, at any block size",
          "[midi-fx][glide]")
{
    SamplerZone zone;
    zone.sample = pun::test::sine_sample(440.0, rate, 1.0);
    zone.root_key = 69;
    zone.amp = pun::test::instant_envelope();
    const auto live_count = [](const VoicePool& pool) {
        int n = 0;
        for (std::size_t s = 0; s < pool.voice_count(); ++s) {
            n += pool.info(s).source == KeySource::live ? 1 : 0;
        }
        return n;
    };
    std::vector<float> reference;
    for (const std::uint32_t block : {1u, 100u, 512u}) {
        INFO("block " << block);
        VoicePool pool(16, 2, 8, {}, 8);
        pool.prepare(rate);
        std::vector<float*> ls(8);
        std::vector<float*> rs(8);
        std::vector<std::vector<float>> bufs(16, std::vector<float>(4000, 0.0f));
        for (std::size_t z = 0; z < 8; ++z) {
            pool.set_loop(z, zone);
            REQUIRE(pool.note_on(z, zone, false, nullptr, nullptr, nullptr, 69, 1.0f, 0) == KeySource::root);
        }
        std::vector<int> counts;
        for (std::int64_t done = 0; done < 4000;) {
            if (done == 1000) {
                for (std::size_t z = 0; z < 8; ++z) {
                    REQUIRE(pool.legato(z, zone, nullptr, 69, static_cast<std::uint8_t>(72 + z), 2400, done));
                }
                CHECK(live_count(pool) == 2); // the window 896-1023 has room for two
            }
            if (done == 1100 || done == 1300) {
                counts.push_back(live_count(pool));
            }
            std::int64_t n = std::min<std::int64_t>(block, 4000 - done);
            for (const std::int64_t stop : {1000, 1100, 1300}) {
                if (done < stop) {
                    n = std::min(n, stop - done);
                }
            }
            for (std::size_t z = 0; z < 8; ++z) {
                ls[z] = bufs[z].data() + done;
                rs[z] = bufs[8 + z].data() + done;
            }
            pool.render(ls.data(), rs.data(), static_cast<std::uint32_t>(n), done);
            done += n;
        }
        CHECK(counts == std::vector<int>{4, 8}); // 1024: two more; 1152 and 1280: the rest
        CHECK(pool.live_shifters_in_use() == 8);
        CHECK(pool.active_voices() == 8);
        std::vector<float> all;
        for (const auto& b : bufs) {
            all.insert(all.end(), b.begin(), b.end());
        }
        if (reference.empty()) {
            reference = all;
        } else {
            CHECK(all == reference);
        }
    }
}

TEST_CASE("glide: STOP, STOP ALL and PANIC release a note HOLD keeps", "[midi-fx][glide][engine]")
{
    for (int how = 0; how < 3; ++how) {
        INFO("release " << how);
        Engine engine(manual_config());
        engine.prepare(rate, 128);
        engine.publish(0, snapshot_of(osc_zone()));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, G::hold, 1.0f));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        render(engine, 1000);
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        render(engine, 1000);
        REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
        render(engine, 1000);
        CHECK(held(engine, 0) == std::vector<std::uint8_t>{60}); // HOLD keeps it
        REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_off(64, 10, 0)));
        render(engine, 1000);
        CHECK(held(engine, 0) == std::vector<std::uint8_t>{64}); // glided from it, kept
        CHECK(engine.voices().active_voices() == 1);
        if (how == 0) {
            REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
        } else if (how == 1) {
            REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            render(engine, 128);
            REQUIRE(engine.push_command(Command::make_note_on(67, 1.0f, 0, 0)));
            REQUIRE(engine.push_command(Command::make_note_off(67, 10, 0)));
            render(engine, 1000);
            CHECK(held(engine, 0) == std::vector<std::uint8_t>{67}); // fresh after STOP, kept again
            REQUIRE(engine.stop_all(LaunchQuantize::immediate));
        } else {
            REQUIRE(engine.panic());
        }
        render(engine, 2000);
        CHECK(held(engine, 0).empty());
        CHECK(engine.voices().active_voices() == 0);
        CHECK(engine.track_midi_fx_chain(0)->held_total(1) == 0);
    }
}

TEST_CASE("glide: overlapping clip notes glide like held keys", "[midi-fx][glide][engine][clips]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    engine.publish(0, snapshot_of(osc_zone()));
    REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
    REQUIRE(engine.set_track_midi_fx_param(0, 0, G::time, 100.0f));
    ClipContents c;
    c.beats = 4;
    ClipNote a;
    a.pitch = 60;
    a.start = 0;
    a.length = ticks_per_beat * 2;
    ClipNote b;
    b.pitch = 67;
    b.start = ticks_per_beat; // over a's second beat
    b.length = ticks_per_beat * 2;
    c.notes = {a, b};
    const ClipId id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.push_command(Command::make_play_clip(0, id)));
    // The clip starts on a bar line (4 beats): this one, or the next.
    render(engine, 256);
    std::int64_t into = 256; // frames into the clip
    if (held(engine, 0).empty()) {
        render(engine, 4 * beat - 256);
        into = 0;
    }
    render(engine, beat / 2 - into);
    CHECK(held(engine, 0) == std::vector<std::uint8_t>{60});
    render(engine, beat / 2 + 1200); // b came in 1200 frames ago: a quarter of its 100 ms slide from 60
    CHECK(held(engine, 0) == std::vector<std::uint8_t>{67});
    CHECK(engine.voices().active_voices() == 1);
    const VoiceInfo v = first_voice(engine.voices());
    CHECK(v.glide_semitones == Approx(-5.25).margin(0.01));
    render(engine, beat); // a ends: b sounds on
    CHECK(held(engine, 0) == std::vector<std::uint8_t>{67});
    render(engine, beat);
    CHECK(held(engine, 0).empty());
}

TEST_CASE("glide: gliding tracks, HOLD, STOP and PANIC don't allocate or lock",
          "[midi-fx][glide][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            if (t % 2 == 0) {
                SamplerZone z = osc_zone(t % 4 == 0 ? OscWave::saw : OscWave::sine);
                z.fm.amount = t % 4 == 0 ? 1.0 : 0.0;
                engine.publish(t, snapshot_of(z));
            } else {
                engine.publish(t, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 4.0), 57,
                                                              pun::test::instant_envelope()));
            }
            REQUIRE(engine.set_track_midi_fx(t, 0, MidiFxType::glide));
            REQUIRE(engine.set_track_midi_fx(t, 1, MidiFxType::offset));
        }
        std::size_t shifters = 0;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto t8 = static_cast<std::uint8_t>(t);
                const auto k = static_cast<std::uint32_t>(round * 7 + static_cast<int>(t) * 3);
                (void)engine.set_track_midi_fx_param(t, 0, G::time, static_cast<float>(k % 300));
                (void)engine.set_track_midi_fx_param(t, 0, G::hold, static_cast<float>((round / 5) % 2));
                (void)engine.set_track_midi_fx_param(t, 0, G::sync, static_cast<float>(k % 3 == 0 ? k % 8 : 0));
                const auto p = static_cast<std::uint8_t>(t % 2 == 1 ? 57 : 50 + k % 13); // a sample: from its root
                REQUIRE(engine.push_command(Command::make_note_on(p, 0.8f, k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(p + 5), 0.8f, 100 + k % 100, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(p, 300, t8)));
                REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(p + 5), 400, t8)));
            }
            if (round % 10 == 3) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            if (round % 10 == 7) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (round == 20) {
                REQUIRE(engine.stop_all(LaunchQuantize::immediate));
            }
            if (round == 30) {
                REQUIRE(engine.panic());
            }
            render(engine, 2 * 128);
            shifters = std::max(shifters, engine.voices().live_shifters_in_use()); // sample voices moved onto them
            render(engine, 2 * 128);
        }
        CHECK(shifters > 0);
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
