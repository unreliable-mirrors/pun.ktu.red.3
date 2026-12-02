// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issue #200, ADR 0223): sturdier saves. A save streams each sample
// into the zip as it goes, so a set with ~500 MB of audio is saved with
// about one buffer's worth of memory, not the whole set's; autosave reuses
// the previous recovery file's sample entries for samples that haven't
// changed. Both measured here ([slow]: big sets, timed); the fast cases
// check what the reuse writes. Platform test.

#include "support/temp_path.hpp"

#include <pun/engine/sample.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::Sample;
using pun::engine::SetState;
using pun::platform::RecoveryFiles;
using pun::platform::SetFile;
using pun::platform::SetWriteCache;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-stream");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A stereo sample of `frames` frames, filled with cheap noise (a seed apart).
std::shared_ptr<const Sample> noise_sample(std::size_t frames, std::uint32_t seed)
{
    std::vector<float> l(frames), r(frames);
    std::uint32_t x = seed * 2654435761u + 1u;
    for (std::size_t i = 0; i < frames; ++i) {
        x = x * 1664525u + 1013904223u;
        l[i] = static_cast<float>(static_cast<std::int32_t>(x)) * (1.0f / 2147483648.0f);
        r[i] = -l[i] * 0.5f;
    }
    return Sample::make_stereo(48000.0, l, r);
}

// `count` tracks, each with its own stereo sample on A, `frames` long.
SetState big_set(std::size_t count, std::size_t frames)
{
    SetState s;
    s.tracks.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        s.tracks[i].a.audio = noise_sample(frames, static_cast<std::uint32_t>(i + 1));
    }
    return s;
}

// The process's private memory: its commit charge on Windows; its physical
// footprint on macOS; on Linux its resident pages less the file-backed ones
// (/proc/self/statm).
std::size_t private_bytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    return pmc.PrivateUsage;
#elif defined(__APPLE__)
    // macOS (issue #268): the task's physical footprint, what Activity
    // Monitor calls its memory (private, dirty and compressed pages).
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) {
        return 0;
    }
    return static_cast<std::size_t>(info.phys_footprint);
#else
    std::ifstream statm("/proc/self/statm");
    std::size_t size = 0;
    std::size_t resident = 0;
    std::size_t shared = 0;
    if (!(statm >> size >> resident >> shared) || shared > resident) {
        return 0;
    }
    return (resident - shared) * static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
#endif
}

