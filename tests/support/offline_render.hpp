// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Offline render harness (issue #3, ADR 0008): renders an engine into memory
// as fast as the CPU allows, no device, with a script of commands at
// absolute engine sample times and a chosen block-size pattern. Test code.
//
// The harness plays the role of the device callback and the control thread
// in one: before each block it pushes the script commands due inside that
// block (sample_offset = time - block start), calls Engine::render with
// caller-provided buffers, then drains the event queue.

#include "support/audio_buffer.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <vector>

namespace pun::test {

// A command at an absolute engine sample time (frames since prepare()).
// Its own sample_offset is ignored; the harness sets it.
struct ScriptedCommand {
    std::int64_t time = 0;
    engine::Command command{};
};

using Script = std::vector<ScriptedCommand>;

// Where block lengths come from: a fixed size, a seeded random size in
// [min, max], or a list cycled in order.
class BlockSizes {
public:
    [[nodiscard]] static BlockSizes fixed(std::uint32_t size) { return BlockSizes({size}); }

    [[nodiscard]] static BlockSizes random(std::uint32_t min, std::uint32_t max, std::uint32_t seed)
    {
        BlockSizes b({});
        b.random_ = true;
        b.min_ = min;
        b.max_ = max;
        b.rng_.seed(seed);
        return b;
    }

    [[nodiscard]] static BlockSizes cycle(std::vector<std::uint32_t> sizes) { return BlockSizes(std::move(sizes)); }

    [[nodiscard]] std::uint32_t next()
    {
        if (random_) {
            return std::uniform_int_distribution<std::uint32_t>(min_, max_)(rng_);
        }
        const std::uint32_t size = sizes_[index_];
        index_ = (index_ + 1) % sizes_.size();
        return size;
    }

private:
    explicit BlockSizes(std::vector<std::uint32_t> sizes) : sizes_(std::move(sizes)) {}

    std::vector<std::uint32_t> sizes_;
    std::size_t index_ = 0;
    bool random_ = false;
    std::uint32_t min_ = 1;
    std::uint32_t max_ = 1;
    std::mt19937 rng_;
};

struct OfflineRenderOptions {
    std::uint32_t channels = 2;
    BlockSizes blocks = BlockSizes::fixed(128);
    Script script;                               // sorted by time (stable)
    std::vector<engine::Event>* events = nullptr; // if set, receives every event
    std::vector<std::uint32_t>* block_log = nullptr; // if set, receives every block length
};

struct OfflineRenderStats {
    std::int64_t frames = 0;
    std::size_t blocks = 0;
    double wall_seconds = 0.0;

    // How many times faster than real time the render ran.
    [[nodiscard]] double realtime_factor(double sample_rate) const noexcept
    {
        return wall_seconds > 0.0 ? (static_cast<double>(frames) / sample_rate) / wall_seconds : 0.0;
    }
};

// Renders `frames` frames from a prepared engine, continuing from wherever
// it is (script times are absolute engine sample times).
inline AudioBuffer render_offline(engine::Engine& engine, std::int64_t frames, OfflineRenderOptions options = {},
                                  OfflineRenderStats* stats = nullptr)
{
    if (!engine.is_prepared()) {
        throw std::logic_error("render_offline: prepare() the engine first");
    }
    AudioBuffer out(engine.sample_rate(), options.channels, static_cast<std::size_t>(frames));
    std::vector<float*> pointers(options.channels, nullptr);
    std::stable_sort(options.script.begin(), options.script.end(),
                     [](const ScriptedCommand& a, const ScriptedCommand& b) { return a.time < b.time; });
    std::size_t next_command = 0;
    std::size_t blocks = 0;

    const auto started = std::chrono::steady_clock::now();
    std::int64_t done = 0;
    while (done < frames) {
        const std::uint32_t size = std::clamp<std::uint32_t>(options.blocks.next(), 1, engine.max_block_size());
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(size, frames - done));
        const std::int64_t block_start = engine.sample_time();
        while (next_command < options.script.size() && options.script[next_command].time < block_start + n) {
            engine::Command c = options.script[next_command].command;
            const std::int64_t offset = options.script[next_command].time - block_start;
            if (offset < 0) {
                throw std::logic_error("render_offline: script command is in the past");
            }
            c.sample_offset = static_cast<std::uint32_t>(offset);
            if (!engine.push_command(c)) {
                throw std::runtime_error("render_offline: command queue full");
            }
            ++next_command;
        }
        for (std::uint32_t c = 0; c < options.channels; ++c) {
            pointers[c] = out.channels[c].data() + done;
        }
        engine.render(pointers.data(), options.channels, n);
        engine::Event e{};
        while (engine.pop_event(e)) {
            if (options.events != nullptr) {
                options.events->push_back(e);
            }
        }
        if (options.block_log != nullptr) {
            options.block_log->push_back(n);
        }
        done += n;
        ++blocks;
    }
    if (stats != nullptr) {
        stats->frames = frames;
        stats->blocks = blocks;
        stats->wall_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    }
    return out;
}

inline AudioBuffer render_seconds(engine::Engine& engine, double seconds, OfflineRenderOptions options = {},
                                  OfflineRenderStats* stats = nullptr)
{
    return render_offline(engine, std::llround(seconds * engine.sample_rate()), std::move(options), stats);
}

} // namespace pun::test
