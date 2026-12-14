// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HEAR (issue #327, ADR 0362; see engine.hpp): an extra player that loops
// one clip with a track's sound, on CUE when it is live, else on MAIN.
//
// Its voices come from a pool of their own (hear_pool_, one zone), which
// follows the heard track's zone settings block by block and plays its
// notes with the track's snapshot and pitch copies, the way the track's
// own voices do; the track's voices, MIDI FX, modulators and clip player
// are never touched. The pool renders into one block of its own
// (hear_left_ / _right_), which goes through the track's Level and Pan
// (hear_channel_) and then into the CUE bus or MAIN where the CLICK goes.
//
// Its clock: tick 0 is the grid beat it started on (the next bar line
// while the transport runs, else the command's frame); from there it counts
// the grid's beats, which run whether or not the transport plays. No
// allocation, locks, I/O or waiting on the audio thread (ADR 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pun::engine {

namespace {

// Floor modulo for HEAR ticks.
std::int64_t hear_mod(std::int64_t tick, std::int64_t length) noexcept
{
    const std::int64_t m = tick % length;
    return m < 0 ? m + length : m;
}

} // namespace

bool Engine::start_hear(std::size_t track, ClipId clip)
{
    if (track >= track_count_ || clip == no_clip) {
        return false;
    }
    const std::shared_ptr<const Clip> c = clip_store_.get(clip);
    if (c == nullptr) {
        return false;
    }
    // Its keys, so a track that isn't selected has copies to play.
    if (const std::vector<std::uint8_t> pitches = used_pitches(c->contents()); !pitches.empty()) {
        request_pitch_keys(track, pitches);
    }
    return push_command(Command::make_hear(true, static_cast<std::uint8_t>(track), clip));
}

bool Engine::stop_hear() noexcept
{
    return push_command(Command::make_hear(false));
}

HearStatus Engine::hear_status() const noexcept
{
    const std::uint64_t v = hear_status_.load(std::memory_order_relaxed);
    HearStatus s;
    s.clip = static_cast<ClipId>(v & 0xFFFFFFFFu);
    s.track = static_cast<std::uint32_t>((v >> 32) & 0xFFu);
    s.state = static_cast<HearState>((v >> 40) & 0xFFu);
    s.on_cue = ((v >> 48) & 1u) != 0;
    return s;
}

void Engine::hear_publish() noexcept
{
    const bool on = hear_.state != HearState::off;
    const std::uint64_t v = (on ? static_cast<std::uint64_t>(hear_.clip) : 0u) |
                            (on ? static_cast<std::uint64_t>(hear_.track & 0xFFu) << 32 : 0u) |
                            static_cast<std::uint64_t>(hear_.state) << 40 |
                            static_cast<std::uint64_t>(on && cue_now_ ? 1u : 0u) << 48;
    hear_status_.store(v, std::memory_order_relaxed);
}

void Engine::prepare_hear(double sample_rate, std::uint32_t ramp_frames)
{
    hear_pool_.prepare(sample_rate); // every voice silent
    hear_left_.assign(max_block_size_, 0.0f);
    hear_right_.assign(max_block_size_, 0.0f);
    hear_ramp_ = std::max<std::uint32_t>(ramp_frames, 1);
    hear_channel_.prepare(hear_ramp_);
    hear_ = HearPlayer{};
    hear_frames_ = 0;
    hear_used_ = false;
    hear_sounding_ = false;
    hear_zone_ = 0xFFFFFFFFu;
    hear_publish();
}

