// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/mod_brackets.hpp>

#include <pun/engine/chop_effect.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace pun::ui {

namespace {

float quantise(float n) noexcept
{
    if (!(n == n)) {
        return 0.0f;
    }
    return std::round(std::clamp(n, 0.0f, 1.0f) / mod_brackets::quantum) * mod_brackets::quantum;
}

// A target's units into a control's normal (-inf / +inf at the ends).
float units_normal(const ValueSpec& spec, float units) noexcept
{
    if (std::isnan(units)) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    if (std::isinf(units)) {
        return units < 0.0f ? 0.0f : 1.0f;
    }
    return to_normal(spec, units);
}

float mapped(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec, ModNormalMap map,
             float t) noexcept
{
    t = std::clamp(t, 0.0f, 1.0f);
    if (map == ModNormalMap::same) {
        return t;
    }
    float u = engine::mod_display_value(address, kind, t);
    if (map == ModNormalMap::percent) {
        u *= 100.0f;
    }
    const float n = units_normal(spec, u);
    return n == n ? n : t;
}

} // namespace

std::string mod_bracket_name(std::size_t modulator)
{
    return "M" + std::to_string(modulator + 1);
}

ModBrackets make_mod_brackets(std::vector<ModBracket> brackets, std::optional<float> value)
{
    ModBrackets out;
    out.total = brackets.size();
    if (brackets.empty()) {
        return out;
    }
    // The distinct modulators, in bank order.
    std::vector<const std::string*> names;
    for (auto& b : brackets) {
        b.span.lo = quantise(b.span.lo);
        b.span.hi = quantise(b.span.hi);
        if (b.span.lo > b.span.hi) {
            std::swap(b.span.lo, b.span.hi);
        }
        out.max_mark = out.max_mark || b.span.clipped_hi;
        out.min_mark = out.min_mark || b.span.clipped_lo;
        if (std::none_of(names.begin(), names.end(), [&](const std::string* n) { return *n == b.tag; })) {
            names.push_back(&b.tag);
        }
    }
    if (names.size() == 1) {
        out.tag = *names[0];
        out.tag_short = out.tag;
    } else {
        const std::string more = "+" + std::to_string(names.size() - 1);
        out.tag_short = *names[0] + more;
        out.tag = names.size() == 2 ? *names[0] + " " + *names[1] : out.tag_short;
    }
    if (value) {
        out.value = quantise(*value);
    }
    if (brackets.size() > mod_brackets::max_shown) {
        brackets.resize(mod_brackets::max_shown);
    }
    out.shown = std::move(brackets);
    return out;
}

ModNormalMap mod_normal_map(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec) noexcept
{
    const auto* t = engine::mod_target_spec(address, kind);
    if (t == nullptr || !(spec.max > spec.min)) {
        return ModNormalMap::same;
    }
    if (kind != 0 && engine::is_master_level(address)) {
        return ModNormalMap::units; // an old set's range: part of the control's (ADR 0381)
    }
    // The target's ends in units (unclamped) on the control's ends; a dB
    // curve's -inf is the control's bottom.
    const float tolerance = 0.01f * (spec.max - spec.min);
    const float u0 = engine::mod_display_value(address, kind, 0.0f);
    const float u1 = engine::mod_display_value(address, kind, 1.0f);
    for (const auto map : {ModNormalMap::units, ModNormalMap::percent}) {
        const float scale = map == ModNormalMap::percent ? 100.0f : 1.0f;
        const bool lo = (std::isinf(u0) && u0 < 0.0f) || std::abs(u0 * scale - spec.min) <= tolerance;
        const bool hi = std::abs(u1 * scale - spec.max) <= tolerance;
        if (lo && hi) {
            return map;
        }
    }
    return ModNormalMap::same;
}

float mod_control_normal(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec, ModNormalMap map,
                         float target_normal) noexcept
{
    return mapped(address, kind, spec, map, target_normal);
}

float mod_target_normal(const engine::ModAddress& address, std::uint8_t kind, const ValueSpec& spec, ModNormalMap map,
                        float control_normal) noexcept
{
    if (map == ModNormalMap::same) {
        return std::clamp(control_normal, 0.0f, 1.0f);
    }
    // Monotone: bisection.
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 24; ++i) {
        const float mid = 0.5f * (lo + hi);
        if (mapped(address, kind, spec, map, mid) < control_normal) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5f * (lo + hi);
}

