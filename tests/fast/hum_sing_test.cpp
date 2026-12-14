// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HUM's SING (issue #357, ADR 0375, 0385), without a window or a device: the
// engine rendered offline with a made-up voice on its inputs, heard `latency`
// frames after it was sung (as take_test does). Channel 2 carries the frame
// each sample was played at (a ramp too slow to hear), so the recording's first and last samples show
// where it was cut. 48 kHz; bar lines at 0, 96000, ... at 120.

#include <pun/engine/engine.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/hum_sing.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::Engine;
using pun::engine::TrackSource;
using pun::ui::HumFrom;
using pun::ui::HumPhase;
using pun::ui::HumPreview;
using pun::ui::HumSinger;
using pun::ui::HumSource;
using pun::ui::SingPhase;
using pun::ui::ViewModel;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t bar = 96000; // at 120
constexpr std::int64_t latency = 1440;
constexpr float ramp_step = 1.0f / 16777216.0f; // exact in a float

pun::engine::EngineConfig manual_config()
{
    pun::engine::EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A voice on beats 1 to 4 of every bar at 120 (D3 F3 G#3 E3), each 0.4 s.
float voice(std::int64_t frame)
{
    static constexpr double pitches[] = {62.0, 65.0, 68.0, 64.0};
    if (frame < 0) {
        return 0.0f;
    }
    const std::int64_t beat = frame / 24000;
    const double in = static_cast<double>(frame % 24000) / rate;
    if (in >= 0.4) {
        return 0.0f;
    }
    const double hz = 440.0 * std::exp2((pitches[beat % 4] - 69.0) / 12.0);
    double v = 0.0;
    for (int k = 1; k <= 6; ++k) {
        v += std::sin(2.0 * std::numbers::pi * k * hz * in) / k;
    }
    return static_cast<float>(0.2 * v * std::clamp(std::min(in / 0.015, (0.4 - in) / 0.03), 0.0, 1.0));
}

struct Studio {
    Engine engine{manual_config()};
    ViewModel model{engine, [this](const pun::engine::Command& c) { return engine.push_command(c); }};
    HumSinger singer;
    std::int64_t now = 0;
    std::uint32_t block = 512;
    std::function<float(std::int64_t)> sing = voice;
    std::vector<float> out; // MAIN's left
    std::optional<HumSource> sung;

    Studio()
    {
        engine.prepare(rate, 512);
        engine.set_input_latency(latency);
        model.report_input_channels(2);
        REQUIRE(model.set_track_source(0, TrackSource::stereo(0)));
        run(512);
    }
    void run(std::int64_t frames)
    {
        std::vector<float> in[2] = {std::vector<float>(block), std::vector<float>(block)};
        std::vector<float> l(block), r(block);
        for (const std::int64_t end = now + frames; now < end;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, end - now));
            for (std::uint32_t i = 0; i < n; ++i) {
                in[0][i] = sing(now + i - latency);
                in[1][i] = static_cast<float>(now + i - latency) * ramp_step;
            }
            const float* inputs[] = {in[0].data(), in[1].data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 2, outputs, 2, n);
            (void)engine.copy_takes();
            now += n;
            out.insert(out.end(), l.begin(), l.begin() + n);
            (void)model.update(static_cast<double>(now) / 48.0);
            if (auto s = singer.update(model)) {
                CHECK_FALSE(sung); // one recording, once
                sung = std::move(s);
            }
        }
    }
    void run_to(std::int64_t frame) { run(frame - now); }
    [[nodiscard]] pun::ui::SingView view() const { return singer.view(model, 4, "T01"); }
};

// The frames the recording's first and last samples were played at.
void check_range(const HumSource& s, std::int64_t from, std::int64_t to)
{
    REQUIRE(s.sound);
    REQUIRE(s.sound->frames() == to - from);
    CHECK(s.start == 0);
    CHECK(s.end == to - from);
    const float* ramp = s.sound->channel(1);
    CHECK(ramp[0] == static_cast<float>(from) * ramp_step);
    CHECK(ramp[to - from - 1] == static_cast<float>(to - 1) * ramp_step);
}

