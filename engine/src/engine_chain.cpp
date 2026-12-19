// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SONG CHAIN (issue #144, ADR 0170): the chain's edits and undo, and the
// chain in a set. Control thread only: the audio thread sees the chain as
// the Chain version it acquires (#145).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <utility>

namespace pun::engine {

namespace {

ChainEditResult chain_result(ChainEditStatus status, std::size_t index, std::uint64_t version)
{
    ChainEditResult r;
    r.status = status;
    r.index = index;
    r.version = version;
    return r;
}

} // namespace

ChainContents Engine::chain_contents_for_store(ChainContents contents) const
{
    contents.steps.erase(std::remove_if(contents.steps.begin(), contents.steps.end(),
                                        [this](const ChainStep& s) { return scene_store_.get(s.scene) == nullptr; }),
                         contents.steps.end());
    return normalize(std::move(contents));
}

ChainEditResult Engine::edit_chain(ChainContents after, std::size_t index, bool continues_gesture)
{
    ChainContents before = chain_store_.contents();
    if (!chain_store_.set(std::move(after))) {
        return chain_result(ChainEditStatus::unchanged, index, chain_store_.version());
    }
    if (continues_gesture) {
        chain_history_.extend(std::move(before), chain_store_.contents());
    } else {
        chain_history_.push(std::move(before), chain_store_.contents());
    }
    return chain_result(ChainEditStatus::done, index, chain_store_.version());
}

ChainEditResult Engine::append_chain_step(SceneId scene, std::uint32_t length, std::uint32_t repeat)
{
    return insert_chain_step(no_index, scene, length, repeat);
}

ChainEditResult Engine::insert_chain_step(std::size_t at, SceneId scene, std::uint32_t length, std::uint32_t repeat)
{
    if (scene_store_.get(scene) == nullptr) {
        return chain_result(ChainEditStatus::no_such_scene, no_index, chain_store_.version());
    }
    ChainContents c = chain_store_.contents();
    if (c.steps.size() >= chain_steps_max) {
        return chain_result(ChainEditStatus::full, no_index, chain_store_.version());
    }
    at = std::min(at, c.steps.size());
    ChainStep step;
    step.scene = scene;
    step.length = length;
    step.repeat = repeat;
    c.steps.insert(c.steps.begin() + static_cast<std::ptrdiff_t>(at), normalize(step));
    return edit_chain(std::move(c), at);
}

ChainEditResult Engine::move_chain_step(std::size_t index, std::size_t to)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    to = std::min(to, c.steps.size() - 1);
    const ChainStep step = c.steps[index];
    c.steps.erase(c.steps.begin() + static_cast<std::ptrdiff_t>(index));
    c.steps.insert(c.steps.begin() + static_cast<std::ptrdiff_t>(to), step);
    return edit_chain(std::move(c), to);
}

ChainEditResult Engine::set_chain_step_scene(std::size_t index, SceneId scene)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    if (scene_store_.get(scene) == nullptr) {
        return chain_result(ChainEditStatus::no_such_scene, index, chain_store_.version());
    }
    c.steps[index].scene = scene;
    return edit_chain(std::move(c), index);
}

ChainEditResult Engine::set_chain_step_length(std::size_t index, std::uint32_t length, bool continues_gesture)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    c.steps[index].length = length;
    return edit_chain(std::move(c), index, continues_gesture);
}

ChainEditResult Engine::set_chain_step_repeat(std::size_t index, std::uint32_t repeat, bool continues_gesture)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    c.steps[index].repeat = repeat;
    return edit_chain(std::move(c), index, continues_gesture);
}

ChainEditResult Engine::duplicate_chain_step(std::size_t index)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    if (c.steps.size() >= chain_steps_max) {
        return chain_result(ChainEditStatus::full, index, chain_store_.version());
    }
    ChainStep copy = c.steps[index];
    copy.id = no_chain_step; // a step of its own
    c.steps.insert(c.steps.begin() + static_cast<std::ptrdiff_t>(index) + 1, copy);
    return edit_chain(std::move(c), index + 1);
}

ChainEditResult Engine::delete_chain_step(std::size_t index)
{
    ChainContents c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return chain_result(ChainEditStatus::no_step, no_index, chain_store_.version());
    }
    c.steps.erase(c.steps.begin() + static_cast<std::ptrdiff_t>(index));
    return edit_chain(std::move(c), index);
}

ChainEditResult Engine::set_chain_loop(bool loop)
{
    ChainContents c = chain_store_.contents();
    c.loop = loop;
    return edit_chain(std::move(c), no_index);
}

ChainEditResult Engine::undo_chain()
{
    std::optional<ChainHistoryStep> step = chain_history_.take_undo();
    if (!step) {
        return chain_result(ChainEditStatus::nothing, no_index, chain_store_.version());
    }
    (void)chain_store_.set(chain_contents_for_store(std::move(step->before)));
    return chain_result(ChainEditStatus::done, no_index, chain_store_.version());
}

ChainEditResult Engine::redo_chain()
{
    std::optional<ChainHistoryStep> step = chain_history_.take_redo();
    if (!step) {
        return chain_result(ChainEditStatus::nothing, no_index, chain_store_.version());
    }
    (void)chain_store_.set(chain_contents_for_store(std::move(step->after)));
    return chain_result(ChainEditStatus::done, no_index, chain_store_.version());
}

bool Engine::restore_chain_contents(const ChainContents& want)
{
    return chain_store_.set(chain_contents_for_store(want));
}

std::uint32_t Engine::chain_step_bars(std::size_t index) const
{
    const ChainContents& c = chain_store_.contents();
    if (index >= c.steps.size()) {
        return 0;
    }
    const ChainStep& step = c.steps[index];
    return step.scene_length() ? scene_length_bars(step.scene) : step.length;
}

// ---- the chain in a set -------------------------------------------------------

void Engine::capture_chain(SetState& state) const
{
    const ChainContents& c = chain_store_.contents();
    state.chain.loop = c.loop;
    state.chain.steps.clear();
    state.chain.steps.reserve(c.steps.size());
    for (const ChainStep& s : c.steps) {
        state.chain.steps.push_back({s.scene, s.length, s.repeat});
    }
}

void Engine::restore_chain(const SetState& state)
{
    // The undo history belongs to the set it was made in.
    chain_history_.clear();
    ChainContents c;
    c.loop = state.chain.loop;
    c.steps.reserve(state.chain.steps.size());
    for (const SetChainStep& s : state.chain.steps) {
        ChainStep step;
        step.scene = s.scene;
        step.length = s.length;
        step.repeat = s.repeat;
        c.steps.push_back(step);
    }
    (void)chain_store_.assign(chain_contents_for_store(std::move(c)));
}

} // namespace pun::engine
