#include <pun/engine/clip_store.hpp>

#include <algorithm>
#include <cstdio>

namespace pun::engine {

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
    if (contents.name.empty()) {
        char name[16];
        std::snprintf(name, sizeof name, "CLIP_%03u", static_cast<unsigned>(id));
        contents.name = name;
    }
    clips_.emplace(id, std::make_shared<const Clip>(id, 1, std::move(contents)));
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
    it->second = std::make_shared<const Clip>(id, it->second->version() + 1, std::move(contents));
    publish();
    return true;
}

bool ClipStore::remove(ClipId id)
{
    if (clips_.erase(id) == 0) {
        return false;
    }
    meta_.erase(id);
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
    const std::string base = m != meta_.end() && !m->second.copy_base.empty() ? m->second.copy_base : it->second->name();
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
        std::string name;
        for (char letter = 'B'; letter <= 'Z'; ++letter) {
            if (!taken(base + letter)) {
                name = base + letter;
                break;
            }
        }
        for (int n = 26; name.empty(); ++n) {
            if (!taken(base + "+" + std::to_string(n))) {
                name = base + "+" + std::to_string(n);
            }
        }
        contents.name = std::move(name);
    }
    const ClipId id = create(std::move(contents));
    if (!renamed) {
        meta_[id].copy_base = base;
    }
    return id;
}

bool ClipStore::set_linked(ClipId id, bool linked)
{
    if (clips_.find(id) == clips_.end()) {
        return false;
    }
    meta_[id].linked = linked;
    return true;
}

bool ClipStore::linked(ClipId id) const
{
    const auto it = meta_.find(id);
    return it != meta_.end() && it->second.linked;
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
