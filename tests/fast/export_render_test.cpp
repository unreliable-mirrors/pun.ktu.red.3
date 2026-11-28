// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EXPORT (issue #157, ADR 0008, 0182): an offline render of a set in an
// engine of its own. The ranges land on bar lines, the tail rules, the
// same set renders bit for bit the same (RANDOM modulators, an arpeggio's
// RANDOM and the pitch cache in play), cancel and progress from another
// thread, and a live engine rendering beside an export is not touched.
// Stems (issue #158): tracks plus returns sum to the master's input, lined
// up with it after the limiter's latency; silent tracks are reported; with
// stems off the master is the same.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/set_modulators.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using namespace pun::engine;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;

namespace {

constexpr double rate = 48000.0;
constexpr double tempo = 240.0;          // a bar is 1 s: short renders
constexpr std::int64_t bar = 48'000;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 100;
    return n;
}

// One note held for the whole bar (to its end: it sounds up to the bar line).
ClipContents held_bar(std::uint8_t pitch)
{
    ClipContents c;
    c.bars = 1;
    c.notes.push_back(note(pitch, 0, 3840));
    return c;
}

// A short note on each beat of `bars` bars.
ClipContents beats(std::uint8_t pitch, std::uint32_t bars)
{
    ClipContents c;
    c.bars = bars;
    for (ClipTick s = 0; s < bars * 3840; s += 960) {
        c.notes.push_back(note(pitch, s, 480));
    }
    return c;
}

SceneContents scene_of(std::vector<ClipId> slots, std::uint32_t bars = 0)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.bars = bars;
    return s;
}

struct TestSet {
    SetState state;
    SceneId a = no_scene; // 1 bar: track 0 holds a DC note, track 1 a sine on the beats
    SceneId b = no_scene; // 2 bars: track 1's sine a fifth up (a pitch-cached key)
};

// Track 0: DC with an instant envelope (exact edges); track 1: a 440 Hz
// sine (root 69) with a 0.1 s release. Chain: A x2, B (1 bar): 3 bars.
// `rich`: the rich modulator bank (RANDOM, LFOs, ...) and a RANDOM arpeggio
// over 2 octaves on track 1.
// `mixer` (stems, issue #158): track 0 compressed, panned right, POST send
// A and PRE send B; track 1 panned left at -2 dB, sends A and B; track 2 a
// DC note too, MUTEd (silent, its sends cut); the returns at -3 / -1 dB
// with their DELAY and REVERB on; the master COMP on and reducing.
TestSet make_set(bool rich = false, bool mixer = false)
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    AmpEnvelopeSettings amp;
    amp.attack_seconds = 0.0;
    amp.release_seconds = 0.1;
    engine.publish(1, pun::test::sampler_snapshot(pun::test::a440_sample(), 69, amp));
    TestSet t;
    const ClipId dc = engine.clip_store().create(held_bar(60));
    const ClipId sine = engine.clip_store().create(beats(69, 1));
    const ClipId fifth = engine.clip_store().create(beats(76, 2));
    std::vector<ClipId> slots_a = {dc, sine};
    if (mixer) {
        engine.publish(2, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 480000), 60,
                                                      pun::test::instant_envelope()));
        slots_a.push_back(engine.clip_store().create(held_bar(60)));
        REQUIRE(engine.set_track_comp_on(0, true));
        REQUIRE(engine.set_track_comp_param(0, CompParam::threshold, -24.0f));
        REQUIRE(engine.set_track_comp_param(0, CompParam::ratio, 4.0f));
        REQUIRE(engine.set_track_pan(0, 0.4f));
        REQUIRE(engine.set_track_send(0, 0, -6.0f));
        REQUIRE(engine.set_track_send(0, 1, -12.0f));
        REQUIRE(engine.set_track_send_tap(0, 1, SendTap::pre));
        REQUIRE(engine.set_track_pan(1, -0.5f));
        REQUIRE(engine.set_track_level(1, -2.0f));
        REQUIRE(engine.set_track_send(1, 0, -9.0f));
        REQUIRE(engine.set_track_send(1, 1, -3.0f));
        REQUIRE(engine.set_track_send(2, 0, 0.0f));
        REQUIRE(engine.set_track_mute(2, true));
        REQUIRE(engine.set_return_level(0, -3.0f));
        REQUIRE(engine.set_return_level(1, -1.0f));
        engine.set_return_delay_on(true);
        engine.set_return_reverb_on(true);
        engine.set_master_comp_on(true);
        REQUIRE(engine.set_master_comp_param(CompParam::threshold, -30.0f));
        REQUIRE(engine.set_master_comp_param(CompParam::ratio, 8.0f));
    }
    t.a = engine.create_scene(scene_of(slots_a));
    t.b = engine.create_scene(scene_of({no_clip, fifth}));
    REQUIRE(engine.append_chain_step(t.a, 0, 2));
    REQUIRE(engine.append_chain_step(t.b, 1, 1));
    if (rich) {
        REQUIRE(pun::test::set_rich_modulators(engine));
        ModAssignment random_level; // M4 (RANDOM) on track 1's Level, so its SEED is heard
        random_level.modulator = 3;
        random_level.target = channel_address(1, ChannelParam::level);
        random_level.from = -0.5f;
        random_level.to = 0.5f;
        REQUIRE(engine.assign_modulation(random_level) == ModResult::ok);
        REQUIRE(engine.set_track_midi_fx(1, 0, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, ArpMidiEffect::mode, static_cast<float>(ArpMidiEffect::random)));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, ArpMidiEffect::octaves, 2.0f));
    }
    t.state = engine.capture_set();
    t.state.transport.tempo_bpm = tempo;
    return t;
}

