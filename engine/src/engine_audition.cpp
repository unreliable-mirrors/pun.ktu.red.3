// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// AUDITION (issue #105, ADR 0130, 0133; see engine.hpp and audition.hpp):
// the Engine's audition voice.
//
// The control thread pushes a request on audition_requests_ and then an
// audition command carrying its serial; when the command is due, the audio
// thread pops requests up to that serial (one left behind by a command that
// was not sent, or dropped by prepare(), is skipped). The voice renders into
// one block of its own (audition_left_ / _right_), up to each command's
// frame, which master() adds to MAIN or cue() to the CUE bus. No
// allocation, locks, I/O or waiting on the audio thread (ADR 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>

namespace pun::engine {

bool Engine::push_audition(const AuditionRequest& request) noexcept
{
    // Both pushes succeed or neither is made (one producer: free space only
    // grows until it pushes).
    if (!audition_requests_.can_push() || !commands_.can_push()) {
        return false;
    }
    AuditionRequest r = request;
    r.serial = ++audition_serial_;
    (void)audition_requests_.try_push(r);
    return commands_.try_push(Command::make_audition(r.serial));
}

bool Engine::start_audition(std::size_t track, SoundSlot sound, const AuditionRegion& region) noexcept
{
    if (track >= track_count_) {
        return false;
    }
    AuditionRequest r;
    r.op = AuditionOp::start;
    r.sound = sound;
    r.track = static_cast<std::uint32_t>(track);
    r.region = region;
    return push_audition(r);
}

bool Engine::move_audition(std::int64_t start, std::int64_t end) noexcept
{
    AuditionRequest r;
    r.op = AuditionOp::move;
    r.region.start = start;
    r.region.end = end;
    return push_audition(r);
}

bool Engine::stop_audition() noexcept
{
    AuditionRequest r;
    r.op = AuditionOp::stop;
    return push_audition(r);
}

void Engine::prepare_audition(double sample_rate)
{
    for (AuditionVoice& v : audition_) {
        v.prepare(sample_rate);
    }
    audition_owner_[0] = nullptr;
    audition_owner_[1] = nullptr;
    audition_left_.assign(max_block_size_, 0.0f);
    audition_right_.assign(max_block_size_, 0.0f);
    audition_fill_ = 0;
    audition_used_ = false;
    audition_playing_.store(false, std::memory_order_relaxed);
    audition_on_cue_.store(false, std::memory_order_relaxed);
}

void Engine::audition_command(std::uint32_t serial, std::int64_t now) noexcept
{
    audition_render(static_cast<std::uint32_t>(now - sample_time_));
    AuditionRequest r;
    while (audition_requests_.try_pop(r)) {
        if (r.serial == serial) {
            audition_apply(r);
            return;
        }
    }
}

void Engine::audition_apply(const AuditionRequest& request) noexcept
{
    switch (request.op) {
    case AuditionOp::start: {
        audition_fade();
        if (export_.load(std::memory_order_relaxed) || request.track >= track_count_) {
            return;
        }
        const ProjectSnapshot* snapshot = instruments_[request.track]->snapshot;
        if (snapshot == nullptr) {
            return;
        }
        const SoundView view = view_of(snapshot->zone, request.sound);
        const Sample* sound = view.source != nullptr ? view.source : view.sample;
        if (sound == nullptr) {
            return;
        }
        audition_[0].start(*sound, request.region, view.channels); // issue #294: CHANNELS
        audition_owner_[0] = audition_[0].active() ? snapshot : nullptr;
        return;
    }
    case AuditionOp::move:
        audition_[0].move(request.region.start, request.region.end);
        return;
    case AuditionOp::stop:
        audition_fade();
        return;
    }
}

void Engine::audition_fade() noexcept
{
    if (!audition_[0].active()) {
        return;
    }
    // An older one still fading (two presses within 5 ms) is cut.
    audition_[1] = audition_[0];
    audition_owner_[1] = audition_owner_[0];
    audition_[1].fade_out();
    audition_[0].stop_now();
    audition_owner_[0] = nullptr;
}

void Engine::audition_render(std::uint32_t to) noexcept
{
    to = std::min(to, max_block_size_);
    if (to <= audition_fill_) {
        return;
    }
    float* l = audition_left_.data();
    float* r = audition_right_.data();
    if (!audition_[0].active() && !audition_[1].active()) {
        if (audition_used_) {
            std::fill(l + audition_fill_, l + to, 0.0f);
            std::fill(r + audition_fill_, r + to, 0.0f);
        }
        audition_fill_ = to;
        return;
    }
    if (!audition_used_) { // the first sound in this block: silence before it
        std::fill_n(l, audition_fill_, 0.0f);
        std::fill_n(r, audition_fill_, 0.0f);
        audition_used_ = true;
    }
    const std::uint32_t n = to - audition_fill_;
    std::fill_n(l + audition_fill_, n, 0.0f);
    std::fill_n(r + audition_fill_, n, 0.0f);
    const SincResampler resampler(pool_.sinc_table());
    for (AuditionVoice& v : audition_) {
        v.render_add(resampler, l + audition_fill_, r + audition_fill_, n);
    }
    audition_fill_ = to;
}

void Engine::audition_end_block() noexcept
{
    for (std::size_t i = 0; i < 2; ++i) {
        if (!audition_[i].active()) {
            audition_owner_[i] = nullptr; // let go of its snapshot
        }
    }
    audition_playing_.store(audition_[0].active(), std::memory_order_relaxed);
    audition_on_cue_.store(cue_now_ && audition_[0].active(), std::memory_order_relaxed);
}

} // namespace pun::engine
