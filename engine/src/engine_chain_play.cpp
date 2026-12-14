// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Playing the SONG CHAIN (issue #145, ADR 0170, 0171; engine.hpp). The
// control side pushes ChainCommands; the audio thread plays the chain it
// acquires each block (chain_now_) through the scene launch path
// (scene_pending_, source chain). Steps are counted on the grid's bar lines
// (chain_bar_line, called by play_clips before the scene's own bar line);
// a step that has played its bars launches the next, due on that same bar
// line. Audio-thread code here allocates nothing and takes no lock.

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

namespace pun::engine {

namespace {

std::uint16_t sat16(std::uint64_t v) noexcept
{
    return static_cast<std::uint16_t>(std::min<std::uint64_t>(v, 0xFFFFu));
}

std::uint8_t sat8(std::uint64_t v) noexcept
{
    return static_cast<std::uint8_t>(std::min<std::uint64_t>(v, 0xFFu));
}

static_assert(sizeof(ChainPositionEvent) == 16, "two words under the seqlock");

} // namespace

// ---- control thread ---------------------------------------------------------

void Engine::request_chain_keys()
{
    plan_scene_tempos(); // issue #339: the clips' keys now
    std::vector<SceneId> seen;
    for (const ChainStep& step : chain_store_.contents().steps) {
        if (std::find(seen.begin(), seen.end(), step.scene) != seen.end()) {
            continue;
        }
        seen.push_back(step.scene);
        const std::shared_ptr<const Scene> s = scene_store_.get(step.scene);
        if (s == nullptr) {
            continue;
        }
        for (std::size_t t = 0; t < s->slot_count() && t < players_.size(); ++t) {
            if (const ClipId id = s->slot(t); id != no_clip) {
                if (const std::shared_ptr<const Clip> c = clip_store_.get(id); c != nullptr) {
                    if (const std::vector<std::uint8_t> pitches = used_pitches(c->contents()); !pitches.empty()) {
                        request_pitch_keys(t, pitches);
                    }
                }
            }
        }
    }
}

bool Engine::play_chain(std::size_t from_step)
{
    if (from_step >= chain_store_.size()) {
        return false;
    }
    request_chain_keys();
    return push_command(Command::make_chain(ChainAction::play, static_cast<std::uint16_t>(from_step)));
}

bool Engine::chain_jump(std::size_t step)
{
    if (step >= chain_steps_max) {
        return false;
    }
    request_chain_keys();
    return push_command(Command::make_chain(ChainAction::jump, static_cast<std::uint16_t>(step)));
}

ChainPositionEvent Engine::chain_position() const noexcept
{
    std::uint64_t w[2] = {};
    for (;;) {
        const std::uint32_t before = chain_seq_.load(std::memory_order_acquire);
        if ((before & 1u) != 0) {
            std::this_thread::yield(); // the audio thread is writing: two stores
            continue;
        }
        w[0] = chain_words_[0].load(std::memory_order_relaxed);
        w[1] = chain_words_[1].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (chain_seq_.load(std::memory_order_relaxed) == before) {
            break;
        }
    }
    ChainPositionEvent e{};
    std::memcpy(&e, w, sizeof e);
    return e;
}

// ---- audio thread -----------------------------------------------------------

void Engine::publish_chain_position(const ChainPositionEvent& e) noexcept
{
    std::uint64_t w[2] = {};
    std::memcpy(w, &e, sizeof e);
    // Seqlock writer (one writer: never waits).
    const std::uint32_t seq = chain_seq_.load(std::memory_order_relaxed);
    chain_seq_.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    chain_words_[0].store(w[0], std::memory_order_relaxed);
    chain_words_[1].store(w[1], std::memory_order_relaxed);
    chain_seq_.store(seq + 2, std::memory_order_release);
}

bool Engine::start_transport(bool count_in) noexcept
{
    // The count-in (issue #78): PLAY from stopped waits for the next bar
    // line, counts, and arms the clock on its last beat.
    const TransportState s = clock_->state();
    const std::uint32_t bars = count_in_bars_.load(std::memory_order_relaxed);
    if (!count_in) {
        const bool counting = count_in_ != CountIn::none;
        count_in_ = CountIn::none;
        return clock_->start() || counting;
    }
    if (count_in_ != CountIn::none) {
        return false; // PLAY again while counting
    }
    if (bars > 0 && !s.playing && !s.armed && !export_.load(std::memory_order_relaxed)) {
        count_in_ = CountIn::waiting;
        count_in_bars_now_ = bars;
        return true;
    }
    return clock_->start();
}

std::uint32_t Engine::chain_bars_of(const ChainStep& step) const noexcept
{
    if (step.id == chain_.step && step.scene_length() && step.scene == chain_.auto_scene) {
        // The playing step's AUTO length, as taken when it started (ADR 0170).
        const Scene* s = scenes_now_ != nullptr ? scenes_now_->find(step.scene) : nullptr;
        if (s != nullptr && s->contents().is_auto()) {
            return chain_.auto_bars;
        }
    }
    return std::max(pun::engine::chain_step_bars(step, scenes_now_, clock_->grid().beats_per_bar, clips_now_), 1u);
}

void Engine::post_chain_position(std::int64_t now) noexcept
{
    ChainPositionEvent e{};
    const Chain* ch = chain_now_;
    const std::size_t size = ch != nullptr ? ch->size() : 0;
    if (chain_.active) {
        e.flags = ChainPositionEvent::playing;
        if (chain_.held) {
            e.flags |= ChainPositionEvent::held;
        }
        // Where the playing step is now (deleted: where it was).
        std::size_t index = chain_.index;
        const ChainStep* st = nullptr;
        if (chain_.step != no_chain_step && ch != nullptr) {
            if (const std::size_t i = ch->index_of(chain_.step); i != no_index) {
                index = i;
                st = ch->at(i);
            }
        }
        std::uint64_t elapsed = 0;
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < size; ++i) {
            const ChainStep& s = *ch->at(i);
            const std::uint64_t bars = static_cast<std::uint64_t>(chain_bars_of(s)) * s.repeat;
            total += bars;
            if (i < index) {
                elapsed += bars;
            }
        }
        if (chain_.step != no_chain_step) {
            e.step_id = chain_.step;
            e.step = sat8(index);
            elapsed += chain_.played;
            if (st != nullptr) {
                const std::uint32_t bars = chain_bars_of(*st);
                e.bars = sat16(bars);
                e.repeats = sat8(st->repeat);
                e.bar = sat8(chain_.played % bars);
                e.pass = sat8(chain_.played / bars);
            }
        }
        e.elapsed = sat16(elapsed);
        e.total = sat16(total);
        ChainPositionEvent::Next next = ChainPositionEvent::Next::end;
        std::size_t to = 0;
        if (chain_.launching) {
            e.flags |= ChainPositionEvent::cued;
            next = ChainPositionEvent::Next::step;
            to = chain_.launch_index;
        } else if (chain_.ending) {
            e.flags |= ChainPositionEvent::cued;
        } else {
            // After the playing step (deleted: the step now at its place).
            to = st != nullptr ? index + 1 : index;
            if (to < size) {
                next = ChainPositionEvent::Next::step;
            } else if (size > 0 && ch->loop()) {
                next = ChainPositionEvent::Next::loop;
                to = 0;
            }
        }
        e.next = next == ChainPositionEvent::Next::end ? 0 : sat8(to);
        e.flags |= static_cast<std::uint8_t>(static_cast<std::uint8_t>(next) << ChainPositionEvent::next_shift);
    }
    publish_chain_position(e);
    post(Event::make_chain_position(e, now));
}

