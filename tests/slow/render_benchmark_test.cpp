// Render benchmark (issue #7, ADR 0003): CPU per voice and worst-case block
// time, offline, through the engine's real render path (Engine::render with
// 2 inputs and 2 outputs, as the device adapter calls it; no device).
//
// Every row of the report is one configuration (scenario, sample channels,
// resampler, voices, block size, sample rate). For each row the benchmark
// thread (pinned, raised priority) renders one warm-up run and then
// `runs` measured runs of the same notes, timing every Engine::render call
// with the high-resolution counter. Script commands, snapshot publishes and
// event draining happen between the timed calls.
//
// Gate (release builds only; debug builds report): for 64 voices at 128
// frames / 48 kHz, "worst" must be under 50% of the block duration
// (2.67 ms). worst = the smallest of the per-run maximum block times. Each
// run plays exactly the same notes, so a slow block caused by the engine
// shows up in every run's maximum, while a preemption or interrupt from the
// OS lands in a random run; the best run's maximum keeps the first and drops
// the second (ADR 0022). The pooled max and p99.9 are reported next to it.
//
// The report goes to stdout (run with `ctest -V` or tests_slow.exe
// "[benchmark]" to see it) and to render_benchmark.csv / input_benchmark.csv
// in the tests build directory. The CSV columns are stable: add new ones at
// the end, so later phases (the Phase 2 sinc resampler) compare like with
// like.

#include "support/benchmark.hpp"
#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/control_event.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

#ifndef PUN_BENCHMARK_OUTPUT_DIR
#define PUN_BENCHMARK_OUTPUT_DIR "."
#endif

using pun::engine::Command;
using pun::engine::ControlEvent;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::InputMapper;
using pun::engine::ProjectSnapshot;
using pun::engine::ResamplerKind;
using pun::engine::Sample;
using pun::test::Script;

namespace {

// Every resampler the benchmark runs. Phase 2 adds its sinc resampler here
// and every row is measured for it too.
struct ResamplerEntry {
    ResamplerKind kind;
    const char* name;
};
constexpr ResamplerEntry benchmark_resamplers[] = {
    {ResamplerKind::linear, "linear"},
};

enum class Kind {
    sustained, // `voices` notes held for the whole run, none runs out
    churn,     // dense random chords: voice stealing, releases, notes ending
    swaps,     // churn, plus a new snapshot published every few blocks
};

const char* kind_name(Kind k)
{
    switch (k) {
    case Kind::sustained: return "sustained";
    case Kind::churn: return "churn";
    case Kind::swaps: return "swaps";
    }
    return "?";
}

struct Row {
    Kind kind = Kind::sustained;
    bool stereo = false;
    ResamplerEntry resampler = benchmark_resamplers[0];
    std::uint32_t voices = 64;
    std::uint32_t block = 128;
    double rate = 48000.0;

    [[nodiscard]] bool gated() const noexcept { return voices == 64 && block == 128 && rate == 48000.0; }
};

struct Plan {
    int runs;       // measured runs (after one warm-up run)
    double seconds; // audio per run
};

struct Result {
    Row row;
    int runs = 0;
    std::size_t blocks_per_run = 0;
    double budget_us = 0.0;
    double mean_us = 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    double max_us = 0.0;   // pooled over every measured run
    double worst_us = 0.0; // gate statistic: smallest per-run maximum
    std::size_t worst_block = 0; // which block of the run that gives worst_us (0: the first, with the note ons)
    double run_max_median_us = 0.0;
    double run_mean_spread_pct = 0.0; // (slowest run mean / fastest run mean - 1)
    double average_voices = 0.0;      // active voices after each block, averaged
    double steals_per_run = 0.0;
    double publishes_per_run = 0.0;
    bool voices_as_expected = true;

