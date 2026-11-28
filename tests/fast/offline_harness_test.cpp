// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/offline_render.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/temp_path.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <numbers>
#include <numeric>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::WavFormat;

namespace {

std::filesystem::path temp_wav(const std::string& name)
{
    return pun::test::unique_temp_path("pun_offline_harness_" + name, ".wav");
}

AudioBuffer tone_render(double rate, std::uint32_t channels, double seconds, std::uint8_t note = 69)
{
    // A key other than the root plays its cached copy (issue #9).
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 256);
    pun::test::publish_a440(engine);
    if (note != 69) {
        pun::test::fill_pitch_cache(engine, {note});
    }
    OfflineRenderOptions options;
    options.channels = channels;
    options.script = {{0, Command::make_note_on(note, 0.5f)}};
    return pun::test::render_seconds(engine, seconds, options);
}

} // namespace

TEST_CASE("harness renders the requested length in the requested block sizes", "[harness]")
{
    Engine engine;
    engine.prepare(48000.0, 300);
    std::vector<std::uint32_t> blocks;
    OfflineRenderOptions options;
    options.channels = 3;
    options.blocks = BlockSizes::random(1, 1000, 42); // clamped to max_block_size
    options.block_log = &blocks;
    pun::test::OfflineRenderStats stats;
    const AudioBuffer out = pun::test::render_offline(engine, 12345, options, &stats);

    CHECK(out.frames() == 12345);
    CHECK(out.channel_count() == 3);
    CHECK(out.sample_rate == 48000.0);
    CHECK(std::accumulate(blocks.begin(), blocks.end(), std::uint64_t{0}) == 12345);
    for (std::uint32_t b : blocks) {
        CHECK(b >= 1);
        CHECK(b <= 300);
    }
    CHECK(stats.blocks == blocks.size());
    CHECK(stats.frames == 12345);

    BlockSizes cycled = BlockSizes::cycle({3, 5});
    CHECK(cycled.next() == 3);
    CHECK(cycled.next() == 5);
    CHECK(cycled.next() == 3);
}

TEST_CASE("harness renders a sampled note at its frequency", "[harness]")
{
    const AudioBuffer out = tone_render(48000.0, 1, 1.0, 69);
    CHECK(pun::test::estimate_frequency(out.channels[0], 48000.0) == Catch::Approx(440.0).epsilon(1e-4));
    CHECK(pun::test::peak(out.channels[0]) == Catch::Approx(0.5).epsilon(2e-3));
    CHECK(pun::test::rms(out.channels[0]) == Catch::Approx(0.5 / std::numbers::sqrt2).epsilon(1e-3));

    const AudioBuffer low = tone_render(44100.0, 1, 1.0, 57); // A3
    CHECK(pun::test::estimate_frequency(low.channels[0], 44100.0) == Catch::Approx(220.0).epsilon(1e-4));
}

TEST_CASE("analysis helpers measure known signals", "[harness][analysis]")
{
    std::vector<float> sine(48000);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    CHECK(pun::test::rms(sine) == Catch::Approx(0.8 / std::numbers::sqrt2).epsilon(1e-4));
    CHECK(pun::test::peak(sine) == Catch::Approx(0.8).epsilon(1e-4));
    CHECK(pun::test::estimate_frequency(sine, 48000.0) == Catch::Approx(1000.0).epsilon(1e-4));

    const std::vector<float> silence(100, 0.0f);
    CHECK(pun::test::rms(silence) == 0.0);
    CHECK(pun::test::peak(silence) == 0.0);
    CHECK(pun::test::estimate_frequency(silence, 48000.0) == 0.0);
    CHECK(pun::test::all_zero(silence));
    CHECK(pun::test::rms(std::vector<float>{}) == 0.0);
}

TEST_CASE("harness writes a valid 32-bit float WAV file", "[harness][wav]")
{
    const AudioBuffer out = tone_render(48000.0, 2, 0.5);
    const auto path = temp_wav("float32");
    pun::test::write_wav(path, out, WavFormat::float32);

    const auto size = std::filesystem::file_size(path);
    const pun::test::WavInfo wav = pun::test::read_wav(path);
    std::filesystem::remove(path);

    CHECK(wav.format_tag == 3);
    CHECK(wav.channels == 2);
    CHECK(wav.sample_rate == 48000);
    CHECK(wav.bits_per_sample == 32);
    CHECK(wav.block_align == 8);
    CHECK(wav.byte_rate == 48000 * 8);
    CHECK(wav.data_bytes == 24000 * 8);
    CHECK(wav.fact_frames == 24000);
    CHECK(wav.riff_size == size - 8);
    CHECK(size == 12 + (8 + 18) + 12 + (8 + 24000 * 8)); // RIFF, fmt, fact, data
    REQUIRE(wav.audio.frames() == 24000);
    CHECK(wav.audio == out); // float samples round-trip bit-exactly
}

TEST_CASE("harness writes a valid 16-bit PCM WAV file", "[harness][wav]")
{
    const AudioBuffer out = tone_render(44100.0, 1, 0.25);
    const auto path = temp_wav("pcm16");
    pun::test::write_wav(path, out, WavFormat::pcm16);
    const auto size = std::filesystem::file_size(path);
    const pun::test::WavInfo wav = pun::test::read_wav(path);
    std::filesystem::remove(path);

    const std::size_t frames = 11025;
    CHECK(wav.format_tag == 1);
    CHECK(wav.channels == 1);
    CHECK(wav.sample_rate == 44100);
    CHECK(wav.bits_per_sample == 16);
    CHECK(wav.block_align == 2);
    CHECK(wav.data_bytes == frames * 2);
    CHECK(wav.riff_size == size - 8);
    CHECK(size == 12 + (8 + 16) + (8 + frames * 2));
    REQUIRE(wav.audio.frames() == frames);
    for (std::size_t i = 0; i < frames; ++i) {
        REQUIRE(std::fabs(wav.audio.channels[0][i] - out.channels[0][i]) <= 1.0f / 32767.0f);
    }
}

TEST_CASE("WAV reader rejects malformed files", "[harness][wav]")
{
    CHECK_THROWS(pun::test::decode_wav({}));
    CHECK_THROWS(pun::test::decode_wav(std::vector<unsigned char>(44, 0)));
    AudioBuffer tiny(48000.0, 1, 3);
    auto bytes = pun::test::encode_wav(tiny, WavFormat::pcm16);
    CHECK_NOTHROW(pun::test::decode_wav(bytes));
    bytes.resize(bytes.size() - 4);  // truncated data chunk
    CHECK_THROWS(pun::test::decode_wav(bytes));
}