void find(HumPreview& p, HumSource source)
{
    p.open(std::move(source), 120.0, 4);
    REQUIRE(p.finder().wait(std::chrono::seconds(30)));
    REQUIRE(p.update(120.0, 4));
}

} // namespace

TEST_CASE("hum sing: playing, it records the bars from the next bar line, the notes in their place, the rest untouched",
          "[ui][hum][sing]")
{
    const std::uint32_t bars = GENERATE(1u, 2u, 4u, 8u);
    INFO(bars);
    Studio s;
    s.block = bars == 2 ? 100 : 512; // bar lines inside and on a block's edge
    pun::engine::SamplerZone zone;
    zone.source = pun::engine::Sample::make_mono(rate, std::vector<float>(1000, 0.0f));
    zone.sample = zone.source;
    REQUIRE(s.model.publish_zone(0, zone));
    REQUIRE(s.model.play());
    s.run_to(bar + bar / 2); // playing, half a bar in
    REQUIRE(s.model.state().transport.playing);
    REQUIRE(s.model.press_take_rec(0)); // REC runs: it goes on
    s.run(1000);
    REQUIRE(s.model.state().tracks[0].take_recording);

    const auto revision = s.engine.set_revision();
    const auto serial = s.model.shape().serial;
    REQUIRE(s.singer.start(s.model, bars, "T01"));
    CHECK(s.singer.phase() == SingPhase::waiting);
    CHECK(s.view().beats_left == 2);
    CHECK(pun::ui::sing_status_text(s.view()) == "WAITING FOR THE BEAT");
    CHECK(s.view().input == "IN 1-2");
    s.run_to(2 * bar + 4800);
    REQUIRE(s.singer.phase() == SingPhase::recording);
    CHECK(s.view().bars_left == bars);
    CHECK(s.view().level > 0.0f);
    const std::int64_t end = (2 + std::int64_t{bars}) * bar;
    s.run_to(2 * bar + bars * bar / 2);
    CHECK(s.view().progress == Approx(0.5).margin(0.02));
    CHECK(s.view().wave.size() == Approx(bars * 100.0).margin(5.0));
    s.run_to(end - 512);
    CHECK(pun::ui::sing_left_text(s.view()) == "LAST BAR");
    s.run_to(end + latency - 600);
    CHECK_FALSE(s.sung); // the last frames sung are still on their way
    s.run(1200);
    REQUIRE(s.sung);
    CHECK_FALSE(s.singer.active());
    check_range(*s.sung, 2 * bar, end);
    CHECK(s.sung->from == HumFrom::sing);
    CHECK(s.sung->tempo_bpm == Approx(120.0));
    CHECK(s.sung->beats == bars * 4.0);

    HumPreview p;
    find(p, *s.sung);
    REQUIRE(p.phase() == HumPhase::notes);
    CHECK(p.clip().beats == bars * 4);
    REQUIRE(p.clip().notes.size() == bars * 4);
    for (std::size_t i = 0; i < p.clip().notes.size(); ++i) {
        CHECK(p.clip().notes[i].start == static_cast<pun::engine::ClipTick>(i) * pun::engine::ticks_per_beat);
        CHECK(p.clip().notes[i].pitch == std::vector<int>{62, 65, 68, 64}[i % 4]);
    }
    CHECK(p.take().notes[0].start == Approx(0.0).margin(0.03)); // the latency is out

    // The sound, its take, the set and the transport are as they were.
    CHECK(s.engine.set_revision() == revision);
    CHECK(s.engine.clip_store().size() == 0);
    CHECK(s.model.shape().serial == serial);
    CHECK(s.model.shape().zone.source == zone.source);
    CHECK(s.model.state().tracks[0].take_recording);
    CHECK_FALSE(s.engine.last_take(0).taken);
    CHECK(s.model.state().transport.playing);

    // KEEP is what changes the set.
    const auto id = pun::ui::keep_hum_clip(s.model, p);
    REQUIRE(id != pun::engine::no_clip);
    CHECK(s.engine.set_revision() != revision);
    CHECK(s.model.clip(id)->name() == "HUM");
}