    [[nodiscard]] double pct(double us) const noexcept { return 100.0 * us / budget_us; }
    [[nodiscard]] double realtime_factor() const noexcept { return budget_us / mean_us; }
    [[nodiscard]] double ns_per_voice_frame() const noexcept
    {
        return average_voices > 0.0 ? 1000.0 * mean_us / (average_voices * row.block) : 0.0;
    }
};

// One sample per channel layout, at 44.1 kHz (so every engine rate
// resamples), long enough that sustained notes (all below the root: rate
// < 1) never reach the end.
struct Samples {
    std::shared_ptr<const Sample> mono;
    std::shared_ptr<const Sample> stereo;
    std::shared_ptr<const Sample> stereo_alt; // for snapshot swaps

    Samples()
    {
        constexpr double rate = 44100.0;
        const auto frames = static_cast<std::size_t>(12.0 * rate);
        mono = pun::test::sine_sample(440.0, rate, 12.0, 0.02);
        stereo = Sample::make_stereo(rate, pun::test::sine_wave(440.0, rate, frames, 0.02),
                                     pun::test::sine_wave(444.4, rate, frames, 0.02));
        stereo_alt = Sample::make_stereo(rate, pun::test::sine_wave(330.0, rate, frames, 0.02),
                                         pun::test::sine_wave(333.3, rate, frames, 0.02));
    }
};

constexpr std::uint8_t sustained_root = 72;

Script sustained_script(std::uint32_t voices)
{
    Script s;
    for (std::uint32_t i = 0; i < voices; ++i) {
        s.push_back({static_cast<std::int64_t>(i), Command::make_note_on(static_cast<std::uint8_t>(40 + i % 32), 0.5f)});
    }
    return s;
}

// Dense playing: chords of 1-16 notes every 1.3-100 ms, notes held 0-1 s,
// one in ten left hanging. About 170 note ons a second, more than 64 voices
// can hold, so voices are stolen all the time. Same notes per second at any
// engine rate.
Script churn_script(double rate, std::int64_t frames, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    const auto at = [rate](double seconds) { return static_cast<std::int64_t>(seconds * rate); };
    Script s;
    std::int64_t t = 0;
    while (t < frames) {
        const int chord = std::uniform_int_distribution<int>(1, 16)(rng);
        for (int i = 0; i < chord; ++i) {
            const auto note = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(36, 96)(rng));
            const std::int64_t on = t + std::uniform_int_distribution<std::int64_t>(0, at(0.001))(rng);
            const std::int64_t len = std::uniform_int_distribution<std::int64_t>(1, at(1.0))(rng);
            s.push_back({on, Command::make_note_on(note, std::uniform_real_distribution<float>(0.05f, 1.0f)(rng))});
            if (std::uniform_int_distribution<int>(0, 9)(rng) != 0) {
                s.push_back({on + len, Command::make_note_off(note)});
            }
        }
        t += std::uniform_int_distribution<std::int64_t>(at(0.0013), at(0.1))(rng);
    }
    std::stable_sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    while (!s.empty() && s.back().time >= frames) {
        s.pop_back();
    }
    return s;
}

std::unique_ptr<ProjectSnapshot> snapshot_for(std::shared_ptr<const Sample> sample, std::uint8_t root,
                                              ResamplerKind resampler)
{
    auto s = pun::test::sampler_snapshot(std::move(sample), root);
    s->zone.resampler = resampler;
    return s;
}

