// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SONG CHAIN: the model, the store and the history (issue #144, ADR 0170).

#include <pun/engine/chain.hpp>

#include <algorithm>
#include <utility>

namespace pun::engine {

// --- model -------------------------------------------------------------------

bool ChainContents::same_as(const ChainContents& o) const noexcept
{
    return loop == o.loop && std::equal(steps.begin(), steps.end(), o.steps.begin(), o.steps.end(),
                                        [](const ChainStep& a, const ChainStep& b) { return a.same_as(b); });
}

ChainStep normalize(ChainStep step) noexcept
{
    step.repeat = std::clamp(step.repeat, ChainStep::repeat_min, ChainStep::repeat_max);
    step.length = std::min(step.length, ChainStep::max_length);
    return step;
}

ChainContents normalize(ChainContents contents)
{
    contents.steps.erase(std::remove_if(contents.steps.begin(), contents.steps.end(),
                                        [](const ChainStep& s) { return s.scene == no_scene; }),
                         contents.steps.end());
    if (contents.steps.size() > chain_steps_max) {
        contents.steps.resize(chain_steps_max);
    }
    for (ChainStep& s : contents.steps) {
        s = normalize(s);
    }
    return contents;
}

Chain::Chain(std::uint64_t version, ChainContents contents) : version_(version), contents_(std::move(contents)) {}

std::size_t chain_steps_of(std::span<const ChainStep> steps, SceneId scene) noexcept
{
    if (scene == no_scene) {
        return 0;
    }
    return static_cast<std::size_t>(
        std::count_if(steps.begin(), steps.end(), [scene](const ChainStep& s) { return s.scene == scene; }));
}

std::size_t Chain::steps_of(SceneId scene) const noexcept
{
    return chain_steps_of(contents_.steps, scene);
}

std::size_t Chain::index_of(ChainStepId id) const noexcept
{
    if (id == no_chain_step) {
        return no_index;
    }
    for (std::size_t i = 0; i < contents_.steps.size(); ++i) {
        if (contents_.steps[i].id == id) {
            return i;
        }
    }
    return no_index;
}

std::uint32_t chain_step_bars(const ChainStep& step, const SceneSet* scenes, std::uint32_t beats_per_bar,
                              const ClipSet* clips) noexcept
{
    if (!step.scene_length()) {
        return step.length;
    }
    const Scene* scene = scenes != nullptr ? scenes->find(step.scene) : nullptr;
    return scene != nullptr ? scene_bars(scene->contents(), clips, beats_per_bar) : 0u;
}

// --- store -------------------------------------------------------------------

ChainStore::ChainStore(std::size_t retire_capacity) : exchange_(retire_capacity) {}

bool ChainStore::set(ChainContents contents)
{
    contents = normalize(std::move(contents));
    for (ChainStep& s : contents.steps) {
        if (s.id == no_chain_step) {
            s.id = next_id_++;
        } else {
            next_id_ = std::max(next_id_, s.id + 1);
        }
    }
    if (contents == contents_) {
        return false;
    }
    contents_ = std::move(contents);
    ++version_;
    changes_.fetch_add(1, std::memory_order_acq_rel);
    publish();
    return true;
}

bool ChainStore::assign(ChainContents contents)
{
    contents = normalize(std::move(contents));
    if (contents.same_as(contents_)) {
        return false;
    }
    for (ChainStep& s : contents.steps) {
        s.id = no_chain_step;
    }
    return set(std::move(contents));
}

void ChainStore::publish()
{
    exchange_.publish(std::make_unique<const Chain>(version_, contents_));
}

// --- history -----------------------------------------------------------------

void ChainHistory::push(ChainContents before, ChainContents after)
{
    redo_.clear();
    undo_.push_back({std::move(before), std::move(after)});
    while (undo_.size() > depth_) {
        undo_.pop_front();
    }
}

void ChainHistory::extend(ChainContents before, ChainContents after)
{
    if (redo_.empty() && !undo_.empty() && undo_.back().after == before) {
        undo_.back().after = std::move(after);
        return;
    }
    push(std::move(before), std::move(after));
}

std::optional<ChainHistoryStep> ChainHistory::take_undo()
{
    if (undo_.empty()) {
        return std::nullopt;
    }
    ChainHistoryStep step = std::move(undo_.back());
    undo_.pop_back();
    redo_.push_back(step);
    return step;
}

std::optional<ChainHistoryStep> ChainHistory::take_redo()
{
    if (redo_.empty()) {
        return std::nullopt;
    }
    ChainHistoryStep step = std::move(redo_.back());
    redo_.pop_back();
    undo_.push_back(step);
    return step;
}

} // namespace pun::engine
