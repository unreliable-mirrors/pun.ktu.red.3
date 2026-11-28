// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Track sources and the always-listening rolling buffer (issue #13, ADR
// 0021): offline, with known signals fed through render()'s inputs. The
// input ramps carry their own frame number (exact in a float up to 2^24),
// so any lost, doubled or shifted frame shows up.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/listen_buffer.hpp>
#include <pun/engine/track.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::ListenBuffer;
using pun::engine::SourceKind;
using pun::engine::TrackSource;
using pun::test::ViolationLog;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;

// Input channel c at absolute frame f.
float ramp(std::uint32_t c, std::int64_t f)
{
    const auto v = static_cast<float>(f % (1 << 24));
    return c == 0 ? v : c == 1 ? -v : v + 0.5f;
}

std::vector<Event> drain(Engine& engine)
{
    std::vector<Event> events;
    Event e{};
    while (engine.pop_event(e)) {
        events.push_back(e);
    }
    return events;
}

// Feeds `frames` frames of the three ramps through render(), in blocks of
// varying size (at most `block`), from absolute frame `start`. Returns the
// stereo output.
struct Rendered {
    std::vector<float> left, right;
};
Rendered feed(Engine& engine, std::int64_t start, std::int64_t frames, bool keep_output = false)
{
    Rendered out;
    std::vector<float> in[3];
    for (auto& v : in) {
        v.resize(block);
    }
    std::vector<float> l(block), r(block);
    std::int64_t done = 0;
    std::uint32_t k = 0;
    while (done < frames) {
        const std::uint32_t sizes[] = {block, 37, 256, 1, block, 500};
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[k++ % 6], frames - done));
        for (std::uint32_t c = 0; c < 3; ++c) {
            for (std::uint32_t i = 0; i < n; ++i) {
                in[c][i] = ramp(c, start + done + i);
            }
        }
        const float* inputs[] = {in[0].data(), in[1].data(), in[2].data()};
        float* outputs[] = {l.data(), r.data()};
        engine.render(inputs, 3, outputs, 2, n);
        if (keep_output) {
            out.left.insert(out.left.end(), l.begin(), l.begin() + n);
            out.right.insert(out.right.end(), r.begin(), r.begin() + n);
        }
        done += n;
        if (k % 64 == 0) {
            (void)drain(engine);
        }
    }
    (void)drain(engine);
    return out;
}

