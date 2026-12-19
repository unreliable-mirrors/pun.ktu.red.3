// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// COPY / PASTE one effect (issue #231; ADR 0268, 0270, 0271), the plain part,
// for any kind of effect slot: TRACK FX (TrackFxClipOps) and MIDI FX
// (MidiFxClipOps, issue #234, ADR 0273), each with its own clipboard.
//
// - COPY takes a slot's settings (type, parameters, ON, Mix where the kind
//   has one) and every modulation assignment pinned to the slot (target
//   domain, track and slot; modulator, parameter, FROM / TO). SEL
//   assignments follow the selected track, not the effect: they stay.
// - PASTE writes the settings into a slot (a new effect: click-free, as any
//   replace, 0078), first removing the assignments pinned to that slot (the
//   replaced effect's), then makes the clip's assignments aimed at the slot
//   while the bank has room. FxPaste keeps what UNDO needs.
// - UNDO removes the assignments the paste made, puts the replaced effect
//   back with its settings (or empties the slot) and makes its assignments
//   again.
//
// An Ops type gives a kind's slot edits:
//   using Settings = ...;                               // engine::FxSlotStatus
//   static constexpr engine::ModDomain domain = ...;    // its modulation domain
//   static constexpr std::size_t slots = ...;           // its slots per track
//   static Settings read(const ViewModel&, std::size_t track, std::size_t slot);
//   static bool empty(const Settings&);
//   static bool same_effect(const Settings&, const Settings&); // the type (UNDO's check)
//   static bool write(ViewModel&, std::size_t track, std::size_t slot, const Settings&);
//   static bool clear(ViewModel&, std::size_t track, std::size_t slot);
//   static std::string name(const Settings&);           // "DELAY"
//
// Message thread only.

#include <pun/engine/fx_chain.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/ui/view_model.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// The modulation half (any domain)

// The assignments pinned to `slot` of `track` in `domain` (not SEL), in bank
// order.
[[nodiscard]] std::vector<engine::ModAssignment> slot_assignments(std::span<const engine::ModAssignment> bank,
                                                                  engine::ModDomain domain, std::size_t track,
                                                                  std::size_t slot);
// Copies aimed at `track` / `slot` (the same modulator, domain, parameter,
// FROM / TO; pinned).
[[nodiscard]] std::vector<engine::ModAssignment> aim_assignments(std::span<const engine::ModAssignment> mods,
                                                                 std::size_t track, std::size_t slot);
// Removes each assignment from the bank (those already gone are skipped).
void remove_assignments(ViewModel& model, std::span<const engine::ModAssignment> mods);
// Makes each assignment while the bank takes it; those made, in order.
// `full`: how many were refused because the bank had no free slot;
// `refused`: refused for another reason (a modulator or target the bank
// won't take).
struct MadeAssignments {
    std::vector<engine::ModAssignment> made;
    std::size_t full = 0;
    std::size_t refused = 0;
};
[[nodiscard]] MadeAssignments make_assignments(ViewModel& model, std::span<const engine::ModAssignment> mods);

// ---------------------------------------------------------------------------
// The clip, PASTE and UNDO

// One effect on a clipboard: its settings and the assignments that were
// pinned to its slot (aimed where it was copied from).
template <class Settings>
struct FxClip {
    Settings settings{};
    std::vector<engine::ModAssignment> mods;
};

// What PASTE did: the slot, what was written, what was there before (none:
// the slot was empty) and the assignments made for the pasted effect; and
// the clip's assignments that couldn't be made.
template <class Settings>
struct FxPaste {
    std::size_t track = 0;
    std::size_t slot = 0;
    Settings pasted{};
    std::optional<FxClip<Settings>> replaced;
    std::vector<engine::ModAssignment> made;
    std::size_t not_made_full = 0;    // no free assignment slots
    std::size_t not_made_refused = 0; // the bank refused them
};

// What UNDO did: the slot back as it was (`restored`: the replaced effect's
// settings, none: emptied) and its assignments that couldn't be made again.
template <class Settings>
struct FxUnpaste {
    std::size_t slot = 0;
    std::optional<Settings> restored;
    std::size_t not_made = 0;
};

