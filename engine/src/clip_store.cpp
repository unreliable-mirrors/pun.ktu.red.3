// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clip_store.hpp>

#include <algorithm>
#include <cstdio>

namespace pun::engine {

namespace {

void name_clip(ClipContents& contents, ClipId id)
{
    if (contents.name.empty()) {
        char name[16];
        std::snprintf(name, sizeof name, "CLIP_%03u", static_cast<unsigned>(id));
        contents.name = name;
    }
}

} // namespace

std::string copy_name_base(const std::string& name)
{
    std::size_t end = name.size();
    while (end > 0 && name[end - 1] >= '0' && name[end - 1] <= '9') {
        --end;
    }
    // " <number>" at the end, with something before it: strip it.
    if (end < name.size() && end >= 2 && name[end - 1] == ' ') {
        std::string base = name.substr(0, end - 1);
        while (!base.empty() && base.back() == ' ') {
            base.pop_back();
        }
        if (!base.empty()) {
            return base;
        }
    }
    return name;
}

std::string copy_name(const std::string& base, std::size_t number)
{
    const std::string suffix = " " + std::to_string(number);
    std::string name = base;
    if (name.size() + suffix.size() > clip_copy_name_max) {
        std::size_t cut = clip_copy_name_max > suffix.size() ? clip_copy_name_max - suffix.size() : 0;
        // Never inside a UTF-8 character.
        while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0u) == 0x80u) {
            --cut;
        }
        name.resize(cut);
        while (!name.empty() && name.back() == ' ') {
            name.pop_back();
        }
    }
    return name + suffix;
}

const Clip* ClipSet::find(ClipId id) const noexcept
{
    const auto it = std::partition_point(clips_.begin(), clips_.end(),
                                         [id](const std::shared_ptr<const Clip>& c) { return c->id() < id; });
    return it != clips_.end() && (*it)->id() == id ? it->get() : nullptr;
}

ClipStore::ClipStore(std::size_t retire_capacity) : exchange_(retire_capacity) {}

ClipId ClipStore::create(ClipContents contents)
{
    const ClipId id = next_id_++;
    name_clip(contents, id);
    clips_.emplace(id, std::make_shared<const Clip>(id, 1, std::move(contents)));
    changed();
    publish();
    return id;
}

bool ClipStore::update(ClipId id, ClipContents contents)
{
    const auto it = clips_.find(id);
    if (it == clips_.end()) {
        return false;
    }
    // The old version stays alive in the snapshots that hold it; the last of
    // them is freed by collect().
    auto next = std::make_shared<const Clip>(id, it->second->version() + 1, std::move(contents));
    if (!(next->contents() == it->second->contents())) {
        changed();
    }
    it->second = std::move(next);
    publish();
    return true;
}

bool ClipStore::remove(ClipId id)
{
    if (clips_.erase(id) == 0) {
        return false;
    }
    meta_.erase(id);
    changed();
    publish();
    return true;
}
ClipId ClipStore::duplicate(ClipId of, ClipContents contents)
{
    const auto it = clips_.find(of);
    if (it == clips_.end()) {
        return no_clip;
    }
    const auto m = meta_.find(of);
    const std::string base = m != meta_.end() && !m->second.copy_base.empty() ? m->second.copy_base
                                                                              : copy_name_base(it->second->name());
    const bool renamed = contents.name != it->second->name();
    if (!renamed) {
        const auto taken = [this](const std::string& name) {
            for (const auto& [id, clip] : clips_) {
                if (clip->name() == name) {
                    return true;
                }
            }
            return false;
        };
        // One more number than there are clips always finds a free one.
        std::string name;
        for (std::size_t n = 2;; ++n) {
            name = copy_name(base, n);
            if (!taken(name) || n > clips_.size() + 1) {
                break;
            }
        }
        contents.name = std::move(name);
    }
    const ClipId id = create(std::move(contents));
    if (!renamed) {
        meta_[id].copy_base = base;
    }
    meta_[id].origin = of; // issue #459: an undo points a use back to it
    return id;
}