TEST_CASE("hum sing: stopped, a bar of clicks, then bar 1; the transport isn't started", "[ui][hum][sing][click]")
{
    Studio s;
    s.engine.set_master_limit_on(false);
    s.run_to(30000); // beat 2 of bar 0
    const auto revision = s.engine.set_revision();
    REQUIRE(s.singer.start(s.model, 2, "T01"));
    CHECK(s.view().beats_left == 7); // the rest of this bar and the count-in
    CHECK(pun::ui::sing_status_text(s.view()) == "WAITING FOR THE BEAT");
    s.run_to(bar + 1000);
    CHECK(s.view().beats_left == 4);
    CHECK(pun::ui::sing_status_text(s.view()) == "COUNT-IN");
    s.run_to(2 * bar + 1000);
    CHECK(s.singer.phase() == SingPhase::recording);
    s.run_to(5 * bar);
    REQUIRE(s.sung);
    check_range(*s.sung, 2 * bar, 4 * bar);
    CHECK(s.engine.transport_mode() == Engine::transport_stopped);
    CHECK(s.engine.set_revision() == revision);
    // The click: every beat from the count-in to the last bar line, no other.
    for (std::int64_t k = 0; k < 20; ++k) {
        INFO("beat " << k);
        const auto at = s.out.begin() + static_cast<std::ptrdiff_t>(k * 24000);
        const float peak = *std::max_element(at, at + 2000);
        CHECK((peak > 0.1f) == (k >= 4 && k < 16));
    }
}

TEST_CASE("hum sing: cancelled and once more; another length while it waits", "[ui][hum][sing]")
{
    Studio s;
    s.run_to(1000);
    REQUIRE(s.singer.start(s.model, 8, "T01"));
    s.singer.set_bars(s.model, 2);
    s.run_to(2 * bar + 20000);
    REQUIRE(s.singer.phase() == SingPhase::recording);
    s.singer.set_bars(s.model, 4); // too late
    CHECK(s.view().bars == 2);
    s.singer.cancel(s.model);
    CHECK_FALSE(s.singer.active());
    CHECK_FALSE(s.view().problem);
    const auto quiet = s.out.size() + 24000;
    s.run_to(4 * bar + 1000);
    CHECK_FALSE(s.sung);
    CHECK(*std::max_element(s.out.begin() + static_cast<std::ptrdiff_t>(quiet), s.out.end()) < 0.001f); // no click

    // AGAIN, and again while it records: from the start each time.
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    s.run_to(6 * bar + 5000);
    REQUIRE(s.singer.phase() == SingPhase::recording);
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    CHECK(s.singer.phase() == SingPhase::waiting);
    s.run_to(9 * bar + 5000);
    REQUIRE(s.sung);
    check_range(*s.sung, 8 * bar, 9 * bar);
}

TEST_CASE("hum sing: pressed on a bar line's heels the count-in is whole", "[ui][hum][sing]")
{
    Studio s;
    s.run_to(bar - 1024); // 21 ms before bar 1
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    s.run_to(2 * bar + 512);
    CHECK(s.singer.phase() == SingPhase::waiting);
    CHECK(s.view().beats_left == 4);
    s.run_to(5 * bar);
    REQUIRE(s.sung);
    check_range(*s.sung, 3 * bar, 4 * bar);
}

