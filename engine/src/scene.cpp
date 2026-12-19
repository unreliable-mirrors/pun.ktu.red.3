// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Scenes: the model, the store and the history (issue #58).

#include <pun/engine/scene.hpp>
#include <pun/engine/scene_history.hpp>
#include <pun/engine/scene_store.hpp>

#include <algorithm>
#include <cstdio>

namespace pun::engine {

// --- model -------------------------------------------------------------------

SceneContents normalize(SceneContents contents)
{
    if (contents.beats != SceneContents::auto_beats) {
        contents.beats = std::min(contents.beats, SceneContents::max_beats);
    }
    if (static_cast<std::uint8_t>(contents.quantize) > static_cast<std::uint8_t>(LaunchQuantize::immediate)) {
        contents.quantize = LaunchQuantize::project;
    }
    contents.tempo_bpm = contents.tempo_bpm > 0.0 ? std::clamp(contents.tempo_bpm, SceneContents::min_tempo_bpm,
                                                              SceneContents::max_tempo_bpm)
                                                  : SceneContents::no_tempo; // (NaN too)
    contents.ramp_bars = std::min(contents.ramp_bars, SceneContents::max_ramp_bars);
    return contents;
}

SceneContents normalize(SceneContents contents, std::size_t tracks)
{
    contents.slots.resize(tracks, no_clip);
    return normalize(std::move(contents));
}

Scene::Scene(SceneId id, std::uint64_t version, SceneContents contents)
    : id_(id), version_(version), contents_(normalize(std::move(contents)))
{
}

// --- store -------------------------------------------------------------------

SceneSet::SceneSet(std::vector<std::shared_ptr<const Scene>> ordered, std::uint32_t generation)
    : ordered_(std::move(ordered)), generation_(generation)
{
    by_id_.reserve(ordered_.size());
    for (std::size_t i = 0; i < ordered_.size(); ++i) {
        by_id_.emplace_back(ordered_[i]->id(), static_cast<std::uint32_t>(i));
    }
    std::sort(by_id_.begin(), by_id_.end());
}

std::size_t SceneSet::index_of(SceneId id) const noexcept
{
    const auto it = std::partition_point(by_id_.begin(), by_id_.end(),
                                         [id](const std::pair<SceneId, std::uint32_t>& e) { return e.first < id; });
    return it != by_id_.end() && it->first == id ? it->second : no_index;
}

const Scene* SceneSet::find(SceneId id) const noexcept
{
    return at(index_of(id));
}

namespace {

// Its own length, or for AUTO its longest clip's (0 if none).
std::uint32_t own_or_longest_beats(const SceneContents& scene, const ClipSet* clips) noexcept
{
    if (!scene.is_auto()) {
        return scene.beats;
    }
    std::uint32_t beats = 0;
    if (clips != nullptr) {
        for (const ClipId id : scene.slots) {
            if (const Clip* c = id != no_clip ? clips->find(id) : nullptr; c != nullptr) {
                beats = std::max(beats, c->beats());
            }
        }
    }
    return beats;
}

} // namespace

std::uint32_t scene_beats(const SceneContents& scene, const ClipSet* clips) noexcept
{
    const std::uint32_t beats = own_or_longest_beats(scene, clips);
    return beats > 0 ? beats : clip_beats_per_bar;
}

std::uint32_t scene_bars(const SceneContents& scene, const ClipSet* clips, std::uint32_t beats_per_bar) noexcept
{
    return bars_holding(own_or_longest_beats(scene, clips), beats_per_bar); // none: 1 bar
}

namespace {

void name_scene(SceneContents& contents, SceneId id)
{
    if (contents.name.empty()) {
        char name[20];
        std::snprintf(name, sizeof name, "SCENE_%03u", static_cast<unsigned>(id));
        contents.name = name;
    }
}

} // namespace

// --- the set's UNDO (issue #460) ---------------------------------------------

const std::shared_ptr<const Scene>* ScenesPart::find(SceneId id) const noexcept
{
    for (const auto& s : scenes) {
        if (s->id() == id) {
            return &s;
        }
    }
    return nullptr;
}

bool operator==(const ScenesPart& a, const ScenesPart& b) noexcept
{
    if (a.scenes.size() != b.scenes.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.scenes.size(); ++i) {
        const Scene& x = *a.scenes[i];
        const Scene& y = *b.scenes[i];
        if (&x != &y && (x.id() != y.id() || !(x.contents() == y.contents()))) {
            return false;
        }
    }
    return true;
}

SceneStore::SceneStore(std::size_t retire_capacity) : exchange_(retire_capacity) {}

void SceneStore::insert(SceneId id, std::size_t at)
{
    at = std::min(at, order_.size());
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(at), id);
}

