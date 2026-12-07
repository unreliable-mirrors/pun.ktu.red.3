// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/fx_clipboard.hpp>

#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/track_fx.hpp>

namespace pun::ui {

namespace {

constexpr const char* dot = " \xc2\xb7 ";

std::string modulations(std::size_t n)
{
    return std::to_string(n) + (n == 1 ? " MODULATION" : " MODULATIONS");
}

} // namespace

std::vector<engine::ModAssignment> slot_assignments(std::span<const engine::ModAssignment> bank,
                                                    engine::ModDomain domain, std::size_t track, std::size_t slot)
{
    std::vector<engine::ModAssignment> r;
    for (const auto& a : bank) {
        if (!a.follow_selected && a.target.domain == domain && a.target.track == track && a.target.slot == slot) {
            r.push_back(a);
        }
    }
    return r;
}

std::vector<engine::ModAssignment> aim_assignments(std::span<const engine::ModAssignment> mods, std::size_t track,
                                                   std::size_t slot)
{
    std::vector<engine::ModAssignment> r(mods.begin(), mods.end());
    for (auto& a : r) {
        a.target.track = static_cast<std::uint8_t>(track);
        a.target.slot = static_cast<std::uint8_t>(slot);
        a.follow_selected = false;
    }
    return r;
}

void remove_assignments(ViewModel& model, std::span<const engine::ModAssignment> mods)
{
    for (const auto& a : mods) {
        (void)model.remove_modulation(a.modulator, a.target, a.follow_selected);
    }
}

MadeAssignments make_assignments(ViewModel& model, std::span<const engine::ModAssignment> mods)
{
    MadeAssignments r;
    for (const auto& a : mods) {
        const bool full = model.modulators().assignments >= engine::mod_assignment_capacity;
        if (!full && model.assign_modulation(a)) {
            r.made.push_back(a);
        } else if (full) {
            ++r.full;
        } else {
            ++r.refused;
        }
    }
    return r;
}

std::string fx_copied_note(const std::string& name)
{
    return name + " COPIED";
}

std::string fx_paste_label(const std::string& name)
{
    return name.empty() ? std::string("PASTE") : "PASTE " + name;
}

std::string fx_pasted_note(const std::string& name, const std::string& replaced, std::size_t slot,
                           std::size_t not_made_full, std::size_t not_made_refused)
{
    std::string s = name + " PASTED " + (replaced.empty() ? "TO SLOT " + std::to_string(slot + 1) : "OVER " + replaced);
    if (not_made_full > 0) {
        s += dot + modulations(not_made_full) + " NOT COPIED: NO FREE SLOTS";
    }
    if (not_made_refused > 0) {
        s += dot + modulations(not_made_refused) + " NOT COPIED";
    }
    return s;
}

std::string fx_unpasted_note(const std::string& restored, std::size_t slot, std::size_t not_made)
{
    std::string s = std::string("UNDONE") + dot +
                    (restored.empty() ? "SLOT " + std::to_string(slot + 1) + " EMPTY AGAIN"
                                      : restored + " BACK IN SLOT " + std::to_string(slot + 1));
    if (not_made > 0) {
        s += dot + modulations(not_made) + " NOT RESTORED";
    }
    return s;
}

// ---------------------------------------------------------------------------
// TRACK FX

engine::FxSlotStatus TrackFxClipOps::read(const ViewModel& model, std::size_t track, std::size_t slot)
{
    if (track >= max_tracks || slot >= slots) {
        return {};
    }
    return model.track_fx_of(track).chain.slots[slot];
}

bool TrackFxClipOps::write(ViewModel& model, std::size_t track, std::size_t slot, const Settings& s)
{
    if (empty(s) || !model.set_track_fx(track, slot, s.type)) {
        return false;
    }
    const auto fresh = read(model, track, slot); // the new effect's defaults
    if (fresh.on != s.on) {
        (void)model.set_track_fx_on(track, slot, s.on);
    }
    if (fresh.mix != s.mix) {
        (void)model.set_track_fx_mix(track, slot, s.mix);
    }
    for (std::size_t i = 0; i < engine::effect_param_count; ++i) {
        if (fresh.params.values[i] != s.params.values[i]) {
            (void)model.set_track_fx_param(track, slot, i, s.params.values[i]);
        }
    }
    if (fresh.rate_source != s.rate_source) { // issue #302
        (void)model.set_track_fx_rate_source(track, slot, s.rate_source);
    }
    return true;
}

bool TrackFxClipOps::clear(ViewModel& model, std::size_t track, std::size_t slot)
{
    return model.remove_track_fx(track, slot);
}

std::string TrackFxClipOps::name(const Settings& s)
{
    return track_fx_name(s.type);
}

// ---------------------------------------------------------------------------
// MIDI FX (issue #234)

engine::MidiFxSlotStatus MidiFxClipOps::read(const ViewModel& model, std::size_t track, std::size_t slot)
{
    if (track >= max_tracks || slot >= slots) {
        return {};
    }
    return model.track_midi_fx(track).slots[slot];
}

bool MidiFxClipOps::write(ViewModel& model, std::size_t track, std::size_t slot, const Settings& s)
{
    if (empty(s) || track >= max_tracks || slot >= slots) {
        return false;
    }
    const auto chain = model.track_midi_fx(track);
    if (empty(chain.slots[slot])) {
        // Packed (ADR 0113): an empty slot fills only as the next one.
        if (midi_fx_count(chain) != slot) {
            return false;
        }
        const auto at = model.add_midi_fx(track, s.type);
        if (!at) {
            return false;
        }
        if (*at != slot) { // the chain had holes after it: not where asked
            (void)model.remove_midi_fx(track, *at);
            return false;
        }
    } else if (!model.replace_midi_fx(track, slot, s.type)) {
        return false;
    }
    const auto fresh = read(model, track, slot); // the new effect's defaults
    if (fresh.on != s.on) {
        (void)model.set_midi_fx_on(track, slot, s.on);
    }
    for (std::size_t i = 0; i < engine::midi_fx_param_count; ++i) {
        if (fresh.params.values[i] != s.params.values[i]) {
            (void)model.set_midi_fx_param(track, slot, i, s.params.values[i]);
        }
    }
    return true;
}

bool MidiFxClipOps::clear(ViewModel& model, std::size_t track, std::size_t slot)
{
    return model.remove_midi_fx(track, slot);
}

std::string MidiFxClipOps::name(const Settings& s)
{
    return midi_fx_name(s.type);
}

} // namespace pun::ui