TEST_CASE("hum sing: STOP while it records, and a tempo changed meanwhile", "[ui][hum][sing]")
{
    Studio s;
    REQUIRE(s.model.play());
    s.run_to(bar + 1000);
    REQUIRE(s.singer.start(s.model, 2, "T01"));
    s.run_to(2 * bar + 30000);
    REQUIRE(s.model.stop());
    REQUIRE(s.model.set_tempo(60.0)); // from beat 3 of the first bar recorded
    s.run_to(2 * bar + 2 * 24000 + 6 * 48000 + 5000);
    REQUIRE(s.sung);
    check_range(*s.sung, 2 * bar, 2 * bar + 2 * 24000 + 6 * 48000);
    CHECK(s.sung->beats == 8.0);
    CHECK(s.sung->tempo_bpm == Approx(8.0 * 60.0 / 7.0)); // on average: the bars fill the clip
    HumPreview p;
    find(p, *s.sung);
    CHECK(p.clip().beats == 8);
}

TEST_CASE("hum sing: 3/4", "[ui][hum][sing]")
{
    Studio s;
    REQUIRE(s.model.set_beats_per_bar(3));
    s.run_to(bar + 1000); // 3/4 from the bar line at 96000
    REQUIRE(s.model.state().transport.beats_per_bar == 3);
    REQUIRE(s.singer.start(s.model, 2, "T01"));
    s.run_to(bar + 5 * 72000);
    REQUIRE(s.sung);
    check_range(*s.sung, bar + 2 * 72000, bar + 4 * 72000);
    CHECK(s.sung->beats == 6.0);
    CHECK(s.sung->tempo_bpm == Approx(120.0));
}

TEST_CASE("hum sing: the input gone while it records, nothing is kept and it says so", "[ui][hum][sing]")
{
    const int how = GENERATE(0, 1, 2, 3);
    INFO(how);
    Studio s;
    REQUIRE(s.model.play());
    s.run_to(bar + 1000);
    REQUIRE(s.singer.start(s.model, 2, "T01"));
    s.run_to(2 * bar + 20000);
    REQUIRE(s.singer.phase() == SingPhase::recording);
    switch (how) {
    case 0: s.model.report_input_channels(-1); break;                   // unplugged
    case 1: s.model.report_input_channels(1); break;                    // another device, fewer inputs
    case 2: s.engine.prepare(44100.0, 512); break;                      // another device
    default: REQUIRE(s.model.set_track_source(0, TrackSource::mono(0))); // another input picked
    }
    s.run(512);
    CHECK_FALSE(s.singer.active());
    const auto v = s.view();
    REQUIRE(v.problem);
    CHECK_FALSE(v.problem->title.empty());
    if (how >= 2) {
        CHECK(v.problem->title == "THE INPUT WENT AWAY");
    }
    CHECK(v.problem->settings);
    s.run(4 * bar);
    CHECK_FALSE(s.sung);
    CHECK(s.engine.clip_store().size() == 0);
    // Back: it records.
    s.model.report_input_channels(2);
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    CHECK_FALSE(s.view().problem);
}

TEST_CASE("hum sing: silence is said at once, not looked through for notes", "[ui][hum][sing]")
{
    Studio s;
    REQUIRE(s.model.set_track_source(0, TrackSource::mono(0)));
    s.sing = [](std::int64_t) { return 0.0001f; };
    s.run(1000);
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    s.run_to(4 * bar);
    CHECK_FALSE(s.sung);
    REQUIRE(s.view().problem);
    CHECK(s.view().problem->title == "NOTHING CAME IN ON IN 1");
    CHECK(s.view().problem->settings);
}