void Engine::chain_launch(std::size_t index, LaunchQuantize quantize, std::int64_t now) noexcept
{
    const ChainStep* st = chain_now_ != nullptr ? chain_now_->at(index) : nullptr;
    if (st == nullptr) {
        return;
    }
    // The scene launch path (issue #59), as a hand launch's but with the
    // source chain and the point given (the scene's own quantize ignored).
    ScenePending& sp = scene_pending_;
    if (sp.active && sp.scene != st->scene) {
        post_scene(sp.scene, SceneLaunchKind::cancelled, LaunchQuantize::project, now, sp.source); // replaced
    }
    sp.active = true;
    sp.resolved = false;
    sp.scene = st->scene;
    // The chain was acquired before the scenes: its scenes are in this snapshot
    // (one missing was deleted since: the launch is cancelled).
    sp.generation = scenes_now_ != nullptr ? (scenes_now_->generation() & 0xFFFFFFu) : 0u;
    sp.quantize = quantize;
    sp.source = SceneLaunchSource::chain;
    sp.resumed = false;
    chain_.launching = true;
    chain_.ending = false;
    chain_.launch_step = st->id;
    chain_.launch_index = index;
    resolve_scene_launch(now);
}

void Engine::chain_cue(std::size_t index, std::int64_t now, bool at_start) noexcept
{
    // On the next bar line; with the transport stopped, at its start.
    chain_launch(index, at_start || !clock_->state().playing ? LaunchQuantize::immediate : LaunchQuantize::bar, now);
    post_chain_position(now);
}