Result run_row(const Row& row, const Plan& plan, const Samples& samples)
{
    Result r;
    r.row = row;
    r.runs = plan.runs;
    r.budget_us = 1e6 * row.block / row.rate;

    const auto blocks = static_cast<std::size_t>(std::llround(plan.seconds * row.rate / row.block));
    const auto frames = static_cast<std::int64_t>(blocks * row.block);
    r.blocks_per_run = blocks;

    EngineConfig config;
    config.command_capacity = 4096;
    Engine engine(config);
    const bool sustained = row.kind == Kind::sustained;
    const std::uint8_t root = sustained ? sustained_root : 60;
    const auto& sample = row.stereo ? samples.stereo : samples.mono;
    const auto& alt = row.stereo ? samples.stereo_alt : samples.mono;
    engine.publish(snapshot_for(sample, root, row.resampler.kind));
    const Script script = sustained ? sustained_script(row.voices) : churn_script(row.rate, frames, 7);

    // The device adapter's default layout: 2 inputs (quiet noise), 2 outputs.
    std::vector<float> in_l(row.block), in_r(row.block), out_l(row.block), out_r(row.block);
    {
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> noise(-0.001f, 0.001f);
        for (std::uint32_t i = 0; i < row.block; ++i) {
            in_l[i] = noise(rng);
            in_r[i] = noise(rng);
        }
    }
    const float* inputs[] = {in_l.data(), in_r.data()};
    float* outputs[] = {out_l.data(), out_r.data()};

    std::vector<double> times;
    times.reserve(blocks * static_cast<std::size_t>(plan.runs));
    std::vector<double> run_max;
    std::vector<double> run_mean;
    std::vector<std::size_t> run_worst_block;
    double voice_sum = 0.0;
    std::uint64_t steals = 0;
    std::uint64_t publishes = 0;
    constexpr std::size_t swap_every_blocks = 4;
    const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();

    for (int run = -1; run < plan.runs; ++run) { // run -1: warm-up, not recorded
        const bool measured = run >= 0;
        engine.prepare(row.rate, row.block);
        Event e{};
        while (engine.pop_event(e)) {
        }
        std::size_t next = 0;
        double sum = 0.0;
        double worst = 0.0;
        std::size_t worst_index = 0;
        for (std::size_t b = 0; b < blocks; ++b) {
            const auto block_start = static_cast<std::int64_t>(b * row.block);
            while (next < script.size() && script[next].time < block_start + row.block) {
                Command c = script[next].command;
                c.sample_offset = static_cast<std::uint32_t>(script[next].time - block_start);
                (void)engine.push_command(c); // capacity 4096: never full here
                ++next;
            }
            if (row.kind == Kind::swaps && b % swap_every_blocks == 0) {
                engine.publish(snapshot_for((b / swap_every_blocks) % 2 == 0 ? alt : sample, root,
                                            row.resampler.kind));
                publishes += measured ? 1 : 0;
            }
            const std::int64_t t0 = pun::test::bench_ticks();
            engine.render(inputs, 2, outputs, 2, row.block);
            const std::int64_t t1 = pun::test::bench_ticks();
            while (engine.pop_event(e)) {
            }
            if (!measured) {
                continue;
            }
            const double us = static_cast<double>(t1 - t0) * tick_us;
            times.push_back(us);
            sum += us;
            if (us > worst) {
                worst = us;
                worst_index = b;
            }
            voice_sum += engine.voices().active_voices();
        }
        if (!measured) {
            continue;
        }
        run_max.push_back(worst);
        run_worst_block.push_back(worst_index);
        run_mean.push_back(sum / static_cast<double>(blocks));
        steals += engine.voices().steals();
        if (sustained && engine.voices().active_voices() != row.voices) {
            r.voices_as_expected = false;
        }
    }

    const auto n = static_cast<double>(times.size());
    double total = 0.0;
    for (const double t : times) {
        total += t;
    }
    r.mean_us = total / n;
    std::sort(times.begin(), times.end());
    r.p50_us = pun::test::percentile_sorted(times, 0.50);
    r.p99_us = pun::test::percentile_sorted(times, 0.99);
    r.p999_us = pun::test::percentile_sorted(times, 0.999);
    r.max_us = times.back();
    const auto best_run = std::min_element(run_max.begin(), run_max.end()) - run_max.begin();
    r.worst_block = run_worst_block[static_cast<std::size_t>(best_run)];
    std::sort(run_max.begin(), run_max.end());
    r.worst_us = run_max.front();
    r.run_max_median_us = run_max[run_max.size() / 2];
    const auto [lo, hi] = std::minmax_element(run_mean.begin(), run_mean.end());
    r.run_mean_spread_pct = 100.0 * (*hi / *lo - 1.0);
    r.average_voices = voice_sum / n;
    r.steals_per_run = static_cast<double>(steals) / plan.runs;
    r.publishes_per_run = static_cast<double>(publishes) / plan.runs;
    return r;
}