// COPY: the slot's settings and its pinned assignments; none for an empty
// slot (or out of range).
template <class Ops>
[[nodiscard]] std::optional<FxClip<typename Ops::Settings>> fx_copy(const ViewModel& model, std::size_t track,
                                                                    std::size_t slot)
{
    if (track >= max_tracks || slot >= Ops::slots) {
        return std::nullopt;
    }
    auto s = Ops::read(model, track, slot);
    if (Ops::empty(s)) {
        return std::nullopt;
    }
    return FxClip<typename Ops::Settings>{s, slot_assignments(model.modulators().list, Ops::domain, track, slot)};
}

// PASTE `clip` into `slot` of `track`: the slot's pinned assignments go, the
// clip's settings are written, its assignments are made aimed at the slot
// while the bank has room. None when nothing could be written (the engine
// refused; the slot's assignments are made again).
template <class Ops>
[[nodiscard]] std::optional<FxPaste<typename Ops::Settings>> fx_paste(ViewModel& model, std::size_t track,
                                                                      std::size_t slot,
                                                                      const FxClip<typename Ops::Settings>& clip)
{
    if (track >= max_tracks || slot >= Ops::slots || Ops::empty(clip.settings)) {
        return std::nullopt;
    }
    // Issue #452 (ADR 0477): one step of the set's UNDO, the channel and the
    // assignments together ("PASTE DELAY T05 FX2").
    SetHistory::Transaction step(model.history(),
                                 "PASTE " + Ops::name(clip.settings) + " T" + (track < 9 ? "0" : "") +
                                     std::to_string(track + 1) + " " + Ops::slot_word + std::to_string(slot + 1),
                                 UndoScope::of_channel_fx(track));
    FxPaste<typename Ops::Settings> p;
    p.track = track;
    p.slot = slot;
    p.pasted = clip.settings;
    if (auto before = Ops::read(model, track, slot); !Ops::empty(before)) {
        p.replaced = FxClip<typename Ops::Settings>{
            before, slot_assignments(model.modulators().list, Ops::domain, track, slot)};
    }
    // The replaced effect's assignments go with it (ADR 0270), before the
    // new effect is in the slot (an address outlives its type, 0143).
    if (p.replaced) {
        remove_assignments(model, p.replaced->mods);
    }
    if (!Ops::write(model, track, slot, clip.settings)) {
        if (p.replaced) {
            (void)make_assignments(model, p.replaced->mods); // as it was
        }
        return std::nullopt;
    }
    auto made = make_assignments(model, aim_assignments(clip.mods, track, slot));
    p.made = std::move(made.made);
    p.not_made_full = made.full;
    p.not_made_refused = made.refused;
    return p;
}

// Whether UNDO can still take `paste` back: the pasted effect is still in
// its slot (the same type).
template <class Ops>
[[nodiscard]] bool fx_paste_undoable(const ViewModel& model, const FxPaste<typename Ops::Settings>& paste)
{
    if (paste.track >= max_tracks || paste.slot >= Ops::slots) {
        return false;
    }
    const auto now = Ops::read(model, paste.track, paste.slot);
    return !Ops::empty(now) && Ops::same_effect(now, paste.pasted);
}

// UNDO a paste: its assignments go, the replaced effect comes back with its
// settings and assignments (or the slot empties). None when it can't
// (fx_paste_undoable).
template <class Ops>
[[nodiscard]] std::optional<FxUnpaste<typename Ops::Settings>> fx_undo_paste(ViewModel& model,
                                                                             const FxPaste<typename Ops::Settings>& paste)
{
    if (!fx_paste_undoable<Ops>(model, paste)) {
        return std::nullopt;
    }
    remove_assignments(model, paste.made);
    FxUnpaste<typename Ops::Settings> u;
    u.slot = paste.slot;
    if (paste.replaced) {
        (void)Ops::write(model, paste.track, paste.slot, paste.replaced->settings);
        u.restored = paste.replaced->settings;
        const auto made = make_assignments(model, paste.replaced->mods);
        u.not_made = made.full + made.refused;
    } else {
        (void)Ops::clear(model, paste.track, paste.slot);
    }
    return u;
}