SceneId SceneStore::create(SceneContents contents, std::size_t at)
{
    const SceneId id = next_id_++;
    name_scene(contents, id);
    scenes_.emplace(id, std::make_shared<const Scene>(id, 1, std::move(contents)));
    insert(id, at);
    changed();
    publish();
    return id;
}

bool SceneStore::update(SceneId id, SceneContents contents)
{
    const auto it = scenes_.find(id);
    if (it == scenes_.end()) {
        return false;
    }
    auto next = std::make_shared<const Scene>(id, it->second->version() + 1, std::move(contents));
    if (!(next->contents() == it->second->contents())) {
        changed();
    }
    it->second = std::move(next);
    publish();
    return true;
}

bool SceneStore::remove(SceneId id)
{
    if (scenes_.erase(id) == 0) {
        return false;
    }
    copy_base_.erase(id);
    order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end());
    changed();
    publish();
    return true;
}

SceneId SceneStore::duplicate(SceneId of)
{
    const auto it = scenes_.find(of);
    if (it == scenes_.end()) {
        return no_scene;
    }
    const auto b = copy_base_.find(of);
    const std::string base = b != copy_base_.end() ? b->second : it->second->name();
    const auto taken = [this](const std::string& name) {
        return std::any_of(scenes_.begin(), scenes_.end(), [&](const auto& s) { return s.second->name() == name; });
    };
    std::string name;
    for (char letter = 'B'; letter <= 'Z' && name.empty(); ++letter) {
        if (!taken(base + letter)) {
            name = base + letter;
        }
    }
    for (int n = 26; name.empty(); ++n) {
        if (!taken(base + "+" + std::to_string(n))) {
            name = base + "+" + std::to_string(n);
        }
    }
    SceneContents contents = it->second->contents();
    contents.name = std::move(name);
    const SceneId id = create(std::move(contents), index_of(of) + 1);
    copy_base_[id] = base;
    return id;
}

bool SceneStore::move(SceneId id, std::size_t to)
{
    const std::size_t from = index_of(id);
    if (from == no_index) {
        return false;
    }
    to = std::min(to, order_.size() - 1);
    if (to == from) {
        return true;
    }
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(from));
    insert(id, to);
    changed();
    publish();
    return true;
}

bool SceneStore::restore(std::shared_ptr<const Scene> scene, std::size_t at)
{
    if (scene == nullptr || scene->id() == no_scene || scenes_.count(scene->id()) != 0) {
        return false;
    }
    const SceneId id = scene->id();
    next_id_ = std::max(next_id_, id + 1);
    scenes_.emplace(id, std::move(scene));
    insert(id, at);
    changed();
    publish();
    return true;
}

bool SceneStore::assign(const std::vector<std::pair<SceneId, SceneContents>>& scenes)
{
    std::map<SceneId, std::shared_ptr<const Scene>> next;
    std::vector<SceneId> order;
    order.reserve(scenes.size());
    bool any = false;
    for (const auto& [id, given] : scenes) {
        if (id == no_scene || next.count(id) != 0) {
            continue;
        }
        SceneContents contents = given;
        name_scene(contents, id);
        order.push_back(id);
        const auto have = scenes_.find(id);
        if (have != scenes_.end()) {
            auto scene = std::make_shared<const Scene>(id, have->second->version() + 1, std::move(contents));
            if (scene->contents() == have->second->contents()) {
                next.emplace(id, have->second); // the same: its version stays
                continue;
            }
            next.emplace(id, std::move(scene));
        } else {
            next.emplace(id, std::make_shared<const Scene>(id, 1, std::move(contents)));
        }
        copy_base_.erase(id);
        any = true;
    }
    for (const auto& [id, scene] : scenes_) {
        if (next.count(id) == 0) {
            copy_base_.erase(id);
            any = true;
        }
    }
    any = any || order != order_;
    if (!next.empty()) {
        next_id_ = std::max(next_id_, next.rbegin()->first + 1);
    }
    if (!any) {
        return false;
    }
    scenes_ = std::move(next);
    order_ = std::move(order);
    changed();
    publish();
    return true;
}

