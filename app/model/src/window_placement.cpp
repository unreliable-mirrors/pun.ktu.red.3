// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/window_placement.hpp>

#include <algorithm>

namespace pun::ui::window {

Rect outer(const Rect& content, const Frame& frame) noexcept
{
    return {content.x - frame.left, content.y - frame.top, content.w + frame.left + frame.right,
            content.h + frame.top + frame.bottom};
}

Rect intersection(const Rect& a, const Rect& b) noexcept
{
    const int x = std::max(a.x, b.x);
    const int y = std::max(a.y, b.y);
    const int r = std::min(a.right(), b.right());
    const int btm = std::min(a.bottom(), b.bottom());
    if (r <= x || btm <= y) {
        return {};
    }
    return {x, y, r - x, btm - y};
}

bool fits(int width, int height, const Frame& frame, const Rect& work) noexcept
{
    return width + frame.left + frame.right <= work.w && height + frame.top + frame.bottom <= work.h;
}

Rect fit_centred(int width, int height, const Frame& frame, const Rect& work) noexcept
{
    const int room_w = work.w - frame.left - frame.right;
    const int room_h = work.h - frame.top - frame.bottom;
    const int w = std::min(width, std::max(min_width, room_w)); // never grown, shrunk to the floor at most
    const int h = std::min(height, std::max(min_height, room_h));
    const int outer_w = w + frame.left + frame.right;
    const int outer_h = h + frame.top + frame.bottom;
    // Centred, frame included; a window bigger than a tiny work area keeps
    // its title bar at the work area's top.
    const int ox = work.x + (work.w - outer_w) / 2;
    const int oy = work.y + std::max(0, (work.h - outer_h) / 2);
    return {ox + frame.left, oy + frame.top, w, h};
}

bool on_screen(const Rect& content, const Frame& frame, std::span<const Rect> work_areas) noexcept
{
    const Rect o = outer(content, frame);
    const Rect band{o.x, o.y, o.w, std::max(frame.top, grab_height)};
    const int need_w = std::min(grab_width, band.w);
    const int need_h = std::min(grab_height, band.h);
    return std::any_of(work_areas.begin(), work_areas.end(), [&](const Rect& work) {
        const Rect i = intersection(band, work);
        return !i.empty() && i.w >= need_w && i.h >= need_h;
    });
}

std::size_t monitor_for(const Rect& content, const Frame& frame, std::span<const Rect> work_areas,
                        std::size_t fallback) noexcept
{
    const Rect o = outer(content, frame);
    std::size_t best = fallback;
    long long best_area = 0;
    for (std::size_t i = 0; i < work_areas.size(); ++i) {
        const Rect overlap = intersection(o, work_areas[i]);
        const long long area = static_cast<long long>(overlap.w) * overlap.h;
        if (area > best_area) {
            best_area = area;
            best = i;
        }
    }
    return best;
}

Rect restore_bounds(const std::optional<Rect>& saved, int default_width, int default_height, const Frame& frame,
                    std::span<const Rect> work_areas, std::size_t primary) noexcept
{
    const bool usable = saved.has_value() && !saved->empty();
    if (work_areas.empty()) {
        return usable ? *saved : Rect{0, 0, default_width, default_height};
    }
    const std::size_t first = std::min(primary, work_areas.size() - 1);
    if (!usable) {
        return fit_centred(default_width, default_height, frame, work_areas[first]);
    }
    if (!on_screen(*saved, frame, work_areas)) {
        return fit_centred(saved->w, saved->h, frame, work_areas[first]);
    }
    const Rect& work = work_areas[monitor_for(*saved, frame, work_areas, first)];
    if (!fits(saved->w, saved->h, frame, work)) {
        return fit_centred(saved->w, saved->h, frame, work);
    }
    return *saved;
}

} // namespace pun::ui::window