struct BufferSink final : ExportSink {
    bool begin(const ExportStart& s) override
    {
        start = s;
        began = true;
        return true;
    }
    bool write(const ExportBlock& b) override
    {
        CHECK(b.first_frame == static_cast<std::int64_t>(left.size()));
        left.insert(left.end(), b.master.left, b.master.left + b.frames);
        right.insert(right.end(), b.master.right, b.master.right + b.frames);
        return true;
    }

    ExportStart start;
    bool began = false;
    std::vector<float> left;
    std::vector<float> right;
};

ExportSettings settings(ExportRange range, ExportTail tail = ExportTail::off())
{
    ExportSettings s;
    s.range = range;
    s.tail = tail;
    s.sample_rate = rate;
    s.pitch_range_semitones = 0; // the clips' keys only: short PREPARING
    return s;
}

struct Rendered {
    ExportResult result;
    BufferSink sink;
};

Rendered render(const SetState& set, const ExportSettings& s)
{
    Rendered r;
    ExportRender exporter(set, s);
    r.result = exporter.run(r.sink);
    return r;
}

float peak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float p = 0.0f;
    for (std::size_t i = from; i < to && i < v.size(); ++i) {
        p = std::max(p, std::abs(v[i]));
    }
    return p;
}

bool same(const Rendered& x, const Rendered& y)
{
    return x.sink.left.size() == y.sink.left.size() && x.sink.right.size() == y.sink.right.size() &&
           std::memcmp(x.sink.left.data(), y.sink.left.data(), x.sink.left.size() * sizeof(float)) == 0 &&
           std::memcmp(x.sink.right.data(), y.sink.right.data(), x.sink.right.size() * sizeof(float)) == 0;
}

} // namespace

TEST_CASE("export: the bar grid's frames", "[export]")
{
    CHECK(ExportRender::bar_frame(3, 4, 240.0, 48000.0) == 3 * bar);
    CHECK(ExportRender::bar_frame(1, 4, 90.0, 44100.0) == 117600);
    CHECK(ExportRender::bar_frame(5, 4, 137.0, 48000.0) == std::llround(20.0 * 60.0 * 48000.0 / 137.0));
}

