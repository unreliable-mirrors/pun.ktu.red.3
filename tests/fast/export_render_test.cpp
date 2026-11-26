// EXPORT (issue #157, ADR 0008, 0182): an offline render of a set in an
// engine of its own. The ranges land on bar lines, the tail rules, the
// same set renders bit for bit the same (RANDOM modulators, an arpeggio's
// RANDOM and the pitch cache in play), cancel and progress from another
// thread, and a live engine rendering beside an export is not touched.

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
TestSet make_set(bool rich = false)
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
    t.a = engine.create_scene(scene_of({dc, sine}));
    t.b = engine.create_scene(scene_of({no_clip, fifth}));
    REQUIRE(engine.append_chain_step(t.a, 0, 2));
    REQUIRE(engine.append_chain_step(t.b, 1, 1));
    if (rich) {
        REQUIRE(pun::test::set_rich_modulators(engine));
        ModAssignment random_level; // M4 (RANDOM) on track 1's Level, so its SEED is heard
        random_level.modulator = 3;
        random_level.target = channel_address(1, ChannelParam::level);
        random_level.depth = 0.5f;
        random_level.polarity = ModPolarity::bi;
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