TEST_CASE("hum sing: no input says why and what to do", "[ui][hum][sing]")
{
    Studio s;
    const auto title = [&] { return pun::ui::sing_problem(s.model.state(), "T01").value_or(pun::ui::SingProblem{}).title; };
    CHECK(title().empty());
    s.model.report_input_channels(-1);
    CHECK(title() == "NO AUDIO DEVICE IS OPEN");
    CHECK_FALSE(s.singer.start(s.model, 4, "T01"));
    CHECK_FALSE(s.singer.active());
    REQUIRE(s.view().problem);
    s.model.report_input_channels(0);
    CHECK(title() == "THE AUDIO DEVICE HAS NO INPUT");
    s.model.report_input_channels(2);
    s.model.report_input_refused(true);
    CHECK(title() == pun::ui::input_refused_status);
    s.model.report_input_refused(false);
    REQUIRE(s.model.set_track_source(0, TrackSource::stereo(2)));
    CHECK(title() == "IN 3-4 ISN'T ON THIS DEVICE");
    REQUIRE(s.model.set_track_source(0, TrackSource::master()));
    CHECK(title() == "NO TRACK LISTENS TO AN INPUT");
    CHECK_FALSE(s.singer.start(s.model, 4, "T01"));
    // Another track has one: its input is used, its source not touched.
    REQUIRE(s.model.set_track_source(3, TrackSource::mono(1)));
    CHECK(title().empty());
    CHECK(pun::ui::sing_track(s.model.state(), 0) == std::size_t{3});
    CHECK(s.view().input == "IN 2");
    s.run(1000);
    const auto revision = s.engine.set_revision();
    CHECK(s.singer.start(s.model, 1, "T01"));
    CHECK(s.engine.set_revision() == revision);
    s.singer.cancel(s.model);
}

TEST_CASE("hum sing: on a track with nothing loaded KEEP's clip sounds once there is a sound", "[ui][hum][sing]")
{
    Studio s;
    REQUIRE_FALSE(s.model.state().tracks[0].has_sound);
    REQUIRE(s.singer.start(s.model, 1, "T01"));
    s.run_to(4 * bar);
    REQUIRE(s.sung);
    HumPreview p;
    find(p, *s.sung);
    const auto id = pun::ui::keep_hum_clip(s.model, p);
    REQUIRE(id != pun::engine::no_clip);
    s.run(512);
    CHECK(s.model.clip_bar().clip == id);
    pun::engine::SamplerZone zone;
    std::vector<float> x(48000);
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = 0.5f * static_cast<float>(std::sin(0.05 * static_cast<double>(i)));
    }
    zone.source = pun::engine::Sample::make_mono(rate, x);
    zone.sample = zone.source;
    REQUIRE(s.model.publish_zone(0, zone));
    REQUIRE(s.model.launch_clip_on(0, id));
    REQUIRE(s.model.play());
    s.run(bar);
    const auto from = s.out.size();
    s.run(bar);
    CHECK(*std::max_element(s.out.begin() + static_cast<std::ptrdiff_t>(from), s.out.end()) > 0.05f);
}

TEST_CASE("hum sing: the words", "[ui][hum][sing]")
{
    pun::ui::SingView v;
    CHECK(pun::ui::sing_status_text(v).empty());
    CHECK(pun::ui::sing_invitation(v)[0] == "TAP SING: ONE BAR OF CLICKS, THEN 4 BARS ARE RECORDED.");
    v.playing = true;
    v.bars = 1;
    CHECK(pun::ui::sing_invitation(v)[0] == "TAP SING: 1 BAR IS RECORDED FROM THE NEXT BAR LINE.");
    CHECK(pun::ui::sing_from_note(v).starts_with("WEAR HEADPHONES"));
    v.input = "IN 1";
    CHECK(pun::ui::sing_from_note(v).starts_with("IN 1. WEAR HEADPHONES"));
    v.phase = SingPhase::recording;
    v.bars_left = 3;
    CHECK(pun::ui::sing_left_text(v) == "3 BARS LEFT");
    v.bars_left = 0;
    CHECK(pun::ui::sing_left_text(v).empty());
    const auto demo = pun::ui::demo_sing_view(SingPhase::recording);
    CHECK(demo.phase == SingPhase::recording);
    CHECK(demo.wave.size() > 100);
}
