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