// True if buffer frames [from, from + n) hold input channel `c` (and c + 1
// for a stereo buffer) from absolute frame from + offset.
bool holds_ramp(const ListenBuffer& buffer, std::int64_t from, std::size_t n, std::uint32_t c, std::int64_t offset)
{
    std::vector<float> a(n), b(n);
    float* out[] = {a.data(), b.data()};
    if (!buffer.read(from, n, out)) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const auto f = from + offset + static_cast<std::int64_t>(i);
        if (a[i] != ramp(c, f) || (buffer.channels() == 2 && b[i] != ramp(c + 1, f))) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("listen buffer: holds the last frames, wraps, refuses what it does not hold", "[track][listen]")
{
    ListenBuffer buffer(2, 100, 16, rate);
    CHECK(buffer.capacity() == 116);
    CHECK(buffer.written() == 0);
    CHECK(buffer.available() == 0);
    float a[16], b[16];
    std::int64_t f = 0;
    for (int round = 0; round < 30; ++round) {
        const std::uint32_t n = 1 + static_cast<std::uint32_t>(round * 7) % 16;
        for (std::uint32_t i = 0; i < n; ++i) {
            a[i] = static_cast<float>(f + i);
            b[i] = -static_cast<float>(f + i);
        }
        const float* data[] = {a, b};
        buffer.write(data, n, 1000 + f);
        f += n;
    }
    REQUIRE(buffer.written() == f);
    CHECK(f > 116);
    CHECK(buffer.available() == 100);
    CHECK(buffer.start_time() == 1000);
    std::vector<float> l(100), r(100);
    float* out[] = {l.data(), r.data()};
    REQUIRE(buffer.read(f - 100, 100, out));
    for (std::size_t i = 0; i < 100; ++i) {
        CHECK(l[i] == static_cast<float>(f - 100 + static_cast<std::int64_t>(i)));
        CHECK(r[i] == -l[i]);
    }
    CHECK_FALSE(buffer.read(f - 101, 10, out)); // older than the last 100
    CHECK_FALSE(buffer.read(f - 5, 10, out));   // not written yet
    CHECK(buffer.read(f, 0, out));
    // A null channel writes silence; a null output is skipped.
    const float* silent[] = {a, nullptr};
    buffer.write(silent, 4, 0);
    float* left_only[] = {l.data(), nullptr};
    REQUIRE(buffer.read(f, 4, left_only));
    float* right_only[] = {nullptr, r.data()};
    REQUIRE(buffer.read(f, 4, right_only));
    CHECK(r[0] == 0.0f);
    CHECK(r[3] == 0.0f);
}

TEST_CASE("tracks start without a source or buffer; bad sources are refused", "[track][listen]")
{
    Engine engine;
    CHECK(engine.track_count() == 16); // issue #28
    CHECK(engine.listen_frames() == 0);
    CHECK(engine.track_status(0).source.kind == SourceKind::none);
    CHECK_FALSE(engine.set_track_source(16, TrackSource::mono(0)));
    CHECK_FALSE(engine.set_track_monitor(16, true));
    CHECK_FALSE(engine.set_track_source(0, TrackSource{SourceKind::input, 0, 3}));
    CHECK_FALSE(engine.set_track_source(0, TrackSource{SourceKind::master, 0, 1}));
    // Before prepare() a source is recorded, with no buffer yet.
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    CHECK(engine.track_status(0).source == TrackSource::stereo(0));
    CHECK(engine.track_status(0).buffer == nullptr);
    engine.prepare(rate, block);
    CHECK(engine.listen_frames() == 1440000);
    const auto s = engine.track_status(0);
    REQUIRE(s.buffer != nullptr);
    CHECK(s.buffer->channels() == 2);
    CHECK(s.buffer->held() == 1536000); // 30 s + the 2 s take copy margin (issue #14)
    CHECK(engine.track_status(1).buffer == nullptr);
}

TEST_CASE("an input track holds exactly the last 30 s (+ margin), after more and after less", "[track][listen]")
{
    Engine engine;
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_source(1, TrackSource::mono(2)));
    const auto stereo = engine.track_status(0).buffer;
    const auto mono = engine.track_status(1).buffer;
    REQUIRE(stereo != nullptr);
    REQUIRE(mono != nullptr);
    CHECK(mono->channels() == 1);
    const std::int64_t held = 1536000; // 30 s + the 2 s take copy margin, at 48 kHz
    CHECK(stereo->held() == static_cast<std::size_t>(held));

    SECTION("less than 30 s: everything since the source was set")
    {
        const std::int64_t frames = 10 * 48000 + 123;
        feed(engine, 0, frames);
        CHECK(stereo->written() == frames);
        CHECK(stereo->available() == frames);
        CHECK(stereo->start_time() == 0);
        CHECK(holds_ramp(*stereo, 0, static_cast<std::size_t>(frames), 0, 0));
        CHECK(holds_ramp(*mono, 0, static_cast<std::size_t>(frames), 2, 0));
        float x = 0.0f, y = 0.0f;
        float* out[] = {&x, &y};
        CHECK_FALSE(stereo->read(-1, 1, out));
        CHECK_FALSE(stereo->read(frames, 1, out));
    }
    SECTION("more than 32 s: exactly the last 32 s")
    {
        const std::int64_t frames = 33 * 48000 + 777;
        feed(engine, 0, frames);
        CHECK(stereo->written() == frames);
        CHECK(stereo->available() == held);
        CHECK(holds_ramp(*stereo, frames - held, static_cast<std::size_t>(held), 0, 0));
        CHECK(holds_ramp(*mono, frames - held, static_cast<std::size_t>(held), 2, 0));
        float x = 0.0f, y = 0.0f;
        float* out[] = {&x, &y};
        CHECK_FALSE(stereo->read(frames - held - 1, 1, out)); // 32 s + 1 frame ago
        CHECK(stereo->read(frames - held, 1, out));
        CHECK(x == ramp(0, frames - held));
    }
}