std::shared_ptr<const Scene> SceneStore::get(SceneId id) const
{
    const auto it = scenes_.find(id);
    return it == scenes_.end() ? nullptr : it->second;
}

std::size_t SceneStore::index_of(SceneId id) const noexcept
{
    const auto it = std::find(order_.begin(), order_.end(), id);
    return it == order_.end() ? no_index : static_cast<std::size_t>(it - order_.begin());
}

void SceneStore::publish()
{
    std::vector<std::shared_ptr<const Scene>> ordered;
    ordered.reserve(order_.size());
    for (const SceneId id : order_) {
        ordered.push_back(scenes_.at(id));
    }
    exchange_.publish(std::make_unique<const SceneSet>(std::move(ordered), ++generation_));
}

// --- history -----------------------------------------------------------------

void SceneHistory::push(std::shared_ptr<const Scene> before, std::shared_ptr<const Scene> after)
{
    if (before == nullptr || after == nullptr || before->id() != after->id()) {
        return;
    }
    Steps& s = scenes_[before->id()];
    s.redo.clear();
    s.undo.push_back({std::move(before), std::move(after)});
    while (s.undo.size() > depth_) {
        s.undo.pop_front();
    }
}

void SceneHistory::extend(std::shared_ptr<const Scene> before, std::shared_ptr<const Scene> after)
{
    if (before != nullptr && after != nullptr && before->id() == after->id()) {
        const auto it = scenes_.find(before->id());
        if (it != scenes_.end() && it->second.redo.empty() && !it->second.undo.empty() &&
            it->second.undo.back().after == before) {
            it->second.undo.back().after = std::move(after);
            return;
        }
    }
    push(std::move(before), std::move(after));
}

std::optional<SceneHistoryStep> SceneHistory::take_undo(SceneId scene)
{
    const auto it = scenes_.find(scene);
    if (it == scenes_.end() || it->second.undo.empty()) {
        return std::nullopt;
    }
    SceneHistoryStep step = std::move(it->second.undo.back());
    it->second.undo.pop_back();
    it->second.redo.push_back(step);
    return step;
}

std::optional<SceneHistoryStep> SceneHistory::take_redo(SceneId scene)
{
    const auto it = scenes_.find(scene);
    if (it == scenes_.end() || it->second.redo.empty()) {
        return std::nullopt;
    }
    SceneHistoryStep step = std::move(it->second.redo.back());
    it->second.redo.pop_back();
    it->second.undo.push_back(step);
    return step;
}

void SceneHistory::untake_undo(SceneId scene, SceneHistoryStep step)
{
    Steps& s = scenes_[scene];
    if (!s.redo.empty()) {
        s.redo.pop_back();
    }
    s.undo.push_back(std::move(step));
}

void SceneHistory::untake_redo(SceneId scene, SceneHistoryStep step)
{
    Steps& s = scenes_[scene];
    if (!s.undo.empty()) {
        s.undo.pop_back();
    }
    s.redo.push_back(std::move(step));
}

std::size_t SceneHistory::undo_count(SceneId scene) const noexcept
{
    const auto it = scenes_.find(scene);
    return it == scenes_.end() ? 0 : it->second.undo.size();
}

std::size_t SceneHistory::redo_count(SceneId scene) const noexcept
{
    const auto it = scenes_.find(scene);
    return it == scenes_.end() ? 0 : it->second.redo.size();
}

SceneHistory::Steps SceneHistory::extract(SceneId scene)
{
    const auto it = scenes_.find(scene);
    if (it == scenes_.end()) {
        return {};
    }
    Steps s = std::move(it->second);
    scenes_.erase(it);
    return s;
}

void SceneHistory::put_back(SceneId scene, Steps steps)
{
    if (!steps.undo.empty() || !steps.redo.empty()) {
        scenes_[scene] = std::move(steps);
    }
}

} // namespace pun::engine
