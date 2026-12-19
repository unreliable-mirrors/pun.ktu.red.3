// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PREVIEW (issue #449; see engine.hpp and preview.hpp): the player of FROM
// SET's preview, audio rendered ahead in an engine of its own.
//
// The control thread publishes a PreviewAudio (an empty one stops) through
// preview_exchange_; the audio thread takes the newest at a block's start.
// The one it replaces is held (preview_held_) while a slot still reads it
// (its 5 ms fade), then retired to the housekeeping thread, which frees it.
// Slot 0 plays (or waits for its quantize point), slot 1 fades out. The
// player renders into one block of its own (preview_left_ / _right_), which
// master() adds to MAIN or cue() to the CUE bus, as the audition's. No
// allocation, locks, I/O or waiting on the audio thread (ADR 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

bool Engine::start_preview(std::unique_ptr<const PreviewAudio> audio)
{
    if (audio == nullptr || audio->frames() <= 0 || audio->right.size() != audio->left.size() ||
        audio->sample_rate != sample_rate_ || (audio->loop && (audio->loop_start < 0 || audio->loop_frames() <= 0))) {
        return false;
    }
    preview_exchange_.publish(std::move(audio));
    return true;
}

void Engine::stop_preview()
{
    preview_exchange_.publish(std::make_unique<const PreviewAudio>());
}

PreviewStatus Engine::preview_status() const noexcept
{
    const std::uint64_t v = preview_status_.load(std::memory_order_relaxed);
    PreviewStatus s;
    s.id = static_cast<std::uint32_t>(v & 0xFFFFFFFFu);
    s.state = static_cast<PreviewState>((v >> 32) & 0xFFu);
    s.on_cue = ((v >> 40) & 1u) != 0;
    s.position = preview_position_.load(std::memory_order_relaxed);
    return s;
}

void Engine::preview_publish() noexcept
{
    const PreviewPlayer& p = preview_[0];
    // The id of the audio taken last, also once it ended or was cut (state
    // off): the caller can tell its preview is over.
    const bool on = p.state != PreviewState::off && p.audio != nullptr;
    const std::uint64_t v = (p.audio != nullptr ? static_cast<std::uint64_t>(p.audio->id) : 0u) |
                            static_cast<std::uint64_t>(on ? p.state : PreviewState::off) << 32 |
                            static_cast<std::uint64_t>(on && cue_now_ ? 1u : 0u) << 40;
    preview_status_.store(v, std::memory_order_relaxed);
    preview_position_.store(on ? p.position : 0, std::memory_order_relaxed);
}

void Engine::prepare_preview(double sample_rate)
{
    preview_left_.assign(max_block_size_, 0.0f);
    preview_right_.assign(max_block_size_, 0.0f);
    preview_fade_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(
                                                          AuditionVoice::fade_ms * 0.001 * sample_rate)));
    // Cut: what played stops (the audio stays where it is held).
    preview_[0].state = PreviewState::off;
    preview_[1] = PreviewPlayer{};
    preview_start_ = 0;
    preview_used_ = false;
    preview_publish();
}

void Engine::preview_fade() noexcept
{
    PreviewPlayer& p = preview_[0];
    if (p.state == PreviewState::playing && p.audio != nullptr) {
        preview_[1] = p; // an older one still fading is cut
        preview_[1].fade_left = preview_fade_frames_;
    }
    p.state = PreviewState::off;
}

void Engine::preview_begin_block() noexcept
{
    preview_used_ = false;
    preview_start_ = 0;
    // The newest audio, when there is room to hold the one it replaces.
    if (preview_held_count_ < preview_held_.size()) {
        const PreviewAudio* replaced = nullptr;
        const PreviewAudio* now = preview_exchange_.acquire_keeping_replaced(replaced);
        if (replaced != nullptr) {
            preview_held_[preview_held_count_++] = replaced;
        }
        if (now != preview_[0].audio) {
            preview_fade(); // the one playing fades out
            PreviewPlayer& p = preview_[0];
            p.audio = now;
            p.position = 0;
            p.state = now != nullptr && now->frames() > 0 && now->sample_rate == sample_rate_ ? PreviewState::waiting
                                                                                              : PreviewState::off;
        }
    }
    if (export_.load(std::memory_order_relaxed)) {
        preview_[0].state = PreviewState::off; // an export cuts it
        preview_[1] = PreviewPlayer{};
    }
    // What no slot reads any more goes to the collector (a full queue: later).
    for (std::size_t i = preview_held_count_; i-- > 0;) {
        const PreviewAudio* a = preview_held_[i];
        if (a == preview_[1].audio || a == preview_[0].audio) {
            continue;
        }
        if (preview_exchange_.retire(a)) {
            preview_held_[i] = preview_held_[--preview_held_count_];
        }
    }
}