void Engine::hear_command(const HearCommand& c, std::int64_t now) noexcept
{
    hear_stop(now); // one at a time: a start replaces it
    if (!c.start || export_.load(std::memory_order_relaxed) || c.track >= track_count_ || c.clip == no_clip) {
        return;
    }
    hear_.clip = c.clip;
    hear_.track = c.track;
    hear_.state = HearState::waiting;
    hear_.sounding_count = 0;
    if (hear_zone_ != c.track) {
        // Another track's sound (or the first): the pool follows its zone
        // from here (a note on takes its zone too), at its Level and Pan.
        hear_zone_ = c.track;
        hear_channel_.set_level_db(channels_[c.track].level_db());
        hear_channel_.set_pan(channels_[c.track].pan());
        if (!hear_sounding_) {
            hear_channel_.prepare(hear_ramp_); // settled there: nothing sounds to glide from
        }
    }
    if (!hear_used_) { // the block so far was silent
        std::fill_n(hear_left_.data(), hear_frames_, 0.0f);
        std::fill_n(hear_right_.data(), hear_frames_, 0.0f);
        hear_used_ = true;
    }
    hear_publish();
}

void Engine::hear_begin_block(std::uint32_t frames) noexcept
{
    hear_frames_ = frames;
    hear_used_ = false;
    if (export_.load(std::memory_order_relaxed)) {
        hear_cut();
    }
    if (hear_.state == HearState::off && !hear_sounding_) {
        return; // no cost while nothing is heard
    }
    // The pool follows the heard track's zone as its own voices do.
    if (hear_zone_ < track_count_) {
        if (const ProjectSnapshot* snapshot = instruments_[hear_zone_]->snapshot; snapshot != nullptr) {
            const SamplerZone& zone = snapshot->zone;
            hear_pool_.set_direction(0, zone.direction);
            hear_pool_.set_loop(0, zone);
            hear_pool_.set_balance(0, zone);
            hear_pool_.set_envelope(0, zone);
            hear_pool_.set_filter(0, zone);
            hear_pool_.set_osc(0, zone);
            hear_pool_.set_speech(0, zone); // issue #351
            hear_pool_.set_fm(0, zone);
            hear_pool_.set_pitch_env(0, zone); // issue #333
        }
        hear_pool_.set_vari(0, static_cast<double>(varis_[hear_zone_].set.load(std::memory_order_relaxed)));
    }
    std::fill_n(hear_left_.data(), frames, 0.0f);
    std::fill_n(hear_right_.data(), frames, 0.0f);
    hear_used_ = true;
}

void Engine::hear_note_on(std::uint8_t pitch, float velocity, const SpeechNote& words, std::int64_t now) noexcept
{
    Instrument& in = *instruments_[hear_.track];
    const SamplerZone& zone = in.snapshot->zone;
    take_note_tempo(hear_pool_, zone); // issue #339
    const KeySource a = hear_pool_.note_on(0, zone, zone.may_play_uncached, in.snapshot, in.pitches[0],
                                           in.pitches[1], pitch, velocity, now, words);
    // No current copy: the cache renders it next (no events: these are not
    // the track's notes).
    if (a == KeySource::live || a == KeySource::stale || a == KeySource::not_cached) {
        in.caches[0]->note_played(pitch);
    }
    const KeySource b = hear_pool_.last_b_source();
    if (b == KeySource::live || b == KeySource::stale || b == KeySource::not_cached) {
        in.caches[1]->note_played(hear_pool_.last_b_note());
    }
}

void Engine::hear_notes_off(std::int64_t now) noexcept
{
    for (std::uint32_t i = 0; i < hear_.sounding_count; ++i) {
        hear_pool_.note_off(0, hear_.sounding[i].pitch, now);
    }
    hear_.sounding_count = 0;
}

void Engine::hear_stop(std::int64_t now) noexcept
{
    if (hear_.state == HearState::off) {
        return;
    }
    hear_notes_off(now);
    hear_pool_.release_all(now, panic_release_frames_); // click-free, as PANIC's
    hear_.state = HearState::off;
    hear_.clip = no_clip;
    hear_publish();
}

void Engine::hear_cut() noexcept
{
    hear_pool_.cut_all();
    hear_.state = HearState::off;
    hear_.clip = no_clip;
    hear_.sounding_count = 0;
    hear_sounding_ = false;
    hear_publish();
}

