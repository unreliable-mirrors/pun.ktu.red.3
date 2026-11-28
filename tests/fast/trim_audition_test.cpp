// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's trim audition (issue #106, ADR 0130, 0133): the region a held
// marker auditions (S / E: S..E raw; a loop marker: the loop with its
// X-Fade; the envelope's handles none), one push a frame towards what is
// held (start, move, stop; a refused push goes again next frame), the view
// model stopping an audition of a track no longer selected, and the
// HEARING line.

#include <pun/engine/engine.hpp>
#include <pun/ui/trim_audition.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Approx;
using pun::engine::AuditionRegion;
using pun::engine::SoundSlot;
using pun::ui::Handle;
using pun::ui::TrimAudition;

namespace {

constexpr double rate = 48000.0;

pun::engine::SamplerZone take_zone(std::size_t frames = 96000)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = 0.5f * static_cast<float>(std::sin(0.0123 * static_cast<double>(i)));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::seconds;
    z.shape.start = 4800;
    z.shape.end = 72000;
    z.loop.on = true;
    z.loop.start = 24000;
    z.loop.end = 48000;
    z.loop.crossfade_ms = 10.0;
    return z;
}

struct FakePort final : pun::ui::AuditionPort {
    struct Call {
        char op = '?'; // 's'tart, 'm'ove, 'x' stop
        std::size_t track = 0;
        SoundSlot sound = SoundSlot::a;
        AuditionRegion region;
    };
    std::vector<Call> calls;
    bool refuse = false;
    bool start(std::size_t track, SoundSlot sound, const AuditionRegion& region) override
    {
        calls.push_back({'s', track, sound, region});
        return !refuse;
    }
    bool move(std::int64_t start, std::int64_t end) override
    {
        calls.push_back({'m', 0, SoundSlot::a, {start, end}});
        return !refuse;
    }
    bool stop() override
    {
        calls.push_back({'x', 0, SoundSlot::a, {}});
        return !refuse;
    }
};

} // namespace

TEST_CASE("trim audition: S / E audition S..E raw, a loop marker the loop with its X-Fade, the envelope none",
          "[ui][shape][audition]")
{
    const auto zone = take_zone();
    const auto s = pun::ui::shape_sound(zone, SoundSlot::a);
    REQUIRE(s.shapeable);
    for (const auto h : {Handle::start, Handle::end}) {
        const auto r = pun::ui::audition_region(s, h);
        REQUIRE(r);
        CHECK(r->start == s.start);
        CHECK(r->end == s.end);
        CHECK(r->crossfade == 0.0);
    }
    for (const auto h : {Handle::loop_start, Handle::loop_end}) {
        const auto r = pun::ui::audition_region(s, h);
        REQUIRE(r);
        CHECK(r->start == 24000);
        CHECK(r->end == 48000);
        CHECK(r->crossfade == Approx(480.0)); // 10 ms at the source's 48 kHz
    }
    for (const auto h : {Handle::attack, Handle::decay, Handle::release, Handle::none}) {
        CHECK_FALSE(pun::ui::audition_region(s, h));
    }
    // The loop off: its markers are not there.
    auto off = zone;
    off.loop.on = false;
    CHECK_FALSE(pun::ui::audition_region(pun::ui::shape_sound(off, SoundSlot::a), Handle::loop_start));
    // No X-Fade: a raw wrap for the loop too.
    auto raw = zone;
    raw.loop.crossfade_ms = 0.0;
    CHECK(pun::ui::audition_region(pun::ui::shape_sound(raw, SoundSlot::a), Handle::loop_end)->crossfade == 0.0);
    // A sound without a source: its markers do not move, nothing auditions.
    auto plain = zone;
    plain.source = nullptr;
    CHECK_FALSE(pun::ui::audition_region(pun::ui::shape_sound(plain, SoundSlot::a), Handle::start));
    // B's own sound and loop (a 24 kHz B: the X-Fade in its frames).
    auto ab = zone;
    std::vector<float> bv(48000, 0.25f);
    ab.b.source = pun::engine::Sample::make_mono(24000.0, bv);
    ab.b.sample = ab.b.source;
    ab.b.loop.on = true;
    ab.b.loop.start = 1000;
    ab.b.loop.end = 9000;
    ab.b.loop.crossfade_ms = 20.0;
    const auto rb = pun::ui::audition_region(pun::ui::shape_sound(ab, SoundSlot::b), Handle::loop_start);
    REQUIRE(rb);
    CHECK(rb->start == 1000);
    CHECK(rb->end == 9000);
    CHECK(rb->crossfade == Approx(480.0));
}