ClipMeta ClipStore::meta(ClipId id) const
{
    const auto it = meta_.find(id);
    return it != meta_.end() ? it->second : ClipMeta{};
}

bool ClipStore::set_meta(ClipId id, const ClipMeta& meta)
{
    if (clips_.find(id) == clips_.end()) {
        return false;
    }
    if (linked(id) != meta.linked) {
        changed();
    }
    if (meta == ClipMeta{}) {
        meta_.erase(id);
    } else {
        meta_[id] = meta;
    }
    return true;
}

bool ClipStore::set_print(ClipId id, std::uint32_t track, std::uint32_t slots)
{
    if (clips_.find(id) == clips_.end()) {
        return false;
    }
    ClipMeta& m = meta_[id];
    m.print_track = track;
    m.print_slots = slots;
    return true;
}

bool ClipStore::restore(std::shared_ptr<const Clip> clip, const ClipMeta& meta)
{
    if (clip == nullptr || clip->id() == no_clip || clips_.count(clip->id()) != 0) {
        return false;
    }
    const ClipId id = clip->id();
    clips_.emplace(id, std::move(clip));
    if (meta == ClipMeta{}) {
        meta_.erase(id);
    } else {
        meta_[id] = meta;
    }
    next_id_ = std::max(next_id_, id + 1); // ids are never reused
    changed();
    publish();
    return true;
}

bool ClipStore::set_linked(ClipId id, bool linked)
{
    if (clips_.find(id) == clips_.end()) {
        return false;
    }
    if (this->linked(id) != linked) {
        changed();
    }
    meta_[id].linked = linked;
    return true;
}

bool ClipStore::linked(ClipId id) const
{
    const auto it = meta_.find(id);
    return it != meta_.end() && it->second.linked;
}

std::vector<ClipId> ClipStore::ids() const
{
    std::vector<ClipId> out;
    out.reserve(clips_.size());
    for (const auto& [id, clip] : clips_) {
        out.push_back(id);
    }
    return out;
}

bool ClipStore::assign(const std::vector<std::pair<ClipId, ClipContents>>& clips)
{
    std::map<ClipId, std::shared_ptr<const Clip>> next;
    bool any = false;
    for (const auto& [id, given] : clips) {
        if (id == no_clip || next.count(id) != 0) {
            continue;
        }
        ClipContents contents = given;
        name_clip(contents, id);
        const auto have = clips_.find(id);
        if (have != clips_.end()) {
            auto clip = std::make_shared<const Clip>(id, have->second->version() + 1, std::move(contents));
            if (clip->contents() == have->second->contents()) {
                next.emplace(id, have->second); // the same: its version stays
                continue;
            }
            next.emplace(id, std::move(clip));
        } else {
            next.emplace(id, std::make_shared<const Clip>(id, 1, std::move(contents)));
        }
        meta_.erase(id); // a new clip under this id: not a copy of anything
        any = true;
    }
    for (const auto& [id, clip] : clips_) {
        if (next.count(id) == 0) {
            meta_.erase(id);
            any = true;
        }
    }
    if (!next.empty()) {
        next_id_ = std::max(next_id_, next.rbegin()->first + 1);
    }
    if (!any) {
        return false;
    }
    clips_ = std::move(next);
    changed();
    publish();
    return true;
}

std::shared_ptr<const Clip> ClipStore::get(ClipId id) const
{
    const auto it = clips_.find(id);
    return it == clips_.end() ? nullptr : it->second;
}

void ClipStore::publish()
{
    std::vector<std::shared_ptr<const Clip>> clips;
    clips.reserve(clips_.size());
    for (const auto& [id, clip] : clips_) { // std::map: already sorted by id
        clips.push_back(clip);
    }
    exchange_.publish(std::make_unique<const ClipSet>(std::move(clips)));
}

} // namespace pun::engine