std::uint32_t Engine::hear_play(std::uint32_t pos, std::uint32_t end) noexcept
{
    const std::int64_t now = sample_time_ + pos;
    const GridState g = clock_->grid();
    const bool at_beat = g.frames_to_next_beat == 0; // this frame is a beat boundary
    const double beat = at_beat ? static_cast<double>(g.next_beat) : g.beat_position; // the grid here
    const auto until = [&](std::int64_t frames) {
        frames = std::max<std::int64_t>(frames, 1);
        return frames < static_cast<std::int64_t>(end - pos) ? pos + static_cast<std::uint32_t>(frames) : end;
    };

    if (hear_.state == HearState::waiting) {
        // While the transport runs (or is about to: armed, counting in),
        // from the grid's next bar line, where the transport's bars fall;
        // stopped, at once.
        const TransportState s = clock_->state();
        const bool running = s.playing || s.armed || count_in_ != CountIn::none;
        if (running && g.frames_to_next_beat >= 0 && !(at_beat && g.next_beat_in_bar() == 0)) {
            return at_beat ? until(1) : until(g.frames_to_next_beat); // back at the next beat
        }
        hear_.state = HearState::playing;
        hear_.origin_beat = beat;
        hear_.next_tick = 0;
        hear_.version = 0;
        hear_.sounding_count = 0;
        hear_publish();
    }

    const Clip* clip = clips_now_ != nullptr ? clips_now_->find(hear_.clip) : nullptr;
    if (clip == nullptr || hear_.track >= track_count_ || instruments_[hear_.track]->snapshot == nullptr) {
        hear_stop(now); // its clip removed, or the track's sound gone
        return end;
    }
    constexpr std::int64_t tpb = ticks_per_beat;
    const std::int64_t len = std::max<std::int64_t>(1, static_cast<std::int64_t>(clip->length_ticks()));
    const std::span<const ClipNote> notes = clip->notes();

    double rel = (beat - hear_.origin_beat) * static_cast<double>(tpb); // HEAR ticks here
    if (rel < -1.0 || rel + static_cast<double>(tpb) < static_cast<double>(hear_.next_tick)) {
        // The grid went back (an outside clock): from its tick 0 again, here.
        hear_notes_off(now);
        hear_.origin_beat = beat;
        hear_.next_tick = 0;
        rel = 0.0;
    }
    const auto tick_now = static_cast<std::int64_t>(std::floor(rel + 1e-6));

    if (hear_.version != clip->version()) {
        // An edit: find each sounding note again. Gone: its note off now;
        // still there: its end as it is now.
        for (std::uint32_t i = hear_.sounding_count; i-- > 0;) {
            HearNote& v = hear_.sounding[i];
            const ClipNote* found = nullptr;
            for (std::size_t j = clip->first_note_at_or_after(v.start); j < notes.size() && notes[j].start == v.start;
                 ++j) {
                if (notes[j].pitch == v.pitch) {
                    found = &notes[j];
                    break;
                }
            }
            if (found == nullptr) {
                hear_pool_.note_off(0, v.pitch, now);
                v = hear_.sounding[--hear_.sounding_count];
            } else {
                v.end = v.loop_base + static_cast<std::int64_t>(found->end());
            }
        }
        hear_.version = clip->version();
    }

    const auto offs_due = [&] {
        for (std::uint32_t i = hear_.sounding_count; i-- > 0;) {
            if (hear_.sounding[i].end <= tick_now) {
                hear_pool_.note_off(0, hear_.sounding[i].pitch, now);
                hear_.sounding[i] = hear_.sounding[--hear_.sounding_count];
            }
        }
    };
    offs_due();

    // Note ons from next_tick to tick_now, loop by loop.
    std::int64_t from = hear_.next_tick;
    while (from <= tick_now) {
        const std::int64_t c = hear_mod(from, len);
        const std::int64_t base = from - c;
        const std::int64_t last = std::min(len - 1, c + (tick_now - from));
        for (std::size_t j = clip->first_note_at_or_after(static_cast<ClipTick>(c));
             j < notes.size() && static_cast<std::int64_t>(notes[j].start) <= last; ++j) {
            const ClipNote& n = notes[j];
            for (std::uint32_t i = 0; i < hear_.sounding_count; ++i) {
                if (hear_.sounding[i].pitch == n.pitch) { // never left hanging under a new one
                    hear_pool_.note_off(0, n.pitch, now);
                    hear_.sounding[i] = hear_.sounding[--hear_.sounding_count];
                    break;
                }
            }
            hear_note_on(n.pitch, static_cast<float>(n.velocity) / 127.0f,
                         SpeechNote{clip->text_id(), clip->note_syllable(j)}, now); // issue #350
            hear_.sounding[hear_.sounding_count++] =
                HearNote{base + static_cast<std::int64_t>(n.end()), base, n.start, n.pitch};
        }
        from = base + last + 1;
    }
    hear_.next_tick = std::max(hear_.next_tick, tick_now + 1);
    offs_due(); // a note shorter than this frame's ticks

    // The next event: a note off or the next note on.
    std::int64_t next_event = std::numeric_limits<std::int64_t>::max();
    for (std::uint32_t i = 0; i < hear_.sounding_count; ++i) {
        next_event = std::min(next_event, hear_.sounding[i].end);
    }
    if (!notes.empty()) {
        const std::int64_t c_now = hear_mod(tick_now, len);
        const std::int64_t base_now = tick_now - c_now;
        const std::size_t j = clip->first_note_at_or_after(static_cast<ClipTick>(c_now + 1));
        next_event = std::min(next_event, j < notes.size() ? base_now + static_cast<std::int64_t>(notes[j].start)
                                                           : base_now + len + notes.front().start);
    }
    if (next_event == std::numeric_limits<std::int64_t>::max()) {
        return end; // an empty clip: nothing to play
    }
    // Its frame at this beat's length (a boundary first: the next beat
    // may be longer or shorter, so come back there).
    const double tempo = at_beat ? g.next_tempo_bpm : g.tempo_bpm;
    const double beat_frames = !at_beat && g.beat_frames > 0 ? static_cast<double>(g.beat_frames)
                                                              : 60.0 * sample_rate_ / std::max(tempo, 1.0);
    auto frames_to = static_cast<std::int64_t>(
        std::ceil((static_cast<double>(next_event) - rel) * beat_frames / static_cast<double>(tpb) - 1e-6));
    if (!at_beat && g.frames_to_next_beat > 0) {
        frames_to = std::min(frames_to, g.frames_to_next_beat);
    }
    return until(frames_to);
}