TEST_CASE("export: each range ends on its last bar line", "[export]")
{
    const TestSet t = make_set();

    SECTION("SONG: the chain once")
    {
        const Rendered r = render(t.state, settings(ExportRange::song()));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 3 * bar);
        CHECK(r.result.music_frames == 3 * bar);
        CHECK(r.sink.start.music_frames == 3 * bar);
        CHECK(r.sink.left.size() == static_cast<std::size_t>(3 * bar));
        // Bar 1 is the first frame (the limiter's latency is skipped): the
        // DC note sounds from frame 0, and up to the end of bar 2.
        CHECK(std::abs(r.sink.left[0]) > 0.05f);
        CHECK(std::abs(r.sink.left[2 * bar - 1]) > 0.05f);
        // Bar 3 is scene B: no DC on track 0, the sine a fifth up.
        CHECK(peak(r.sink.left, 2 * bar + 4800, 3 * bar) > 0.05f);
    }
    SECTION("SONG with LOOP on: still once")
    {
        SetState looped = t.state;
        looped.chain.loop = true;
        const Rendered r = render(looped, settings(ExportRange::song()));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 3 * bar);
    }
    SECTION("FROM step 2 to the end")
    {
        const Rendered r = render(t.state, settings(ExportRange::from_step(1)));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == bar);
        // Scene B: track 0 is silent, so the start is only the sine's attack.
        CHECK(peak(r.sink.left, 0, bar) > 0.05f);
    }
    SECTION("STEP 1 alone: its length x repeat")
    {
        const Rendered r = render(t.state, settings(ExportRange::step_alone(0)));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 2 * bar);
        CHECK(std::abs(r.sink.left[2 * bar - 1]) > 0.05f);
    }
    SECTION("SCENE for N bars, and for its own length")
    {
        const Rendered r = render(t.state, settings(ExportRange::scene_bars(t.a, 3)));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 3 * bar);
        CHECK(std::abs(r.sink.left[0]) > 0.05f);
        CHECK(std::abs(r.sink.left[3 * bar - 1]) > 0.05f); // it loops on

        const Rendered own = render(t.state, settings(ExportRange::scene_bars(t.b)));
        REQUIRE(own.result.status == ExportStatus::done);
        CHECK(own.result.frames == 2 * bar);
    }
    SECTION("another tempo and rate")
    {
        SetState slow = t.state;
        slow.transport.tempo_bpm = 90.0;
        ExportSettings s = settings(ExportRange::from_step(1));
        s.sample_rate = 44100.0;
        const Rendered r = render(slow, s);
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == ExportRender::bar_frame(1, 4, 90.0, 44100.0));
    }
    SECTION("the set's mixer is in place from the first frame (no ramp from the defaults)")
    {
        SetState quiet = t.state;
        quiet.channels.resize(std::max<std::size_t>(quiet.channels.size(), 2));
        quiet.channels[0].level_db = -12.0f;
        quiet.channels[1].mute = true;
        SetState full = quiet;
        full.channels[0].level_db = 0.0f;
        const Rendered loud = render(full, settings(ExportRange::step_alone(0)));
        const Rendered r = render(quiet, settings(ExportRange::step_alone(0)));
        REQUIRE(r.result.status == ExportStatus::done);
        const float g = std::pow(10.0f, -12.0f / 20.0f);
        CHECK(std::abs(r.sink.left[0] - loud.sink.left[0] * g) < 1e-3f * std::abs(loud.sink.left[0]) + 1e-5f);
        CHECK(std::abs(r.sink.left[10] / r.sink.left[0] - 1.0f) < 1e-4f); // steady: no ramp
    }
    SECTION("a range that isn't there fails")
    {
        CHECK(render(t.state, settings(ExportRange::from_step(2))).result.status == ExportStatus::failed);
        CHECK(render(t.state, settings(ExportRange::step_alone(7))).result.status == ExportStatus::failed);
        CHECK(render(t.state, settings(ExportRange::scene_bars(999))).result.status == ExportStatus::failed);
        SetState empty = t.state;
        empty.chain.steps.clear();
        const Rendered r = render(empty, settings(ExportRange::song()));
        CHECK(r.result.status == ExportStatus::failed);
        CHECK_FALSE(r.result.error.empty());
        CHECK_FALSE(r.sink.began);
    }
}

TEST_CASE("export: the tail rules", "[export]")
{
    const TestSet t = make_set();
    const ExportRange range = ExportRange::step_alone(0); // 2 bars, the DC held to the end

    SECTION("OFF: the last bar line")
    {
        const Rendered r = render(t.state, settings(range, ExportTail::off()));
        CHECK(r.result.frames == 2 * bar);
    }
    SECTION("seconds: that long, with the transport stopped")
    {
        const Rendered r = render(t.state, settings(range, ExportTail::fixed(0.25)));
        REQUIRE(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 2 * bar + 12000);
        CHECK(r.result.music_frames == 2 * bar);
        CHECK(std::abs(r.sink.left[2 * bar - 1]) > 0.05f);
        // The DC note stops on the bar line (an instant release), and the
        // sine's 0.1 s release rings out; no note starts after it.
        CHECK(peak(r.sink.left, 2 * bar + 4800 + 480, 2 * bar + 12000) < 1e-4f);
    }
    SECTION("UNTIL SILENCE: 0.5 s below -90 dBFS")
    {
        const Rendered r = render(t.state, settings(range, ExportTail::until_silence()));
        REQUIRE(r.result.status == ExportStatus::done);
        const std::int64_t hold = 24000;
        CHECK(r.result.frames >= 2 * bar + hold);
        CHECK(r.result.frames <= 2 * bar + hold + 4800 + 480); // the sine's release, then 0.5 s
        CHECK(r.sink.start.estimated_frames == 2 * bar + hold);
        // The last 0.5 s are below -90 dBFS.
        const auto n = r.sink.left.size();
        CHECK(peak(r.sink.left, n - static_cast<std::size_t>(hold), n) < 3.2e-5f);
        CHECK(peak(r.sink.right, n - static_cast<std::size_t>(hold), n) < 3.2e-5f);
    }
}