std::vector<Row> benchmark_rows()
{
    std::vector<Row> rows;
    for (const ResamplerEntry& resampler : benchmark_resamplers) {
        for (const bool stereo : {false, true}) {
            auto add = [&](Kind kind, std::uint32_t voices, std::uint32_t block, double rate) {
                Row row;
                row.kind = kind;
                row.stereo = stereo;
                row.resampler = resampler;
                row.voices = voices;
                row.block = block;
                row.rate = rate;
                rows.push_back(row);
            };
            // The per-voice curve at the ADR 0003 settings.
            for (const std::uint32_t voices : {1u, 8u, 16u, 32u, 64u}) {
                add(Kind::sustained, voices, 128, 48000.0);
            }
            // Block sizes and sample rates at 64 voices.
            for (const std::uint32_t block : {64u, 256u, 512u}) {
                add(Kind::sustained, 64, block, 48000.0);
            }
            for (const double rate : {44100.0, 96000.0}) {
                add(Kind::sustained, 64, 128, rate);
            }
            // Playing that touches the rest of the render path.
            add(Kind::churn, 64, 128, 48000.0);
            add(Kind::swaps, 64, 128, 48000.0);
        }
    }
    return rows;
}

struct Fit {
    double slope = 0.0;     // us per voice per block
    double intercept = 0.0; // us per block with no voices
};

Fit fit_curve(const std::vector<Result>& results, bool stereo, const char* resampler)
{
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const Result& r : results) {
        if (r.row.kind != Kind::sustained || r.row.stereo != stereo || r.row.block != 128 || r.row.rate != 48000.0 ||
            std::string(r.row.resampler.name) != resampler) {
            continue;
        }
        const double x = r.row.voices;
        const double y = r.mean_us;
        n += 1;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    Fit f;
    const double d = n * sxx - sx * sx;
    if (n >= 2 && d != 0.0) {
        f.slope = (n * sxy - sx * sy) / d;
        f.intercept = (sy - f.slope * sx) / n;
    }
    return f;
}

std::FILE* open_output(const char* name)
{
    const std::string path = std::string(PUN_BENCHMARK_OUTPUT_DIR) + "/" + name;
    std::FILE* f = nullptr;
#ifdef _MSC_VER
    if (fopen_s(&f, path.c_str(), "w") != 0) {
        f = nullptr;
    }
#else
    f = std::fopen(path.c_str(), "w");
#endif
    if (f != nullptr) {
        std::printf("written: %s\n", path.c_str());
    }
    return f;
}

} // namespace

