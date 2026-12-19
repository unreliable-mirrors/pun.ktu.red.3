// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clips_part.hpp>

#include <algorithm>
#include <utility>

namespace pun::engine {

namespace {

ClipId key_of(const ClipsPartClip& c) noexcept { return c.id; }
std::pair<SceneId, std::uint32_t> key_of(const ClipsPartSlot& s) noexcept { return {s.scene, s.track}; }

ClipsPartClip missing_like(const ClipsPartClip& c) { return ClipsPartClip{c.id, nullptr, {}}; }
ClipsPartSlot missing_like(const ClipsPartSlot& s) { return ClipsPartSlot{s.scene, s.track, no_clip}; }

template <class T>
void sort_by_key(std::vector<T>& v)
{
    std::sort(v.begin(), v.end(), [](const T& a, const T& b) { return key_of(a) < key_of(b); });
}

// Walks both lists (sorted by key) together: each key once, with its entry
// on each side (a missing one made empty).
template <class T, class F>
void each_key(const std::vector<T>& a, const std::vector<T>& b, F&& f)
{
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() || j < b.size()) {
        if (j >= b.size() || (i < a.size() && key_of(a[i]) < key_of(b[j]))) {
            f(a[i], missing_like(a[i]));
            ++i;
        } else if (i >= a.size() || key_of(b[j]) < key_of(a[i])) {
            f(missing_like(b[j]), b[j]);
            ++j;
        } else {
            f(a[i], b[j]);
            ++i;
            ++j;
        }
    }
}

template <class T>
void keep_changed(std::vector<T>& before, std::vector<T>& after)
{
    sort_by_key(before);
    sort_by_key(after);
    std::vector<T> b;
    std::vector<T> a;
    each_key(before, after, [&](const T& x, const T& y) {
        if (!(x == y)) {
            b.push_back(x);
            a.push_back(y);
        }
    });
    before = std::move(b);
    after = std::move(a);
}

// `into_*` and `*` aligned (keep_changed): the later's after wins; a key new
// to `into` brings its before.
template <class T>
void fold(std::vector<T>& into_before, std::vector<T>& into_after, const std::vector<T>& before,
          const std::vector<T>& after)
{
    for (std::size_t k = 0; k < after.size(); ++k) {
        const auto key = key_of(after[k]);
        const auto at = std::find_if(into_after.begin(), into_after.end(),
                                     [&key](const T& x) { return key_of(x) == key; });
        if (at != into_after.end()) {
            *at = after[k];
        } else {
            into_after.push_back(after[k]);
            into_before.push_back(k < before.size() ? before[k] : missing_like(after[k]));
        }
    }
    keep_changed(into_before, into_after);
}

} // namespace

void keep_changes(ClipsPart& before, ClipsPart& after)
{
    keep_changed(before.clips, after.clips);
    keep_changed(before.slots, after.slots);
}

void fold_changes(ClipsPart& into_before, ClipsPart& into_after, const ClipsPart& before, const ClipsPart& after)
{
    fold(into_before.clips, into_after.clips, before.clips, after.clips);
    fold(into_before.slots, into_after.slots, before.slots, after.slots);
    into_after.tracks = after.tracks;
}

} // namespace pun::engine