std::uint32_t Engine::preview_wait(std::uint32_t pos, std::uint32_t end) noexcept
{
    PreviewPlayer& p = preview_[0];
    const auto until = [&](std::int64_t frames) {
        frames = std::max<std::int64_t>(frames, 1);
        return frames < static_cast<std::int64_t>(end - pos) ? pos + static_cast<std::uint32_t>(frames) : end;
    };
    const LaunchQuantize q = p.audio->quantize == LaunchQuantize::project ? LaunchQuantize::bar : p.audio->quantize;
    const TransportState s = clock_->state();
    const bool running = s.playing || s.armed || count_in_ != CountIn::none;
    if (running && q != LaunchQuantize::immediate) {
        // As a launch lands: on the grid's next bar line (or beat), where the
        // transport's bars fall.
        const GridState g = clock_->grid();
        const bool at_beat = g.frames_to_next_beat == 0;
        const bool point = at_beat && (q == LaunchQuantize::beat || g.next_beat_in_bar() == 0);
        if (!point) {
            return at_beat ? until(1) : until(g.frames_to_next_beat);
        }
    }
    p.state = PreviewState::playing;
    p.position = 0;
    preview_start_ = pos;
    return end;
}

void Engine::preview_render(std::uint32_t frames) noexcept
{
    const bool playing = preview_[0].state == PreviewState::playing && preview_[0].audio != nullptr;
    const bool fading = preview_[1].audio != nullptr && preview_[1].fade_left > 0;
    if (!playing && !fading) {
        preview_[1] = PreviewPlayer{};
        preview_publish();
        return;
    }
    float* l = preview_left_.data();
    float* r = preview_right_.data();
    std::fill_n(l, frames, 0.0f);
    std::fill_n(r, frames, 0.0f);
    preview_used_ = true;

    // Reads `n` frames of `p` from its position into l / r from `at`, with
    // a linear gain from `g0` stepping by `step`; false once a one-shot ended.
    const auto read = [&](PreviewPlayer& p, std::uint32_t at, std::uint32_t n, float g0, float step) {
        const PreviewAudio& a = *p.audio;
        const float* al = a.left.data();
        const float* ar = a.right.data();
        const std::int64_t size = a.frames();
        float g = g0;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (p.position >= size) {
                if (!a.loop) {
                    return false;
                }
                p.position = a.loop_start + (p.position - size) % a.loop_frames();
            }
            l[at + i] += al[p.position] * g;
            r[at + i] += ar[p.position] * g;
            ++p.position;
            g += step;
        }
        return true;
    };

    if (fading) {
        PreviewPlayer& f = preview_[1];
        const std::uint32_t n = std::min(frames, f.fade_left);
        const float step = -1.0f / static_cast<float>(preview_fade_frames_);
        const float g0 = static_cast<float>(f.fade_left) / static_cast<float>(preview_fade_frames_);
        if (!read(f, 0, n, g0, step)) {
            f.fade_left = 0;
        } else {
            f.fade_left -= n;
        }
        if (f.fade_left == 0) {
            f = PreviewPlayer{};
        }
    }
    if (playing) {
        PreviewPlayer& p = preview_[0];
        const std::uint32_t at = std::min(preview_start_, frames);
        if (!read(p, at, frames - at, 1.0f, 0.0f)) {
            p.state = PreviewState::off; // played once to its end
        }
    }
    preview_publish();
}

} // namespace pun::engine