TEST_CASE("export: the same set renders bit for bit the same", "[export]")
{
    // RANDOM and LFO modulators, an arpeggio's RANDOM over 2 octaves (keys
    // the clips don't play: rendered between blocks), the pitch cache.
    const TestSet t = make_set(true);
    ExportSettings s = settings(ExportRange::song(), ExportTail::fixed(0.2));
    ExportRender first(t.state, s);
    BufferSink a;
    REQUIRE(first.run(a).status == ExportStatus::done);
    CHECK(first.progress().prepare_done > 0); // keys were rendered first
    const Rendered b = render(t.state, s);
    REQUIRE(b.result.status == ExportStatus::done);
    REQUIRE(a.left.size() == b.sink.left.size());
    CHECK(std::memcmp(a.left.data(), b.sink.left.data(), a.left.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(a.right.data(), b.sink.right.data(), a.right.size() * sizeof(float)) == 0);
    CHECK(peak(a.left, 0, a.left.size()) > 0.05f);

    // A wider pitch range renders more keys first, and the same audio.
    s.pitch_range_semitones = 2;
    const Rendered c = render(t.state, s);
    REQUIRE(c.result.status == ExportStatus::done);
    CHECK(same(b, c));

    // Another seed, another render.
    SetState other = t.state;
    other.modulators.slots[3].values[static_cast<std::size_t>(RandomSetting::seed)] = 77.0f;
    s.pitch_range_semitones = 0;
    const Rendered d = render(other, s);
    REQUIRE(d.result.status == ExportStatus::done);
    CHECK_FALSE(same(b, d));
}

TEST_CASE("export: an export equals the set played in an engine", "[export]")
{
    // The set's own engine, playing its chain from a stopped start, the
    // caches filled first: the export's samples, its output latency later.
    const TestSet t = make_set();
    const Rendered r = render(t.state, settings(ExportRange::song(), ExportTail::fixed(0.1)));
    REQUIRE(r.result.status == ExportStatus::done);

    Engine engine(manual_config());
    engine.set_export(true); // no count-in, no click
    engine.prepare(rate, 512);
    REQUIRE(engine.restore_set(t.state));
    REQUIRE(engine.play_chain(0));
    for (std::size_t track = 0; track < 2; ++track) {
        (void)engine.pitch_cache(track, SoundSlot::a).render_all();
    }
    engine.prepare(rate, 512);
    const std::int64_t latency = engine.output_latency();
    CHECK(latency > 0); // LIMIT is on
    OfflineRenderOptions options;
    options.blocks = BlockSizes::fixed(512);
    const pun::test::AudioBuffer out =
        pun::test::render_offline(engine, latency + static_cast<std::int64_t>(r.sink.left.size()), options);
    std::size_t differ = 0;
    for (std::size_t i = 0; i < r.sink.left.size(); ++i) {
        differ += out.channels[0][i + static_cast<std::size_t>(latency)] != r.sink.left[i] ? 1 : 0;
        differ += out.channels[1][i + static_cast<std::size_t>(latency)] != r.sink.right[i] ? 1 : 0;
    }
    CHECK(differ == 0);
}

TEST_CASE("export: cancel from another thread stops within a block", "[export]")
{
    const TestSet t = make_set();

    SECTION("while rendering")
    {
        ExportRender exporter(t.state, settings(ExportRange::scene_bars(t.a, 64)));
        struct WaitingSink final : ExportSink {
            explicit WaitingSink(ExportRender& e) : exporter(e) {}
            bool write(const ExportBlock& b) override
            {
                frames += b.frames;
                ++blocks;
                first.store(true);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (blocks == 1 && !exporter.cancelled() && std::chrono::steady_clock::now() < until) {
                    std::this_thread::yield();
                }
                return true;
            }
            ExportRender& exporter;
            std::atomic<bool> first{false};
            std::int64_t frames = 0;
            int blocks = 0;
        } sink(exporter);
        ExportResult result;
        std::thread worker([&] { result = exporter.run(sink); });
        while (!sink.first.load()) {
            std::this_thread::yield();
        }
        exporter.cancel();
        worker.join();
        CHECK(result.status == ExportStatus::cancelled);
        CHECK(sink.blocks == 1);
        CHECK(result.frames == 512);
        CHECK(exporter.progress().phase == ExportPhase::finished);
    }
    SECTION("before it starts")
    {
        ExportRender exporter(t.state, settings(ExportRange::song()));
        exporter.cancel();
        BufferSink sink;
        CHECK(exporter.run(sink).status == ExportStatus::cancelled);
        CHECK(sink.left.empty());
        // It renders once.
        CHECK(exporter.run(sink).status == ExportStatus::failed);
    }
}

TEST_CASE("export: progress only moves forward", "[export]")
{
    const TestSet t = make_set(true);
    ExportRender exporter(t.state, settings(ExportRange::song(), ExportTail::until_silence()));
    std::atomic<bool> running{true};
    std::vector<ExportProgress> seen;
    std::thread watcher([&] {
        while (running.load()) {
            seen.push_back(exporter.progress());
            std::this_thread::yield();
        }
        seen.push_back(exporter.progress());
    });
    BufferSink sink;
    const ExportResult result = exporter.run(sink);
    running.store(false);
    watcher.join();
    REQUIRE(result.status == ExportStatus::done);
    REQUIRE_FALSE(seen.empty());
    for (std::size_t i = 1; i < seen.size(); ++i) {
        CHECK(seen[i].phase >= seen[i - 1].phase);
        CHECK(seen[i].prepare_done >= seen[i - 1].prepare_done);
        CHECK(seen[i].frames_done >= seen[i - 1].frames_done);
    }
    const ExportProgress end = exporter.progress();
    CHECK(end.phase == ExportPhase::finished);
    CHECK(end.frames_done == result.frames);
    CHECK(end.frames_total == result.frames);
    CHECK(end.prepare_total == end.prepare_done);
    CHECK(end.prepare_done > 0);
}

TEST_CASE("export: a live engine rendering beside an export is not touched", "[export]")
{
    // The live engine plays scene A's clips; rendered alone, then again
    // while an export of the same set runs on another thread.
    const TestSet t = make_set(true);
    const auto live = [&](bool with_export) {
        Engine engine(manual_config());
        engine.prepare(rate, 256);
        REQUIRE(engine.restore_set(t.state));
        REQUIRE(engine.launch_scene(t.a));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
        for (std::size_t track = 0; track < 2; ++track) {
            (void)engine.pitch_cache(track, SoundSlot::a).render_all();
        }
        // Far longer than the live render: it is still running when that ends.
        ExportRender exporter(t.state, settings(ExportRange::scene_bars(t.a, 256)));
        BufferSink sink;
        ExportResult result;
        std::thread worker;
        if (with_export) {
            worker = std::thread([&] { result = exporter.run(sink); });
            while (exporter.progress().phase == ExportPhase::idle) {
                std::this_thread::yield();
            }
        }
        OfflineRenderOptions options;
        options.blocks = BlockSizes::fixed(256);
        pun::test::AudioBuffer out = pun::test::render_offline(engine, 3 * bar, options);
        if (with_export) {
            const bool overlapped = exporter.progress().phase != ExportPhase::finished;
            exporter.cancel();
            worker.join();
            CHECK(result.status == ExportStatus::cancelled);
            CHECK(overlapped);
        }
        return out;
    };
    const pun::test::AudioBuffer alone = live(false);
    const pun::test::AudioBuffer beside = live(true);
    CHECK(alone == beside);
    CHECK(peak(alone.channels[0], 0, alone.frames()) > 0.05f);
}

TEST_CASE("export: the offline engine's blocks don't allocate or lock", "[export][rt-guard]")
{
    // Debug builds: the offline engine's guard sees no allocation or
    // lock inside render() (counted); PREPARING and the work
    // between blocks are outside it.
    if constexpr (audio_thread_guard_enabled) {
        const TestSet t = make_set(true);
        pun::test::ViolationLog log;
        ExportSettings s = settings(ExportRange::step_alone(0), ExportTail::fixed(0.1));
        s.violation_handler = &pun::test::ViolationLog::record;
        s.violation_context = &log;
        const Rendered r = render(t.state, s);
        CHECK(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 2 * bar + 4800);
        CHECK(log.total() == 0);
    }
}

// ---- stems (issue #158, ADR 0182) --------------------------------------------

namespace {

using Stereo = std::array<std::vector<float>, 2>;

struct StemSink final : ExportSink {
    bool begin(const ExportStart& s) override
    {
        start = s;
        tracks.resize(s.tracks);
        returns.resize(s.returns);
        return true;
    }
    bool write(const ExportBlock& b) override
    {
        CHECK(b.first_frame == static_cast<std::int64_t>(master[0].size()));
        CHECK(b.tracks.size() == tracks.size());
        CHECK(b.returns.size() == returns.size());
        const auto add = [&](Stereo& to, const ExportStereo& from) {
            to[0].insert(to[0].end(), from.left, from.left + b.frames);
            to[1].insert(to[1].end(), from.right, from.right + b.frames);
        };
        add(master, b.master);
        for (std::size_t i = 0; i < tracks.size() && i < b.tracks.size(); ++i) {
            add(tracks[i], b.tracks[i]);
        }
        for (std::size_t i = 0; i < returns.size() && i < b.returns.size(); ++i) {
            add(returns[i], b.returns[i]);
        }
        return true;
    }

    ExportStart start;
    Stereo master;
    std::vector<Stereo> tracks;
    std::vector<Stereo> returns;
};

struct StemRendered {
    ExportResult result;
    StemSink sink;
};

StemRendered render_stems(const SetState& set, ExportSettings s, bool stems = true)
{
    s.stems = stems;
    StemRendered r;
    ExportRender exporter(set, s);
    r.result = exporter.run(r.sink);
    return r;
}

// The largest |tracks + returns - master| over both sides, the master read
// `shift` frames on; summed in MAIN's order (tracks, then the returns).
float sum_error(const StemSink& stems, const Stereo& master, std::size_t shift = 0)
{
    float err = 0.0f;
    for (std::size_t side = 0; side < 2; ++side) {
        for (std::size_t i = 0; i + shift < master[side].size(); ++i) {
            float sum = 0.0f;
            for (const Stereo& t : stems.tracks) {
                sum += t[side][i];
            }
            for (const Stereo& r : stems.returns) {
                sum += r[side][i];
            }
            err = std::max(err, std::abs(sum - master[side][i + shift]));
        }
    }
    return err;
}

bool same_samples(const Stereo& x, const Stereo& y)
{
    for (std::size_t side = 0; side < 2; ++side) {
        if (x[side].size() != y[side].size() ||
            std::memcmp(x[side].data(), y[side].data(), x[side].size() * sizeof(float)) != 0) {
            return false;
        }
    }
    return true;
}

float max_difference(const Stereo& x, const Stereo& y)
{
    float d = x[0].size() == y[0].size() && x[1].size() == y[1].size() ? 0.0f : 1.0f;
    for (std::size_t side = 0; side < 2; ++side) {
        for (std::size_t i = 0; i < x[side].size() && i < y[side].size(); ++i) {
            d = std::max(d, std::abs(x[side][i] - y[side][i]));
        }
    }
    return d;
}

// No modulation on the master (its fader stays at 0 dB).
SetState no_master_mod(SetState s)
{
    std::erase_if(s.modulators.assignments,
                  [](const ModAssignment& a) { return a.target.domain == ModDomain::master; });
    return s;
}

SetState master_off(SetState s)
{
    s.master.comp.on = false;
    s.master.limit_on = false;
    return s;
}

} // namespace

TEST_CASE("export stems: tracks plus returns sum to the master's input", "[export]")
{
    // Sends to both returns (POST and PRE, DELAY and REVERB ringing on),
    // a track compressor, pans and a MUTEd track, with the master COMP
    // reducing and LIMIT on, or both OFF.
    const ExportSettings s = settings(ExportRange::song(), ExportTail::fixed(0.5));
    {
        // And the modulators (Level, sends, the returns' DELAY / REVERB /
        // Level: the mixer's modulated paths), the master OFF.
        const StemRendered mod = render_stems(master_off(no_master_mod(make_set(true, true).state)), s);
        REQUIRE(mod.result.status == ExportStatus::done);
        const float err = sum_error(mod.sink, mod.sink.master);
        UNSCOPED_INFO("tracks + returns - master, modulated, COMP and LIMIT OFF: " << err);
        CHECK(err <= 1e-6f);
        CHECK(peak(mod.sink.returns[0][0], 0, mod.sink.master[0].size()) > 0.01f);
    }
    // Without the modulators: the limiter's latency moves the engine's
    // block lines (it is rendered first, in blocks of its own), and the
    // modulation sub-blocks and the synced DELAY's time are taken per
    // block, so with LIMIT on and OFF a set's mix differs by float rounding
    // (the DELAY), or more with modulators, stems or not.
    const SetState on_set = make_set(false, true).state;
    const SetState off_set = master_off(on_set);
    const StemRendered on = render_stems(on_set, s);
    const StemRendered off = render_stems(off_set, s);
    REQUIRE(on.result.status == ExportStatus::done);
    REQUIRE(off.result.status == ExportStatus::done);
    CHECK(on.sink.start.tracks == EngineConfig{}.tracks);
    CHECK(on.sink.start.returns == return_count);
    REQUIRE(on.sink.tracks.size() == EngineConfig{}.tracks);
    REQUIRE(on.sink.returns.size() == return_count);
    REQUIRE(on.sink.tracks[0][0].size() == on.sink.master[0].size());
    REQUIRE(on.sink.returns[1][1].size() == on.sink.master[1].size());

    // COMP and LIMIT OFF: the master is the stems' sum.
    const float err_off = sum_error(off.sink, off.sink.master);
    UNSCOPED_INFO("tracks + returns - master, COMP and LIMIT OFF: " << err_off);
    CHECK(err_off <= 1e-6f);

    // The master's input doesn't depend on the master: with COMP and LIMIT
    // on the stems are the same samples (the tracks bit for bit; the DELAY
    // within rounding, above), shifted by the limiter's latency as the
    // master is, so they still sum to its input (the master OFF).
    for (std::size_t t = 0; t < on.sink.tracks.size(); ++t) {
        CHECK(same_samples(on.sink.tracks[t], off.sink.tracks[t]));
    }
    CHECK(max_difference(on.sink.returns[0], off.sink.returns[0]) <= 1e-6f);
    CHECK(same_samples(on.sink.returns[1], off.sink.returns[1]));
    const float err_on = sum_error(on.sink, off.sink.master);
    UNSCOPED_INFO("tracks + returns - master's input, COMP and LIMIT ON: " << err_on);
    CHECK(err_on <= 1e-6f);
    CHECK_FALSE(same_samples(on.sink.master, off.sink.master)); // the master COMP works on it

    // The pans, the sends and the returns are heard in them.
    const std::size_t end = on.sink.master[0].size();
    CHECK(peak(on.sink.tracks[0][1], 0, bar) > 1.2f * peak(on.sink.tracks[0][0], 0, bar));
    CHECK(peak(on.sink.tracks[1][0], 0, bar) > 1.2f * peak(on.sink.tracks[1][1], 0, bar));
    CHECK(peak(on.sink.returns[0][0], 0, end) > 0.01f);
    CHECK(peak(on.sink.returns[1][0], 0, end) > 0.01f);
    // The REVERB rings on after the last bar line.
    CHECK(peak(on.sink.returns[1][0], 3 * bar, end) > 0.001f);
}

TEST_CASE("export stems: lined up with the master after the limiter's latency", "[export]")
{
    // LIMIT on (the master COMP OFF) and not reducing: the master is the
    // stems' sum delayed by the lookahead, which the export takes off both.
    SetState set = no_master_mod(make_set(false, true).state);
    set.master.comp.on = false;
    REQUIRE(set.master.limit_on);
    for (SetChannel& c : set.channels) {
        c.level_db -= 12.0f; // far below the ceiling
    }
    {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        REQUIRE(engine.restore_set(set));
        CHECK(engine.output_latency() > 0);
    }
    const StemRendered r = render_stems(set, settings(ExportRange::song(), ExportTail::fixed(0.2)));
    REQUIRE(r.result.status == ExportStatus::done);
    CHECK(peak(r.sink.master[0], 0, r.sink.master[0].size()) > 0.02f);
    const float err = sum_error(r.sink, r.sink.master);
    UNSCOPED_INFO("tracks + returns - master, LIMIT ON (not reducing): " << err);
    CHECK(err <= 1e-6f);
    // A frame off, the DC notes' edges don't line up.
    CHECK(sum_error(r.sink, r.sink.master, 1) > 0.01f);
}

TEST_CASE("export stems: silent tracks are reported", "[export]")
{
    const StemRendered r =
        render_stems(make_set(false, true).state, settings(ExportRange::song(), ExportTail::fixed(0.2)));
    REQUIRE(r.result.status == ExportStatus::done);
    REQUIRE(r.result.track_peaks.size() == EngineConfig{}.tracks);
    REQUIRE(r.result.return_peaks.size() == return_count);
    CHECK(r.result.track_peaks[0] > 0.01f);
    CHECK(r.result.track_peaks[1] > 0.01f);
    CHECK(r.result.track_peaks[2] == 0.0f); // MUTEd: its clip plays, nothing reaches MAIN
    for (std::size_t t = 3; t < r.result.track_peaks.size(); ++t) {
        CHECK(r.result.track_peaks[t] == 0.0f); // nothing on them
    }
    CHECK(r.result.return_peaks[0] > 0.0f);
    CHECK(r.result.return_peaks[1] > 0.0f);
    // The peaks are the handed-out samples'.
    const std::size_t end = r.sink.master[0].size();
    CHECK(r.result.track_peaks[1] == std::max(peak(r.sink.tracks[1][0], 0, end), peak(r.sink.tracks[1][1], 0, end)));
}

TEST_CASE("export stems: a track silenced by a solo has a silent stem", "[export][solo]")
{
    // Issue #176 (ADR 0203): the set renders as captured, solo included.
    SetState set = master_off(no_master_mod(make_set(false, true).state));
    REQUIRE(set.channels.size() > 2);
    set.channels[0].solo = true;
    set.channels[2].solo = true; // soloed but MUTEd: still silent
    const StemRendered r = render_stems(set, settings(ExportRange::song(), ExportTail::fixed(0.2)));
    REQUIRE(r.result.status == ExportStatus::done);
    CHECK(r.result.track_peaks[0] > 0.01f);
    CHECK(r.result.track_peaks[1] == 0.0f); // silenced: its clip plays, nothing reaches MAIN
    CHECK(r.result.track_peaks[2] == 0.0f);
    CHECK(r.result.return_peaks[0] > 0.0f); // track 0's sends, through the returns
    CHECK(r.result.return_peaks[1] > 0.0f);
    const float err = sum_error(r.sink, r.sink.master);
    UNSCOPED_INFO("tracks + returns - master, track 0 soloed: " << err);
    CHECK(err <= 1e-6f);
}

TEST_CASE("export stems: off, the master is as without them", "[export]")
{
    // Stems on or off, the same master bit for bit; off, the blocks carry
    // no stems and the result no peaks (and an export without stems is the
    // set played in a plain engine: "an export equals the set played").
    const SetState set = make_set(true, true).state;
    const ExportSettings s = settings(ExportRange::song(), ExportTail::fixed(0.3));
    const StemRendered off = render_stems(set, s, false);
    const StemRendered on = render_stems(set, s, true);
    REQUIRE(off.result.status == ExportStatus::done);
    REQUIRE(on.result.status == ExportStatus::done);
    CHECK(same_samples(off.sink.master, on.sink.master));
    CHECK(peak(off.sink.master[0], 0, off.sink.master[0].size()) > 0.05f);
    CHECK(off.sink.start.tracks == 0);
    CHECK(off.sink.start.returns == 0);
    CHECK(off.sink.tracks.empty());
    CHECK(off.result.track_peaks.empty());
    CHECK(off.result.return_peaks.empty());
}

TEST_CASE("export stems: the offline engine's blocks don't allocate or lock", "[export][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        const TestSet t = make_set(true, true);
        pun::test::ViolationLog log;
        ExportSettings s = settings(ExportRange::step_alone(0), ExportTail::fixed(0.1));
        s.violation_handler = &pun::test::ViolationLog::record;
        s.violation_context = &log;
        const StemRendered r = render_stems(t.state, s);
        CHECK(r.result.status == ExportStatus::done);
        CHECK(r.result.frames == 2 * bar + 4800);
        CHECK(r.result.track_peaks.size() == EngineConfig{}.tracks);
        CHECK(log.total() == 0);
    }
}