TEST_CASE("changing the source clears the buffer; the old one stays readable", "[track][listen]")
{
    Engine engine;
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    feed(engine, 0, 48000);
    const auto first = engine.track_status(0).buffer;
    REQUIRE(first->written() == 48000);

    // The same source again keeps it.
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    CHECK(engine.track_status(0).buffer == first);

    REQUIRE(engine.set_track_source(0, TrackSource::mono(1)));
    const auto second = engine.track_status(0).buffer;
    REQUIRE(second != nullptr);
    CHECK(second != first);
    CHECK(second->written() == 0);
    feed(engine, 48000, 1000);
    CHECK(second->written() == 1000);
    CHECK(second->start_time() == 48000); // engine sample time of its frame 0
    CHECK(holds_ramp(*second, 0, 1000, 1, 48000));
    CHECK(first->written() == 48000); // no longer written, still held by us
    CHECK(holds_ramp(*first, 0, 48000, 0, 0));

    // No live source: no buffer, nothing written.
    REQUIRE(engine.set_track_source(0, TrackSource::none()));
    CHECK(engine.track_status(0).buffer == nullptr);
    feed(engine, 49000, 1000);
    CHECK(second->written() == 1000);
}

TEST_CASE("prepare() again gives live tracks new buffers at the new rate", "[track][listen]")
{
    Engine engine;
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(3, TrackSource::master()));
    feed(engine, 0, 4800);
    const auto before = engine.track_status(3).buffer;
    engine.prepare(44100.0, 256);
    const auto after = engine.track_status(3).buffer;
    REQUIRE(after != nullptr);
    CHECK(after != before);
    CHECK(after->held() == 1411200); // 32 s at 44.1 kHz
    CHECK(after->sample_rate() == 44100.0);
    CHECK(after->written() == 0);
    CHECK(engine.listen_frames() == 1323000);
}

TEST_CASE("resampling from the master captures what was rendered, frame-aligned", "[track][listen]")
{
    Engine engine;
    pun::test::publish_a440(engine);
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    feed(engine, 0, 1000); // the master track starts listening later, at sample time 1000
    REQUIRE(engine.set_track_source(5, TrackSource::master()));
    // A monitored input is part of the master too.
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_track_monitor(0, true));
    REQUIRE(engine.push_command(Command::make_note_on(69, 0.8f, 300)));
    const Rendered out = feed(engine, 1000, 20000, true);

    const auto buffer = engine.track_status(5).buffer;
    REQUIRE(buffer != nullptr);
    REQUIRE(buffer->written() == 20000);
    CHECK(buffer->start_time() == 1000);
    std::vector<float> l(20000), r(20000);
    float* dst[] = {l.data(), r.data()};
    REQUIRE(buffer->read(0, 20000, dst));
    CHECK(l == out.left);
    CHECK(r == out.right);
    // The note is in it (from offset 300 of the first block), and so is the input.
    CHECK(std::any_of(l.begin(), l.end(), [&](float v) { return v != 0.0f; }));
    CHECK(l[100] == ramp(0, 1100));
}

TEST_CASE("monitor: an input track is heard through the master only when on", "[track][listen][monitor]")
{
    auto run = [](TrackSource source, bool monitor) {
        Engine engine;
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate, block);
        REQUIRE(engine.set_track_source(2, source));
        REQUIRE(engine.set_track_monitor(2, monitor));
        CHECK(engine.track_status(2).monitor == monitor);
        return feed(engine, 0, 4000, true);
    };
    const Rendered off = run(TrackSource::stereo(0), false);
    CHECK(std::all_of(off.left.begin(), off.left.end(), [](float v) { return v == 0.0f; }));
    const Rendered stereo = run(TrackSource::stereo(0), true);
    const Rendered mono = run(TrackSource::mono(2), true);
    const Rendered master = run(TrackSource::master(), true); // would feed back: not added
    for (std::int64_t f = 0; f < 4000; ++f) {
        const auto i = static_cast<std::size_t>(f);
        REQUIRE(stereo.left[i] == ramp(0, f));
        REQUIRE(stereo.right[i] == ramp(1, f));
        REQUIRE(mono.left[i] == ramp(2, f));
        REQUIRE(mono.right[i] == ramp(2, f));
        REQUIRE(master.left[i] == 0.0f);
    }
}

TEST_CASE("monitored input follows the master gain", "[track][listen][monitor]")
{
    Engine engine;
    engine.publish(pun::test::sampler_snapshot(pun::test::a440_sample(), 69, {}, 0.0, 0.5f));
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_track_monitor(0, true));
    const Rendered out = feed(engine, 0, 2000, true);
    CHECK(out.left[1500] == ramp(0, 1500) * 0.5f);
}