TEST_CASE("render benchmark: CPU per voice and worst-case block time", "[benchmark][sampler]")
{
    const Plan plan = pun::test::is_release_build() ? Plan{9, 5.0} : Plan{3, 1.0};
    const Samples samples;
    const std::vector<Row> rows = benchmark_rows();
    std::vector<Result> results;
    std::string thread;
    {
        const pun::test::BenchmarkThreadScope scope;
        thread = scope.description();
        pun::test::spin_cpu(0.3);
        for (const Row& row : rows) {
            results.push_back(run_row(row, plan, samples));
        }
    }

    std::printf("\n== render benchmark (issue #7, ADR 0003) ==\n");
    std::printf("machine:  %s\n", pun::test::machine_description().c_str());
    std::printf("build:    %s%s\n", pun::test::build_description().c_str(),
                pun::test::is_release_build() ? "" : " (reported, not gated)");
    std::printf("thread:   %s\n", thread.c_str());
    std::printf("method:   per row 1 warm-up + %d measured runs of %.1f s audio; every Engine::render (2 in, 2 out) "
                "timed with the high-resolution counter\n",
                plan.runs, plan.seconds);
    std::printf("columns:  block times in us; worst = smallest per-run max (gate statistic); %% = of the block "
                "duration; ns/vf = mean ns per voice per frame; xRT = times faster than real time; "
                "run max med = median per-run max; spread = slowest/fastest run mean - 1\n\n");
    std::printf("%-9s %-6s %-6s %3s %4s %6s | %7s %7s %7s %7s %7s %7s | %6s %6s %6s | %5s %6s | %7s %6s | %6s %5s\n",
                "scenario", "sample", "interp", "vox", "blk", "rate", "mean", "p50", "p99", "p99.9", "max", "worst",
                "worst%", "p999%", "max%", "ns/vf", "xRT", "run max", "spread", "voices", "steal");
    for (const Result& r : results) {
        std::printf("%-9s %-6s %-6s %3u %4u %6.0f | %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f | %5.1f%% %5.1f%% %5.1f%% | "
                    "%5.2f %6.0f | %7.1f %5.1f%% | %6.1f %5.0f%s\n",
                    kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.row.voices,
                    r.row.block, r.row.rate, r.mean_us, r.p50_us, r.p99_us, r.p999_us, r.max_us, r.worst_us,
                    r.pct(r.worst_us), r.pct(r.p999_us), r.pct(r.max_us), r.ns_per_voice_frame(), r.realtime_factor(),
                    r.run_max_median_us, r.run_mean_spread_pct, r.average_voices, r.steals_per_run,
                    r.row.gated() ? "  [gate]" : "");
    }
    std::printf("\nper voice (sustained, 128 / 48 kHz, least-squares fit of mean block time over 1-64 voices):\n");
    for (const ResamplerEntry& resampler : benchmark_resamplers) {
        for (const bool stereo : {false, true}) {
            const Fit f = fit_curve(results, stereo, resampler.name);
            std::printf("  %-6s %-6s: %.3f us per voice per block = %.2f ns per voice-frame = %.3f%% of the budget "
                        "per voice; fixed %.2f us per block\n",
                        stereo ? "stereo" : "mono", resampler.name, f.slope, 1000.0 * f.slope / 128.0,
                        100.0 * f.slope / (1e6 * 128.0 / 48000.0), f.intercept);
        }
    }

    bool gate_ok = true;
    std::printf("\ngate (ADR 0003: worst < 50%% of the block duration, 64 voices, 128 / 48 kHz):\n");
    for (const Result& r : results) {
        if (!r.row.gated()) {
            continue;
        }
        const bool ok = r.pct(r.worst_us) < 50.0;
        gate_ok = gate_ok && ok;
        std::printf("  %-9s %-6s %-6s worst %.1f us = %.1f%% of %.0f us at block %zu "
                    "(pooled max %.1f%%, p99.9 %.1f%%): %s\n",
                    kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.worst_us,
                    r.pct(r.worst_us), r.budget_us, r.worst_block, r.pct(r.max_us), r.pct(r.p999_us),
                    ok ? "pass" : "FAIL");
    }
    std::printf("  %s\n", pun::test::is_release_build() ? (gate_ok ? "PASS" : "FAIL")
                                                         : (gate_ok ? "pass (debug: not gated)"
                                                                    : "over (debug: not gated)"));

    if (std::FILE* csv = open_output("render_benchmark.csv")) {
        std::fprintf(csv, "scenario,sample,resampler,voices,block,rate,runs,blocks_per_run,budget_us,mean_us,p50_us,"
                          "p99_us,p999_us,max_us,worst_us,worst_pct,p999_pct,max_pct,ns_per_voice_frame,realtime_x,"
                          "run_max_median_us,run_mean_spread_pct,average_voices,steals_per_run,publishes_per_run,"
                          "gated,worst_block,build,machine\n");
        const std::string build = pun::test::build_description();
        const std::string machine = pun::test::machine_description();
        for (const Result& r : results) {
            std::fprintf(csv,
                         "%s,%s,%s,%u,%u,%.0f,%d,%zu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.3f,%.1f,"
                         "%.3f,%.2f,%.2f,%.1f,%.1f,%d,%zu,\"%s\",\"%s\"\n",
                         kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.row.voices,
                         r.row.block, r.row.rate, r.runs, r.blocks_per_run, r.budget_us, r.mean_us, r.p50_us,
                         r.p99_us, r.p999_us, r.max_us, r.worst_us, r.pct(r.worst_us), r.pct(r.p999_us),
                         r.pct(r.max_us), r.ns_per_voice_frame(), r.realtime_factor(), r.run_max_median_us,
                         r.run_mean_spread_pct, r.average_voices, r.steals_per_run, r.publishes_per_run,
                         r.row.gated() ? 1 : 0, r.worst_block, build.c_str(), machine.c_str());
        }
        std::fclose(csv);
    }

    for (const Result& r : results) {
        CHECK(r.voices_as_expected);
        if (r.row.kind != Kind::sustained) {
            CHECK(r.steals_per_run > 10.0 * plan.seconds); // the churn really steals
        }
        if (r.row.kind == Kind::swaps) {
            CHECK(r.publishes_per_run > 50.0 * plan.seconds);
        }
    }
    if (pun::test::is_release_build()) {
        CHECK(gate_ok);
    }
}