ModBrackets mod_brackets_of(const ViewModel::ModulatorsView& view, const engine::ModAddress& address,
                            const ValueSpec& spec)
{
    std::vector<ModBracket> brackets;
    std::optional<float> value;
    std::optional<ModNormalMap> map;
    // Issue #301: a synced length moves along its list, entry by entry.
    float entries = 0.0f; // the last one's index; 0: not a length
    std::optional<int> length;
    // Issue #423 (ADR 0434): SPEECH's WORDS (thirds) and DIRECTION (halves)
    // land on the part the position is in, shown on the choice tile by its
    // index (WORDS 0..2; DIRECTION's tile has FWD, REV, P-P: 0..1 of 0..2).
    int (*part)(float) = nullptr;
    const bool speech_target = address.domain == engine::ModDomain::sound &&
                               (address.param == static_cast<std::uint8_t>(engine::SoundParam::speech_words) ||
                                address.param == static_cast<std::uint8_t>(engine::SoundParam::speech_direction));
    if (speech_target) {
        part = address.param == static_cast<std::uint8_t>(engine::SoundParam::speech_words)
                   ? +[](float u) { return engine::speech_words_of_unit(u); }
                   : +[](float u) { return engine::speech_reverse_of_unit(u) ? 1 : 0; };
    }
    const auto snapped = [&entries, part](float t) {
        if (part != nullptr) {
            return static_cast<float>(part(t)) / entries;
        }
        return entries > 0.0f ? std::round(t * entries) / entries : t;
    };
    for (const auto& r : view.readouts) {
        if (!r.active || !(r.resolved == address) || r.modulator >= engine::modulator_count) {
            continue;
        }
        if (!map) {
            map = mod_normal_map(address, r.kind, spec);
            float t = r.value;
            if (address.domain == engine::ModDomain::modulator && address.slot < engine::modulator_count &&
                address.param == engine::modulator_length_setting(static_cast<engine::ModType>(r.kind))) {
                entries = engine::mod_display_value(address, r.kind, 1.0f);
                const int playing = view.length[address.slot];
                length = playing >= 0 ? playing : static_cast<int>(std::lround(t * entries));
                t = static_cast<float>(*length) / entries;
            } else if (address.domain == engine::ModDomain::track_fx &&
                       static_cast<engine::EffectType>(r.kind) == engine::EffectType::chop &&
                       (address.param == engine::ChopEffect::rate || address.param == engine::ChopEffect::pattern)) {
                // Issue #338: CHOP's RATE and PATTERN are choices, rounded as the engine rounds them.
                entries = engine::mod_display_value(address, r.kind, 1.0f);
                length = static_cast<int>(std::lround(t * entries));
                t = static_cast<float>(*length) / entries;
            } else if (part != nullptr) {
                entries = std::max(1.0f, spec.max - spec.min); // the tile's last choice
                length = part(t);
                t = static_cast<float>(*length) / entries;
            }
            value = mod_control_normal(address, r.kind, spec, *map, t);
        }
        ModBracket b;
        b.span.lo = mod_control_normal(address, r.kind, spec, *map, snapped(r.lo));
        b.span.hi = mod_control_normal(address, r.kind, spec, *map, snapped(r.hi));
        b.span.clipped_lo = r.lo_clipped;
        b.span.clipped_hi = r.hi_clipped;
        b.on = view.sounding[r.modulator];
        b.tag = mod_bracket_name(r.modulator);
        brackets.push_back(std::move(b));
    }
    auto out = make_mod_brackets(std::move(brackets), value);
    out.length = length;
    return out;
}