// The most private memory the process held above `baseline` while `job`
// ran, sampled every millisecond on another thread.
template <typename Job>
std::size_t peak_extra_bytes(Job job)
{
    const std::size_t baseline = private_bytes();
    std::atomic<bool> done{false};
    std::atomic<std::size_t> peak{baseline};
    std::thread watcher([&] {
        while (!done.load()) {
            const std::size_t now = private_bytes();
            if (now > peak.load()) {
                peak.store(now);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    job();
    const std::size_t after = private_bytes();
    done.store(true);
    watcher.join();
    return std::max(peak.load(), after) - baseline;
}

double mb(std::size_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

template <typename Job>
double ms_of(Job job)
{
    const auto start = std::chrono::steady_clock::now();
    job();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string file_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void check_same_audio(const Sample& x, const Sample& y)
{
    REQUIRE(x.frames() == y.frames());
    REQUIRE(x.channel_count() == y.channel_count());
    for (std::uint32_t c = 0; c < x.channel_count(); ++c) {
        CHECK(std::memcmp(x.channel(c), y.channel(c), static_cast<std::size_t>(x.frames()) * sizeof(float)) == 0);
    }
}

} // namespace

TEST_CASE("saving a set of 500 MB of audio holds about one sample in memory and not the whole set", "[sets][file][slow]")
{
    TempDir t;
    // 8 stereo samples of 62.5 MB each: 500 MB of audio.
    constexpr std::size_t frames = 7'812'500;
    const SetState s = big_set(8, frames);
    const std::size_t sample_bytes = frames * 2 * sizeof(float);

    pun::platform::SetWriteResult written;
    const std::size_t extra = peak_extra_bytes([&] { written = SetFile::write(t.dir / "big.punk3", s); });
    REQUIRE(written.ok);
    std::printf("save of %.0f MB of audio: peak extra memory %.1f MB (one sample: %.1f MB)\n",
                mb(sample_bytes * 8), mb(extra), mb(sample_bytes));
    CHECK(extra < sample_bytes);

    // It reads back bit for bit.
    const auto read = SetFile::read(t.dir / "big.punk3");
    REQUIRE(read.state.has_value());
    REQUIRE(read.state->tracks.size() == 8);
    check_same_audio(*read.state->tracks[7].a.audio, *s.tracks[7].a.audio);
}

TEST_CASE("autosave copies the samples that have not changed from the previous recovery file", "[sets][file][recovery]")
{
    TempDir t;
    const fs::path folder = t.dir / "recovery";
    SetState s = big_set(3, 20000);
    s.tracks[2].b.audio = s.tracks[0].a.audio; // shared: written once
    SetWriteCache cache;

    REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok);
    CHECK(cache.reused == 0);
    CHECK(cache.encoded == 3);
    REQUIRE(cache.entries.size() == 3);
    const std::string first = file_bytes(RecoveryFiles::set_file(folder));

    // Nothing changed but the tempo: every sample is copied, and the file
    // is the same but for set.json.
    s.transport.tempo_bpm = 97.0;
    REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok);
    CHECK(cache.reused == 3);
    CHECK(cache.encoded == 0);
    {
        const auto read = SetFile::read(RecoveryFiles::set_file(folder));
        REQUIRE(read.state.has_value());
        CHECK(read.state->transport.tempo_bpm == 97.0);
        for (std::size_t i = 0; i < 3; ++i) {
            check_same_audio(*read.state->tracks[i].a.audio, *s.tracks[i].a.audio);
        }
        CHECK(read.state->tracks[2].b.audio == read.state->tracks[0].a.audio);
    }
    const std::string second = file_bytes(RecoveryFiles::set_file(folder));
    const auto& last = cache.entries.back();
    CHECK(second.substr(static_cast<std::size_t>(last.data_offset), static_cast<std::size_t>(last.size)) ==
          first.substr(first.size() - second.size() + static_cast<std::size_t>(last.data_offset),
                       static_cast<std::size_t>(last.size)));

    // One sample replaced: only it is made afresh.
    s.tracks[1].a.audio = noise_sample(30000, 99);
    REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok);
    CHECK(cache.reused == 2);
    CHECK(cache.encoded == 1);
    {
        const auto read = SetFile::read(RecoveryFiles::set_file(folder));
        REQUIRE(read.state.has_value());
        check_same_audio(*read.state->tracks[1].a.audio, *s.tracks[1].a.audio);
        check_same_audio(*read.state->tracks[0].a.audio, *s.tracks[0].a.audio);
    }

    // The file changed behind the cache's back (another write without it):
    // nothing is copied from it.
    REQUIRE(RecoveryFiles::write(folder, s, {}).ok);
    REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok);
    CHECK(cache.reused == 0);
    CHECK(cache.encoded == 3);

    // A file damaged where a sample's entry was, with its size and time
    // put back as the cache knows them: the header check catches it, and
    // the sample is written afresh.
    {
        const fs::path file = RecoveryFiles::set_file(folder);
        const auto time = fs::last_write_time(file);
        std::string bytes = file_bytes(file);
        bytes[static_cast<std::size_t>(cache.entries[1].header_offset) + 14] ^= 0x5A; // its CRC
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << bytes;
        }
        fs::last_write_time(file, time);
    }
    REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok);
    CHECK(cache.reused == 2);
    CHECK(cache.encoded == 1);
    const auto read = SetFile::read(RecoveryFiles::set_file(folder));
    REQUIRE(read.state.has_value());
    check_same_audio(*read.state->tracks[1].a.audio, *s.tracks[1].a.audio);

    // A sample let go of isn't kept alive by the cache.
    std::weak_ptr<const Sample> gone = s.tracks[1].a.audio;
    s.tracks[1].a.audio = nullptr;
    CHECK(gone.expired());
}

TEST_CASE("an autosave of a 500 MB set with its samples unchanged is faster than writing them", "[sets][file][recovery][slow]")
{
    TempDir t;
    const fs::path folder = t.dir / "recovery";
    constexpr std::size_t frames = 7'812'500; // 8 x 62.5 MB
    SetState s = big_set(8, frames);
    SetWriteCache cache;

    // The first autosave writes every sample; the next ones (the tempo
    // moved) copy them all; then one sample changes.
    const double full = ms_of([&] { REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok); });
    REQUIRE(cache.encoded == 8);
    double reuse = 1.0e9;
    double again = 1.0e9;
    for (int i = 0; i < 3; ++i) {
        s.transport.tempo_bpm = 100.0 + i;
        reuse = std::min(reuse, ms_of([&] { REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok); }));
        REQUIRE(cache.reused == 8);
        // Without the cache, the same write makes every WAV again.
        SetWriteCache none;
        again = std::min(again, ms_of([&] { REQUIRE(RecoveryFiles::write(folder, s, {}, &none).ok); }));
        REQUIRE(none.encoded == 8);
        cache = none; // the file is the one `none` wrote
    }
    s.tracks[3].a.audio = noise_sample(frames, 77);
    const double one = ms_of([&] { REQUIRE(RecoveryFiles::write(folder, s, {}, &cache).ok); });
    REQUIRE(cache.reused == 7);
    std::printf("autosave of 477 MB: first %.0f ms; every sample again %.0f ms; samples copied %.0f ms "
                "(%.0f%% saved); one sample changed %.0f ms\n",
                full, again, reuse, 100.0 * (1.0 - reuse / again), one);
    CHECK(reuse < again);
}