void Engine::hear_render(std::uint32_t pos, std::uint32_t end, std::int64_t now) noexcept
{
    hear_pool_.render(hear_left_.data() + pos, hear_right_.data() + pos, end - pos, now);
}

void Engine::hear_end_block(std::uint32_t frames) noexcept
{
    if (!hear_used_) {
        return;
    }
    float* l = hear_left_.data();
    float* r = hear_right_.data();
    // Still sounding? Once it is off, its voices done and its block silent
    // (a filter's tail rung out), it costs nothing again.
    if (hear_.state == HearState::off && hear_pool_.active_voices() == 0) {
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            peak = std::max({peak, std::abs(l[i]), std::abs(r[i])});
        }
        hear_sounding_ = peak > 1e-6f;
    } else {
        hear_sounding_ = true;
    }
    // The track's Level and Pan (not its MUTE or SOLO).
    if (hear_zone_ < track_count_) {
        const TrackChannel& c = channels_[hear_zone_];
        hear_channel_.begin_block(c.level_db(), c.pan());
    }
    hear_channel_.apply(l, r, frames);
    hear_publish(); // CUE or MAIN, as of this block
}

void Engine::hear_mix(float* left, float* right, std::uint32_t frames) const noexcept
{
    const float* l = hear_left_.data();
    const float* r = hear_right_.data();
    for (std::uint32_t i = 0; i < frames; ++i) {
        left[i] += l[i];
        right[i] += r[i];
    }
}

} // namespace pun::engine
