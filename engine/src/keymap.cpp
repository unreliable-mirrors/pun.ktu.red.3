// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/keymap.hpp>

#include <pun/engine/sound_shape.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace pun::engine {

namespace {

double finite_or(double v, double lo, double hi, double fallback) noexcept
{
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

} // namespace

void clamp_keymap_zone(KeymapZone& z) noexcept
{
    const KeymapZone d;
    z.key_lo = std::min<std::uint8_t>(z.key_lo, 127);
    z.key_hi = std::min<std::uint8_t>(z.key_hi, 127);
    if (z.key_hi < z.key_lo) {
        std::swap(z.key_lo, z.key_hi);
    }
    z.vel_lo = std::clamp<std::uint8_t>(z.vel_lo, 1, 127);
    z.vel_hi = std::clamp<std::uint8_t>(z.vel_hi, 1, 127);
    if (z.vel_hi < z.vel_lo) {
        std::swap(z.vel_lo, z.vel_hi);
    }
    z.root_key = std::min<std::uint8_t>(z.root_key, 127);
    z.fine_tune_cents = finite_or(z.fine_tune_cents, -KeymapZone::max_fine_cents, KeymapZone::max_fine_cents, 0.0);
    z.gain_db = finite_or(z.gain_db, KeymapZone::min_gain_db, KeymapZone::max_gain_db, d.gain_db);
    z.pan = finite_or(z.pan, -1.0, 1.0, d.pan);
    z.group = std::min(z.group, KeymapZone::max_group);
    const std::int64_t frames = z.sample != nullptr ? z.sample->frames() : 0;
    z.start = std::clamp<std::int64_t>(z.start, 0, std::max<std::int64_t>(frames - 1, 0));
    if (z.end >= 0) {
        z.end = std::clamp<std::int64_t>(z.end, z.start + 1, std::max<std::int64_t>(frames, z.start + 1));
        if (z.start == 0 && z.end == frames) {
            z.end = -1; // all of it
        }
    } else {
        z.end = -1;
    }
    ZoneLoop& l = z.loop;
    l.start = std::max<std::int64_t>(l.start, 0);
    l.end = std::max<std::int64_t>(l.end, -1);
    l.crossfade_ms = finite_or(l.crossfade_ms, 0.0, ZoneLoop::max_crossfade_ms, ZoneLoop::default_crossfade_ms);
}

KeymapGains keymap_gains(double gain_db, double pan) noexcept
{
    const double g = std::pow(10.0, finite_or(gain_db, KeymapZone::min_gain_db, KeymapZone::max_gain_db, 0.0) / 20.0);
    const double p = finite_or(pan, -1.0, 1.0, 0.0);
    return {static_cast<float>(g * std::min(1.0, 1.0 - p)), static_cast<float>(g * std::min(1.0, 1.0 + p))};
}

std::uint8_t keymap_velocity(float velocity) noexcept
{
    const float v = std::isfinite(velocity) ? std::clamp(velocity, 0.0f, 1.0f) : 0.0f;
    return static_cast<std::uint8_t>(std::clamp<long>(std::lround(v * 127.0f), 1, 127));
}

std::shared_ptr<const Keymap> Keymap::make(std::vector<KeymapZone> zones)
{
    std::erase_if(zones, [](const KeymapZone& z) { return z.sample == nullptr; });
    if (zones.size() > max_zones) {
        zones.resize(max_zones);
    }
    if (zones.empty()) {
        return nullptr;
    }
    std::shared_ptr<Keymap> km(new Keymap());
    km->zones_ = std::move(zones);
    km->play_.resize(km->zones_.size());
    std::map<std::uint32_t, std::uint16_t> groups; // group -> dense index, by first use
    for (std::size_t k = 0; k < km->zones_.size(); ++k) {
        KeymapZone& z = km->zones_[k];
        clamp_keymap_zone(z);
        Play& p = km->play_[k];
        const Sample& s = *z.sample;
        const std::int64_t end = z.end < 0 ? s.frames() : z.end;
        if (z.start == 0 && end == s.frames()) {
            p.sample = z.sample;
        } else {
            const auto from = static_cast<std::size_t>(z.start);
            const auto n = static_cast<std::size_t>(end - z.start);
            if (s.channel_count() == 2) {
                p.sample = Sample::make_stereo(s.sample_rate(), std::span<const float>(s.channel(0) + from, n),
                                               std::span<const float>(s.channel(1) + from, n));
            } else {
                p.sample = Sample::make_mono(s.sample_rate(), std::span<const float>(s.channel(0) + from, n));
            }
        }
        // The loop in the sample's frames, onto the trimmed frames (speed 1).
        ShapeReadout trim;
        trim.start = z.start;
        trim.end = end;
        trim.frames = end - z.start;
        p.loop = resolve_loop(z.loop, *p.sample, trim, true);
        p.gains = keymap_gains(z.gain_db, z.pan);
        if (z.group != 0) {
            const auto [it, added] = groups.try_emplace(z.group, static_cast<std::uint16_t>(groups.size() + 1));
            p.group = it->second;
        }
    }
    km->group_count_ = groups.size();

    // Every distinct zone list once (most cells share one).
    std::map<std::vector<std::uint16_t>, Cell> seen;
    const auto intern = [&](const std::vector<std::uint16_t>& list) {
        if (list.empty()) {
            return Cell{};
        }
        const auto it = seen.find(list);
        if (it != seen.end()) {
            return it->second;
        }
        const Cell c{static_cast<std::uint32_t>(km->lists_.size()), static_cast<std::uint32_t>(list.size())};
        km->lists_.insert(km->lists_.end(), list.begin(), list.end());
        seen.emplace(list, c);
        return c;
    };
    km->cells_.assign(128 * 128, Cell{});
    std::vector<std::uint16_t> list;
    for (int key = 0; key < 128; ++key) {
        list.clear();
        for (std::size_t k = 0; k < km->zones_.size(); ++k) {
            const KeymapZone& z = km->zones_[k];
            if (key >= z.key_lo && key <= z.key_hi) {
                list.push_back(static_cast<std::uint16_t>(k));
            }
        }
        km->keys_[static_cast<std::size_t>(key)] = intern(list);
        std::vector<std::uint16_t> previous;
        Cell previous_cell{};
        for (int vel = 1; vel < 128; ++vel) {
            list.clear();
            for (std::size_t k = 0; k < km->zones_.size(); ++k) {
                const KeymapZone& z = km->zones_[k];
                if (key >= z.key_lo && key <= z.key_hi && vel >= z.vel_lo && vel <= z.vel_hi) {
                    list.push_back(static_cast<std::uint16_t>(k));
                }
            }
            if (vel == 1 || list != previous) {
                previous_cell = intern(list);
                previous = list;
            }
            km->cells_[(static_cast<std::size_t>(key) << 7) | static_cast<std::size_t>(vel)] = previous_cell;
        }
        km->cells_[static_cast<std::size_t>(key) << 7] = km->cells_[(static_cast<std::size_t>(key) << 7) | 1u];
    }
    return km;
}

} // namespace pun::engine