void Engine::chain_command(const ChainCommand& c, std::int64_t now) noexcept
{
    const Chain* ch = chain_now_;
    const std::size_t size = ch != nullptr ? ch->size() : 0;
    switch (c.action) {
    case ChainAction::play: {
        if (c.step >= size) {
            return; // an empty chain (or a step gone since): nothing
        }
        if (!chain_.active) {
            chain_ = ChainRun{};
            chain_.active = true;
        }
        chain_.held = false;
        chain_.index = c.step;
        const bool stopped = !clock_->state().playing;
        if (stopped && start_transport(true)) {
            post_transport(now); // as PLAY; the step launches with the transport's start
        }
        chain_cue(c.step, now, stopped);
        return;
    }
    case ChainAction::jump:
        if (!chain_.active || c.step >= size) {
            return;
        }
        chain_.held = false;
        chain_cue(c.step, now);
        return;
    case ChainAction::next:
    case ChainAction::previous: {
        if (!chain_.active || size == 0) {
            return;
        }
        std::size_t base = chain_.launching || chain_.step == no_chain_step ? chain_.launch_index : chain_.index;
        if (!chain_.launching && chain_.step != no_chain_step) {
            if (const std::size_t i = ch->index_of(chain_.step); i != no_index) {
                base = i;
            }
        }
        base = std::min(base, size - 1);
        std::size_t to = 0;
        if (c.action == ChainAction::next) {
            if (base + 1 < size) {
                to = base + 1;
            } else if (ch->loop()) {
                to = 0;
            } else {
                return;
            }
        } else {
            if (base > 0) {
                to = base - 1;
            } else if (ch->loop()) {
                to = size - 1;
            } else {
                return;
            }
        }
        chain_.held = false;
        chain_cue(to, now);
        return;
    }
    case ChainAction::resume: {
        if (!chain_.active || !chain_.held) {
            return;
        }
        chain_.held = false;
        // The step after the one that was playing (deleted: the one now at
        // its place); none had started: the one that was cued.
        std::size_t to = chain_.launch_index;
        if (chain_.step != no_chain_step) {
            const std::size_t i = ch != nullptr ? ch->index_of(chain_.step) : no_index;
            to = i != no_index ? i + 1 : chain_.index;
        }
        if (to < size) {
            chain_cue(to, now);
        } else if (size > 0 && ch->loop()) {
            chain_cue(0, now);
        } else {
            chain_.ending = true; // past the last step: the end, on the next bar line
            post_chain_position(now);
        }
        return;
    }
    }
}

void Engine::chain_hand_launch(bool stop_all, std::int64_t now) noexcept
{
    if (!chain_.active) {
        return;
    }
    if (stop_all) {
        stop_chain(now);
        return;
    }
    if (chain_.held) {
        return;
    }
    chain_.held = true; // the hand scene replaces any launch of the chain's
    chain_.launching = false;
    chain_.ending = false;
    post_chain_position(now);
}