// ---------------------------------------------------------------------------
// Notes (names given by the kind)

// "DELAY COPIED".
[[nodiscard]] std::string fx_copied_note(const std::string& name);
// "PASTE DELAY"; "PASTE" with nothing copied (empty name).
[[nodiscard]] std::string fx_paste_label(const std::string& name);
// "DELAY PASTED OVER REVERB", into an empty slot "DELAY PASTED TO SLOT 3";
// then "· 2 MODULATIONS NOT COPIED: NO FREE SLOTS" (and "· 1 MODULATION
// NOT COPIED" for those the bank refused otherwise).
[[nodiscard]] std::string fx_pasted_note(const std::string& name, const std::string& replaced, std::size_t slot,
                                         std::size_t not_made_full, std::size_t not_made_refused);
// After UNDO: "UNDONE · REVERB BACK IN SLOT 3", or "UNDONE · SLOT 3 EMPTY
// AGAIN"; "· 1 MODULATION NOT RESTORED" when the bank had no room.
[[nodiscard]] std::string fx_unpasted_note(const std::string& restored, std::size_t slot, std::size_t not_made);

// ---------------------------------------------------------------------------
// TRACK FX (issue #231)

struct TrackFxClipOps {
    using Settings = engine::FxSlotStatus;
    static constexpr engine::ModDomain domain = engine::ModDomain::track_fx;
    static constexpr std::size_t slots = engine::fx_slot_count;
    static constexpr const char* slot_word = "FX"; // issue #452: the undo label
    [[nodiscard]] static Settings read(const ViewModel& model, std::size_t track, std::size_t slot);
    [[nodiscard]] static bool empty(const Settings& s) noexcept { return s.type == engine::EffectType::none; }
    [[nodiscard]] static bool same_effect(const Settings& a, const Settings& b) noexcept { return a.type == b.type; }
    // A new effect of the type (replacing what was there, click-free), then
    // ON, Mix and the 8 parameters (as Engine::restore_set does a slot).
    static bool write(ViewModel& model, std::size_t track, std::size_t slot, const Settings& s);
    static bool clear(ViewModel& model, std::size_t track, std::size_t slot);
    [[nodiscard]] static std::string name(const Settings& s);
};
using TrackFxClip = FxClip<engine::FxSlotStatus>;
using TrackFxPaste = FxPaste<engine::FxSlotStatus>;

// ---------------------------------------------------------------------------
// MIDI FX (issue #234; ADR 0270, 0273)

struct MidiFxClipOps {
    using Settings = engine::MidiFxSlotStatus;
    static constexpr engine::ModDomain domain = engine::ModDomain::midi_fx;
    static constexpr std::size_t slots = engine::midi_fx_slot_count;
    static constexpr const char* slot_word = "MFX"; // issue #452: the undo label
    [[nodiscard]] static Settings read(const ViewModel& model, std::size_t track, std::size_t slot);
    [[nodiscard]] static bool empty(const Settings& s) noexcept { return s.type == engine::MidiFxType::none; }
    [[nodiscard]] static bool same_effect(const Settings& a, const Settings& b) noexcept { return a.type == b.type; }
    // A new effect of the type (the view model's replace over an effect;
    // into an empty slot only as the chain's next one, since the row keeps
    // the chain packed: its add), then ON and the parameters that differ from
    // its defaults. The engine ends what the replaced effect sent and feeds
    // the held notes through the new chain (0095).
    static bool write(ViewModel& model, std::size_t track, std::size_t slot, const Settings& s);
    // Removes it (the view model packs the chain).
    static bool clear(ViewModel& model, std::size_t track, std::size_t slot);
    [[nodiscard]] static std::string name(const Settings& s);
};
using MidiFxClip = FxClip<engine::MidiFxSlotStatus>;
using MidiFxPaste = FxPaste<engine::MidiFxSlotStatus>;

} // namespace pun::ui