TEST_CASE("trim audition: one push a frame (start, the newest move, stop); a refused one goes again",
          "[ui][shape][audition]")
{
    TrimAudition a;
    FakePort port;
    CHECK(a.apply(port)); // nothing held, nothing sent: no call
    CHECK(port.calls.empty());

    a.grab(2, SoundSlot::b, {100, 900, 0.0});
    CHECK(a.held());
    CHECK_FALSE(a.in_sync());
    CHECK(a.apply(port));
    REQUIRE(port.calls.size() == 1);
    CHECK(port.calls[0].op == 's');
    CHECK(port.calls[0].track == 2);
    CHECK(port.calls[0].sound == SoundSlot::b);
    CHECK(port.calls[0].region.start == 100);
    CHECK(port.calls[0].region.end == 900);
    CHECK(a.apply(port)); // in sync: no call
    CHECK(port.calls.size() == 1);

    // Several mouse moves between frames: one move, the newest.
    a.follow(150, 900);
    a.follow(200, 900);
    a.follow(250, 880);
    CHECK(a.apply(port));
    REQUIRE(port.calls.size() == 2);
    CHECK(port.calls[1].op == 'm');
    CHECK(port.calls[1].region.start == 250);
    CHECK(port.calls[1].region.end == 880);
    CHECK(a.sent()->region.crossfade == 0.0);

    // A full queue: the move is tried again next frame.
    a.follow(300, 880);
    port.refuse = true;
    CHECK_FALSE(a.apply(port));
    CHECK(a.sent()->region.start == 250);
    port.refuse = false;
    CHECK(a.apply(port));
    CHECK(port.calls.back().op == 'm');
    CHECK(port.calls.back().region.start == 300);
    CHECK(port.calls.size() == 4);

    // Released: a stop (again after a refusal), then nothing.
    a.release();
    CHECK_FALSE(a.held());
    port.refuse = true;
    CHECK_FALSE(a.apply(port));
    port.refuse = false;
    CHECK(a.apply(port));
    CHECK(port.calls.back().op == 'x');
    CHECK_FALSE(a.sent());
    const auto n = port.calls.size();
    CHECK(a.apply(port));
    CHECK(port.calls.size() == n);

    // A release and a new grab between two frames: the new start (it
    // replaces what plays), no stop.
    a.grab(0, SoundSlot::a, {10, 20, 0.0});
    CHECK(a.apply(port));
    a.release();
    a.grab(0, SoundSlot::a, {10, 20, 5.0});
    CHECK(a.apply(port));
    CHECK(port.calls.back().op == 's');
    CHECK(port.calls.back().region.crossfade == 5.0);
    CHECK(port.calls[port.calls.size() - 2].op == 's');

    // A refused start goes again too.
    a.release();
    CHECK(a.apply(port));
    a.grab(1, SoundSlot::a, {0, 64, 0.0});
    port.refuse = true;
    CHECK_FALSE(a.apply(port));
    CHECK_FALSE(a.sent());
    port.refuse = false;
    CHECK(a.apply(port));
    CHECK(port.calls.back().op == 's');
    CHECK(a.sent()->track == 1);
}

TEST_CASE("trim audition: through the view model to the engine; another track selected stops it",
          "[ui][shape][audition]")
{
    pun::engine::Engine engine;
    engine.prepare(rate, 256);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto zone = take_zone();
    REQUIRE(model.publish_zone(0, zone));
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(10))); // the shaped sound is live
    REQUIRE(model.select_track(0));
    double now = 0.0;
    std::vector<float> l(256);
    std::vector<float> r(256);
    const auto block = [&] {
        float* out[2] = {l.data(), r.data()};
        engine.render(nullptr, 0, out, 2, 256);
        now += 20.0;
        (void)model.update(now);
    };
    block();

    const auto s = pun::ui::shape_sound(zone, SoundSlot::a);
    model.trim_audition().grab(0, SoundSlot::a, *pun::ui::audition_region(s, Handle::start));
    CHECK(model.sync_audition());
    block();
    CHECK(model.audition_playing());
    CHECK_FALSE(model.audition_on_cue()); // no CUE: MAIN
    CHECK(l[0] == zone.source->channel(0)[4800]); // from S, raw
    CHECK(pun::ui::hearing_text(model.trim_audition().held(), model.audition_playing(), model.audition_on_cue()) ==
          "HEARING ON MAIN");

    // S moved: the read jumps there.
    model.trim_audition().follow(9600, 72000);
    CHECK(model.sync_audition());
    block();
    CHECK(l[0] == zone.source->channel(0)[9600]);

    // Another track selected: the audition is let go and stops (5 ms fade).
    REQUIRE(model.select_track(1));
    block();
    CHECK(model.sync_audition());
    CHECK_FALSE(model.trim_audition().held());
    CHECK_FALSE(model.trim_audition().sent());
    block();
    block();
    CHECK_FALSE(model.audition_playing());
}

TEST_CASE("trim audition: the HEARING line", "[ui][shape][audition]")
{
    CHECK(pun::ui::hearing_text(true, true, true) == "HEARING ON CUE");
    CHECK(pun::ui::hearing_text(true, true, false) == "HEARING ON MAIN");
    CHECK(pun::ui::hearing_text(true, false, true).empty());  // not playing yet
    CHECK(pun::ui::hearing_text(false, true, false).empty()); // let go (fading)
}