void Engine::stop_chain(std::int64_t now) noexcept
{
    if (!chain_.active) {
        return;
    }
    chain_ = ChainRun{};
    post_chain_position(now);
}

void Engine::chain_landed(bool at_bar, std::int64_t now) noexcept
{
    if (!chain_.active || !chain_.launching) {
        return; // a chain launch of a chain stopped since (parked with the transport)
    }
    chain_.launching = false;
    chain_.step = chain_.launch_step;
    chain_.index = chain_.launch_index;
    chain_.played = 0;
    chain_.lead_in = !at_bar;
    chain_.auto_scene = no_scene;
    chain_.auto_bars = 0;
    const ChainStep* st = nullptr;
    if (chain_now_ != nullptr) {
        if (const std::size_t i = chain_now_->index_of(chain_.step); i != no_index) {
            chain_.index = i;
            st = chain_now_->at(i);
        }
    }
    if (st != nullptr && st->scene_length()) {
        // An AUTO scene's length is worked out as the step starts (ADR 0170).
        const Scene* s = scenes_now_ != nullptr ? scenes_now_->find(st->scene) : nullptr;
        if (s != nullptr && s->contents().is_auto()) {
            chain_.auto_scene = st->scene;
            chain_.auto_bars = scene_bars(s->contents(), clips_now_, clock_->grid().beats_per_bar);
        }
    }
    post_chain_position(now);
}

bool Engine::chain_go(std::size_t index, std::int64_t now) noexcept
{
    const std::size_t size = chain_now_ != nullptr ? chain_now_->size() : 0;
    if (index < size) {
        chain_launch(index, LaunchQuantize::bar, now); // due here: it lands on this bar line
        return false;
    }
    if (size > 0 && chain_now_->loop()) {
        chain_launch(0, LaunchQuantize::bar, now);
        return false;
    }
    chain_end(now);
    return true;
}

void Engine::chain_end(std::int64_t now) noexcept
{
    stop_chain(now);
    // As the transport's STOP (apply: TransportAction::stop).
    const bool counting = count_in_ != CountIn::none;
    count_in_ = CountIn::none;
    if (clock_->stop() || counting) {
        post_transport(now);
    }
    if (!clock_->state().playing) {
        midi_fx_release_holds(now); // GLIDE's HOLD lets go (ADR 0205)
        park_scene(now);
        for (std::size_t t = 0; t < players_.size(); ++t) {
            park_player(t, players_[t], now);
        }
        if (rec_active_ > 0) {
            rec_transport_stopped(now);
        }
    }
}

bool Engine::chain_bar_line(std::int64_t now) noexcept
{
    if (!chain_.active || chain_.held) {
        return false;
    }
    if (chain_.ending) {
        chain_end(now);
        return true;
    }
    if (chain_.launching) {
        if (scene_pending_.active && scene_pending_.source == SceneLaunchSource::chain) {
            return false; // it lands here (or once its scene reaches the snapshot)
        }
        // Cancelled (its scene was deleted): on from its place.
        chain_.launching = false;
        return chain_go(chain_.launch_index, now);
    }
    if (chain_.step == no_chain_step) {
        return false;
    }
    if (chain_.lead_in) {
        chain_.lead_in = false; // the end of a start off the bar line: bar 0 goes on
        post_chain_position(now);
        return false;
    }
    if (chain_.played < std::numeric_limits<std::uint32_t>::max()) {
        ++chain_.played;
    }
    const std::size_t i = chain_now_ != nullptr ? chain_now_->index_of(chain_.step) : no_index;
    if (i == no_index) {
        return chain_go(chain_.index, now); // deleted: it ends here, the step now at its place plays
    }
    chain_.index = i;
    const ChainStep& st = *chain_now_->at(i);
    // Read now: an edit counts from the next bar line; a step shortened below
    // the bars it has played ends here.
    const std::uint64_t bars = static_cast<std::uint64_t>(chain_bars_of(st)) * st.repeat;
    if (chain_.played >= bars) {
        return chain_go(i + 1, now);
    }
    post_chain_position(now);
    return false;
}

} // namespace pun::engine