ModBracketGeometry layout_mod_brackets(const ModRectF& r, ModBracketAxis axis, const ModBrackets& b, float tag_w,
                                       float tag_short_w) noexcept
{
    namespace mb = mod_brackets;
    ModBracketGeometry g;
    if (b.empty() || r.empty()) {
        return g;
    }
    const bool vertical = axis == ModBracketAxis::vertical;
    const float right = r.x + r.w;
    const float bottom = r.y + r.h;
    const auto at = [&](float n) { return vertical ? bottom - n * r.h : r.x + n * r.w; };
    g.count = std::min(b.shown.size(), mb::max_shown);
    for (std::size_t i = 0; i < g.count; ++i) {
        const auto& s = b.shown[i].span;
        auto& out = g.brackets[i];
        const float a = at(s.lo);
        const float z = at(s.hi);
        const float lane = static_cast<float>(i) * mb::lane;
        out.dashed = !b.shown[i].on;
        out.lo_stub = s.clipped_lo;
        out.hi_stub = s.clipped_hi;
        if (vertical) {
            // Along the right edge, stacked leftward in bank order.
            const float x = right - mb::edge_vertical - lane;
            out.line = {{x, z}, {x, a}};
            out.hi_end = s.clipped_hi ? ModLineF{{x - mb::stub, r.y + 1.0f}, {x, r.y + 1.0f}}
                                      : ModLineF{{x - mb::tick, z}, {x, z}};
            out.lo_end = s.clipped_lo ? ModLineF{{x - mb::stub, bottom - 1.0f}, {x, bottom - 1.0f}}
                                      : ModLineF{{x - mb::tick, a}, {x, a}};
        } else {
            // Along the bottom edge, stacked upward in bank order.
            const float y = bottom - mb::edge_horizontal - lane;
            out.line = {{a, y}, {z, y}};
            out.lo_end = s.clipped_lo ? ModLineF{{r.x + 1.0f, y - mb::stub}, {r.x + 1.0f, y}}
                                      : ModLineF{{a, y - mb::tick}, {a, y}};
            out.hi_end = s.clipped_hi ? ModLineF{{right - 1.0f, y - mb::stub}, {right - 1.0f, y}}
                                      : ModLineF{{z, y - mb::tick}, {z, y}};
        }
    }
    if (b.value) {
        const float m = at(std::clamp(*b.value, 0.0f, 1.0f));
        // A length (issue #301) stands still: a mark by the brackets, not a
        // line struck through its text.
        const float left = b.length ? right - mb::edge_vertical - static_cast<float>(g.count) * mb::lane - mb::tick
                                    : r.x + 1.0f;
        g.value = vertical ? ModLineF{{left, m}, {right - 1.0f, m}} : ModLineF{{m, r.y + 1.0f}, {m, bottom - 1.0f}};
    }
    // The tag at the start of the range: a tile's bottom-left, a bar's
    // top-left; the short form when the long one doesn't fit.
    if (!b.tag.empty()) {
        const float room = r.w - 2.0f - (vertical ? static_cast<float>(g.count) * mb::lane + mb::edge_vertical : 0.0f);
        g.tag_short = tag_w + 6.0f > room && b.tag != b.tag_short;
        const float w = std::min(r.w - 2.0f, (g.tag_short ? tag_short_w : tag_w) + 6.0f);
        g.tag = vertical ? ModRectF{r.x + 1.0f, bottom - 15.0f, w, 14.0f}
                         : ModRectF{r.x + 1.0f, r.y + 1.0f, w, std::min(12.0f, r.h - 2.0f)};
    }
    // MAX by the top end (a tile: under its value line), MIN by the bottom
    // (a tile: over the tag; a bar: right of the tag).
    g.mark_words = r.w >= 44.0f;
    // A short tile (44 px: STEP's Length, issue #301) has one line between
    // its value and the tag: MIN there too, and with MAX the triangles alone.
    const bool one_line = vertical && r.h < 60.0f;
    if (one_line && b.max_mark && b.min_mark) {
        g.mark_words = false;
        g.max_at = ModPointF{r.x + 4.0f, r.y + 21.0f};
        g.min_at = ModPointF{r.x + 18.0f, r.y + 21.0f};
        return g;
    }
    if (b.max_mark) {
        g.max_at = vertical ? ModPointF{r.x + 4.0f, r.y + 22.0f} : ModPointF{right - 44.0f, r.y + 2.0f};
    }
    if (b.min_mark) {
        g.min_at = one_line   ? ModPointF{r.x + 4.0f, r.y + 21.0f}
                   : vertical ? ModPointF{r.x + 4.0f, bottom - 27.0f} : ModPointF{g.tag.x + g.tag.w + 4.0f, r.y + 2.0f};
    }
    return g;
}

} // namespace pun::ui
