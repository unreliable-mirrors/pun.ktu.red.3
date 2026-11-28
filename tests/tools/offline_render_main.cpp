// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// offline_render: renders the engine offline to a WAV file for inspection
// (issue #3). No device, no JUCE: the same Engine::render the device uses.
//
//   offline_render [--seconds S] [--rate R] [--block B] [--random-blocks]
//                  [--channels C] [--pcm16] [--out FILE.wav]
//
// Plays a short demo script on the sampler (a 440 Hz sine sample; an arpeggio with
// tempo and transport moves) and prints the render speed.

#include "support/offline_render.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/engine.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <string>

using pun::engine::Command;
using pun::engine::TransportAction;

namespace {

pun::test::Script demo_script(double rate, double seconds)
{
    pun::test::Script s;
    s.push_back({0, Command::make_transport(TransportAction::start)});
    const std::uint8_t notes[] = {60, 64, 67, 72, 67, 64};
    const auto step = static_cast<std::int64_t>(rate / 4.0); // 4 notes per second
    const auto end = static_cast<std::int64_t>(rate * seconds);
    std::size_t i = 0;
    for (std::int64_t t = 0; t < end; t += step, ++i) {
        const std::uint8_t note = notes[i % std::size(notes)];
        s.push_back({t, Command::make_note_on(note, 0.5f)});
        s.push_back({t + step * 3 / 4, Command::make_note_off(note)});
    }
    s.push_back({end / 2, Command::make_set_tempo(90.0)});
    return s;
}

int usage()
{
    std::fprintf(stderr,
                 "usage: offline_render [--seconds S] [--rate R] [--block B] [--random-blocks] [--channels C]\n"
                 "                      [--pcm16] [--out FILE.wav]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    double seconds = 10.0;
    double rate = 48000.0;
    std::uint32_t block = 128;
    std::uint32_t channels = 2;
    bool random_blocks = false;
    bool pcm16 = false;
    std::string out = "offline_render.wav";

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (arg == "--random-blocks") {
            random_blocks = true;
        } else if (arg == "--pcm16") {
            pcm16 = true;
        } else if ((arg == "--seconds" || arg == "--rate" || arg == "--block" || arg == "--channels" ||
                    arg == "--out") &&
                   (v = value()) != nullptr) {
            if (arg == "--seconds") {
                seconds = std::atof(v);
            } else if (arg == "--rate") {
                rate = std::atof(v);
            } else if (arg == "--block") {
                block = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
            } else if (arg == "--channels") {
                channels = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
            } else {
                out = v;
            }
        } else {
            return usage();
        }
    }
    if (!(seconds > 0.0) || !(rate > 0.0) || block == 0 || channels == 0) {
        return usage();
    }

    try {
        // Offline: the pitch cache renders every key the script plays before
        // the render starts (issue #9), so the output does not depend on timing.
        pun::engine::Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate, block);
        // A 2 s 440 Hz sine rooted at A4: other keys play pitch-shifted copies.
        pun::test::publish_a440(engine);
        pun::test::fill_pitch_cache(engine, {60, 64, 67, 72});
        pun::test::OfflineRenderOptions options;
        options.channels = channels;
        options.blocks = random_blocks ? pun::test::BlockSizes::random(1, block, 1) : pun::test::BlockSizes::fixed(block);
        options.script = demo_script(rate, seconds);
        pun::test::OfflineRenderStats stats;
        const pun::test::AudioBuffer audio = pun::test::render_seconds(engine, seconds, options, &stats);
        pun::test::write_wav(out, audio, pcm16 ? pun::test::WavFormat::pcm16 : pun::test::WavFormat::float32);

        std::printf("rendered %lld frames (%.2f s, %u ch, %.0f Hz, %s blocks of %u) in %zu blocks\n",
                    static_cast<long long>(stats.frames), audio.seconds(), channels, rate,
                    random_blocks ? "random" : "fixed", block, stats.blocks);
        std::printf("render time %.4f s = %.0fx real time; peak %.3f, rms %.3f\n", stats.wall_seconds,
                    stats.realtime_factor(rate), pun::test::peak(audio.channels[0]),
                    pun::test::rms(audio.channels[0]));
        std::printf("wrote %s\n", out.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "offline_render: %s\n", e.what());
        return 1;
    }
    return 0;
}