TEST_CASE("input path benchmark: InputMapper::handle", "[benchmark][input]")
{
    // Engine only: control event -> commands through the default mapping,
    // the work the message thread does per key or MIDI event (ADR 0020).
    InputMapper mapper;
    const char* keys[] = {"key:A", "key:W", "key:S", "key:E", "key:D", "key:F",
                          "key:T", "key:G", "key:Y", "key:H", "key:U", "key:J"};
    std::vector<ControlEvent> events;
    for (int round = 0; round < 1000; ++round) {
        for (const char* k : keys) {
            events.push_back(ControlEvent::press(k, 1.0f));
        }
        for (const char* k : keys) {
            events.push_back(ControlEvent::release(k));
        }
        for (int note = 48; note < 60; ++note) {
            const std::string id = "midi:ch1:note:" + std::to_string(note);
            events.push_back(ControlEvent::press(id, 0.8f));
            events.push_back(ControlEvent::release(id));
        }
        events.push_back(ControlEvent::axis("midi:ch1:cc:7", 0.5f));
        events.push_back(ControlEvent::press("key:Q", 1.0f)); // unbound
    }
    std::vector<Command> out;
    out.reserve(64);
    std::vector<double> times;
    times.reserve(events.size());
    std::size_t commands = 0;
    double total_us = 0.0;
    {
        const pun::test::BenchmarkThreadScope scope;
        for (const ControlEvent& e : events) { // warm-up
            out.clear();
            mapper.handle(e, out);
        }
        const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();
        const std::int64_t start = pun::test::bench_ticks();
        for (const ControlEvent& e : events) {
            out.clear();
            const std::int64_t t0 = pun::test::bench_ticks();
            mapper.handle(e, out);
            const std::int64_t t1 = pun::test::bench_ticks();
            times.push_back(static_cast<double>(t1 - t0) * tick_us);
            commands += out.size();
        }
        total_us = static_cast<double>(pun::test::bench_ticks() - start) * tick_us;
    }
    std::sort(times.begin(), times.end());
    const double mean = total_us / static_cast<double>(events.size());
    const double p50 = pun::test::percentile_sorted(times, 0.5);
    const double p99 = pun::test::percentile_sorted(times, 0.99);
    const double p999 = pun::test::percentile_sorted(times, 0.999);
    const double tick = 1e6 * pun::test::bench_seconds_per_tick();
    std::printf("\n== input path benchmark (InputMapper::handle, default mapping) ==\n");
    std::printf("build: %s; %zu events -> %zu commands; counter resolution %.3f us\n",
                pun::test::build_description().c_str(), events.size(), commands, tick);
    std::printf("per event (us): mean %.3f (incl. timer reads), p50 %.3f, p99 %.3f, p99.9 %.3f, max %.3f\n", mean, p50,
                p99, p999, times.back());
    if (std::FILE* csv = open_output("input_benchmark.csv")) {
        std::fprintf(csv, "events,commands,mean_us,p50_us,p99_us,p999_us,max_us,timer_resolution_us,build\n");
        std::fprintf(csv, "%zu,%zu,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,\"%s\"\n", events.size(), commands, mean, p50, p99,
                     p999, times.back(), tick, pun::test::build_description().c_str());
        std::fclose(csv);
    }
    CHECK(commands == 1000u * (12u * 2u + 12u * 2u + 1u)); // notes on/off and the CC's set_parameter
    CHECK(mapper.held_count() == 0u);
}
