// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COMP's and GATE's KEY from another track (issues #256, #335; ADR 0300): the render order of
// the TRACK FX chains and the key buffers.
//
// The key is the key track's bus right after its TRACK FX chain (before
// its channel COMP and its channel: Level, Pan, MUTE don't change it). Each
// block, before the chains run, plan_fx_order() reads every chain's KEY
// graph (FxChain::key_sources) and orders the chains so a key track runs
// before the tracks it keys: those hear the key of the same block. Where a
// cycle makes that impossible (A keys B, B keys A), the lowest track on the
// cycle runs first and reads the other's buffer as the last block left it:
// one block late, never a crash or a dropout. Tracks with no KEY between
// them keep their order (with no KEY anywhere: track order).
//
// The buffers are made in prepare() (one stereo block per keyable track,
// T1..T16, and a silent block). A track that some COMP or GATE keys from copies
// its bus into its buffer after its chain (write_key); a silent bus points
// its key at the silent block. A key not written this block is the last
// block's if that one was written (a cycle), else silence. The audio
// thread allocates, locks and waits for nothing here (ADR 0003).

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/engine.hpp>

#include <algorithm>
#include <bit>

namespace pun::engine {

void Engine::plan_fx_order(std::uint32_t frames) noexcept
{
    const std::size_t keyable = key_lefts_.size();
    const std::uint32_t valid = keyable >= 32 ? ~0u : (1u << keyable) - 1u;
    std::uint32_t wanted = 0;
    for (std::size_t t = 0; t < track_count_; ++t) {
        std::uint32_t sources = fx_[t]->key_sources() & valid;
        if (t < 32) {
            sources &= ~(1u << t); // its own track: SELF
        }
        fx_key_sources_[t] = sources;
        wanted |= sources;
    }
    key_wanted_ = wanted;

    // Each key until its track writes it this block: the last block's, if
    // it was written (read in a cycle; a longer block reads silence past
    // it), else the silent block.
    for (std::size_t s = 0; s < keyable; ++s) {
        if ((key_written_ & (1u << s)) != 0) {
            float* l = key_buffers_.data() + (s * 2) * max_block_size_;
            float* r = l + max_block_size_;
            if (key_filled_[s] < frames) {
                std::fill(l + key_filled_[s], l + frames, 0.0f);
                std::fill(r + key_filled_[s], r + frames, 0.0f);
                key_filled_[s] = frames;
            }
            key_lefts_[s] = l;
            key_rights_[s] = r;
        } else {
            key_lefts_[s] = key_silence_.data();
            key_rights_[s] = key_silence_.data();
        }
    }
    key_written_ = 0;

    if (wanted == 0) { // no KEY from another track: track order
        for (std::size_t t = 0; t < track_count_; ++t) {
            fx_order_[t] = static_cast<std::uint8_t>(t);
        }
        return;
    }
    // Key tracks first: the lowest track whose key tracks have all run;
    // none (a cycle): walk from the lowest track left along its key tracks
    // left until one repeats, a track on the cycle, and it runs first.
    std::uint32_t placed = 0; // tracks < 32 placed (the keyable are < 16)
    std::uint64_t placed_all = 0; // every track placed (at most 32)
    for (std::size_t n = 0; n < track_count_; ++n) {
        std::size_t pick = track_count_;
        std::size_t first_left = track_count_;
        for (std::size_t t = 0; t < track_count_; ++t) {
            if ((placed_all & (std::uint64_t{1} << t)) != 0) {
                continue;
            }
            first_left = std::min(first_left, t);
            if ((fx_key_sources_[t] & ~placed) == 0) {
                pick = t;
                break;
            }
        }
        if (pick == track_count_) { // a KEY cycle
            std::size_t at = first_left;
            std::uint64_t seen = 0;
            while ((seen & (std::uint64_t{1} << at)) == 0) {
                seen |= std::uint64_t{1} << at;
                at = static_cast<std::size_t>(std::countr_zero(fx_key_sources_[at] & ~placed));
            }
            pick = at;
        }
        placed_all |= std::uint64_t{1} << pick;
        if (pick < 32) {
            placed |= 1u << pick;
        }
        fx_order_[n] = static_cast<std::uint8_t>(pick);
    }
}

void Engine::write_key(std::size_t t, std::uint32_t frames) noexcept
{
    if (bus_used_[t] == 0) { // silent after its chain
        key_lefts_[t] = key_silence_.data();
        key_rights_[t] = key_silence_.data();
        return;
    }
    float* l = key_buffers_.data() + (t * 2) * max_block_size_;
    float* r = l + max_block_size_;
    std::copy_n(bus(t, 0), frames, l);
    std::copy_n(bus(t, 1), frames, r);
    key_filled_[t] = frames;
    key_lefts_[t] = l;
    key_rights_[t] = r;
    key_written_ |= 1u << t;
}

} // namespace pun::engine