TEST_CASE("track levels: one event per live track and engine block, the source's peak", "[track][listen][level]")
{
    Engine engine;
    engine.prepare(rate, 64);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_source(4, TrackSource::mono(1)));
    std::vector<float> l(64, 0.0f), r(64, 0.0f), o(64);
    l[10] = -0.75f;
    r[20] = 0.5f;
    const float* inputs[] = {l.data(), r.data()};
    float* outputs[] = {o.data(), o.data()};
    engine.render(inputs, 2, outputs, 2, 64);
    engine.render(inputs, 1, outputs, 2, 32); // channel 1 missing: silence
    std::vector<Event> levels;
    for (const Event& e : drain(engine)) {
        if (e.type == EventType::track_level) {
            levels.push_back(e);
        }
    }
    REQUIRE(levels.size() == 4);
    CHECK(levels[0].payload.track_level.track == 0);
    CHECK(levels[0].payload.track_level.left == 0.75f);
    CHECK(levels[0].payload.track_level.right == 0.5f);
    CHECK(levels[0].sample_time == 0);
    CHECK(levels[1].payload.track_level.track == 4);
    CHECK(levels[1].payload.track_level.left == 0.5f);
    CHECK(levels[1].payload.track_level.right == 0.5f);
    CHECK(levels[2].sample_time == 64);
    CHECK(levels[2].payload.track_level.left == 0.75f);
    CHECK(levels[2].payload.track_level.right == 0.0f);
    CHECK(levels[3].payload.track_level.left == 0.0f);
    // The missing channel was written as silence.
    std::vector<float> got(32);
    float* dst[] = {got.data()};
    REQUIRE(engine.track_status(4).buffer->read(64, 32, dst));
    CHECK(got == std::vector<float>(32, 0.0f));
}

TEST_CASE("listening, monitoring and source changes run under the audio-thread guard without violations",
          "[track][listen][realtime][rt-guard]")
{
    ViolationLog log;
    std::atomic<std::int64_t> bad_reads{0};
    std::atomic<std::int64_t> good_reads{0};
    {
        EngineConfig config;
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.listen_seconds = 0.05; // small, so the readers race the writer around the ring
        Engine engine(config);
        pun::test::publish_a440(engine);
        engine.prepare(rate, 128);
        REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
        std::atomic<bool> stop{false};

        // Another thread changes sources and monitors and reads the ring
        // while the audio thread renders.
        std::thread control([&] {
            std::uint32_t i = 0;
            while (!stop.load()) {
                ++i;
                (void)engine.set_track_source(1 + i % 3, i % 2 == 0 ? TrackSource::master() : TrackSource::mono(2));
                (void)engine.set_track_monitor(1 + (i + 1) % 3, i % 4 < 2);
                const auto b = engine.track_status(0).buffer;
                const std::int64_t w = b->written();
                const std::int64_t n = std::min<std::int64_t>(w, 1024);
                std::vector<float> a(static_cast<std::size_t>(n)), c(static_cast<std::size_t>(n));
                float* out[] = {a.data(), c.data()};
                if (n > 0 && b->read(w - n, static_cast<std::size_t>(n), out)) {
                    ++good_reads;
                    for (std::int64_t k = 0; k < n; ++k) {
                        const std::int64_t f = w - n + k; // buffer frame = absolute frame (set at time 0)
                        if (a[static_cast<std::size_t>(k)] != ramp(0, f) || c[static_cast<std::size_t>(k)] != ramp(1, f)) {
                            ++bad_reads;
                            break;
                        }
                    }
                }
            }
        });
        std::vector<float> in[3];
        for (auto& v : in) {
            v.resize(128);
        }
        std::vector<float> l(128), r(128);
        std::int64_t f = 0;
        for (int b = 0; b < 4000; ++b) {
            for (std::uint32_t c = 0; c < 3; ++c) {
                for (std::uint32_t k = 0; k < 128; ++k) {
                    in[c][k] = ramp(c, f + k);
                }
            }
            if (b % 50 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(60 + b % 12), 0.5f));
            }
            const float* inputs[] = {in[0].data(), in[1].data(), in[2].data()};
            float* outputs[] = {l.data(), r.data()};
            {
                pun::engine::AudioThreadScope scope(engine.audio_thread_guard());
                engine.render(inputs, 3, outputs, 2, 128);
            }
            f += 128;
            (void)drain(engine);
        }
        stop.store(true);
        control.join();
    }
    CHECK(log.total() == 0);
    CHECK(bad_reads.load() == 0);
    CHECK(good_reads.load() > 0);
}
