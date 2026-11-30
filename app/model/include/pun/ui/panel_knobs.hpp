// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Panel knobs (issue #236, ADR 0275): a tapped panel's controls on knobs
// 1..N; the free knob (ADR 0151) for the rest.
//
// - The knobs' order (KnobOrder): every CC a MIDI input has sent (not CC 1,
//   64-69, 120-127: engine::is_free_knob_cc) is remembered by the input's
//   name, in the mapping file (engine::Mapping::knob_ccs). An input's knobs
//   are those CCs that are not learned (knob_learned), by CC number: the
//   lowest is knob 1. A CC learned later leaves the order and the knobs
//   after it move up one; unlearned, it comes back.
// - A panel (KnobPanel): an id ("trackfx_fx3", "midifx_fx2"; SHAPE's groups,
//   MASTER and the modulator editor later, #237 / #238), its continuous
//   controls' value actions in reading order (choices, switches and buttons
//   left out), whether it follows the selected track (its id is the same on
//   every track), and where it is on screen: its areas (a tap or drag in one
//   focuses it; the lavender frame goes round each) and each control's
//   rect (its K tag). A panel that isn't shown keeps its controls and has
//   no areas: the knobs still drive it.
// - Routing a CC (route_knob): a learned binding does its own job; else,
//   with a panel focused and the CC knob k <= N, the panel's control k;
//   else the free knob (the control touched last). Controls past the knobs
//   are left out; knobs past N stay free.
// - Focus (PanelFocus): set by a tap on a panel, kept until another panel is
//   tapped; following the selected track for panels that do (the same id);
//   cleared when its panel goes (follow() finds no panel with its id: an
//   effect removed, an empty slot on the newly selected track). A new list
//   of controls (another effect type in the slot) forgets the moves'
//   memory. MIDI learn pauses it (the caller doesn't route or focus).
// - Relative motion, as the free knob's (ADR 0151, 0156): a knob's first
//   message only sets where it is; each later one moves the control by
//   (new - old) / 127 of its 0..1, going on from the value set while the
//   control still reads what it read right after the last move.
// - The K tags (K1..KN) show for panel_tag_ms after a tap on the panel or a
//   panel knob's turn, on the label row's top right (never over a value).
//
// JUCE-free; message thread only.

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/macro_knobs.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

inline constexpr double panel_tag_ms = 3000.0;
// The controls a panel remembers moves for (more are still routed).
inline constexpr std::size_t panel_max_controls = 32;

struct KnobPanel {
    std::string id;
    std::vector<std::string> controls; // value actions, reading order
    bool follows_track = false;
    std::vector<Rect> areas;           // where a tap focuses it, framed; none: not shown
    std::vector<Rect> control_rects;   // by control (may be shorter); empty: not shown
    friend bool operator==(const KnobPanel&, const KnobPanel&) = default;
};

[[nodiscard]] const KnobPanel* panel_by_id(const std::vector<KnobPanel>& panels, std::string_view id) noexcept;
// The panel with an area under (x, y), the last listed first (drawn on top).
[[nodiscard]] const KnobPanel* panel_at(const std::vector<KnobPanel>& panels, int x, int y) noexcept;
// Panels with the same id (one block's parts, e.g. MIDI FX's row tile and
// its detail) as one: the areas joined, the first non-empty controls, each
// control's first non-empty rect.
[[nodiscard]] std::vector<KnobPanel> merge_panels(std::vector<KnobPanel> panels);

// A CC learned, for the knobs' order: the mapper doesn't report it as a
// free knob (an exact binding, or a pattern binding it to an app action),
// except a macro knob K1-K8 with no MACRO on it (it is a free knob then,
// issue #128), which counts as a knob.
[[nodiscard]] bool knob_learned(const engine::InputMapper& mapper, const ModBank& bank, int channel, int cc);

class KnobOrder {
public:
    using Learned = std::function<bool(int cc)>;

    // A CC from `input`; true: not heard from it before (the mapping file
    // wants saving). Excluded CCs (and invalid ones) are ignored.
    bool hear(std::string_view input, int cc);
    void load(std::vector<engine::Mapping::InputKnobs> inputs);
    [[nodiscard]] const std::vector<engine::Mapping::InputKnobs>& inputs() const noexcept { return inputs_; }

    // `cc`'s knob number on `input` (1-based); none: not heard, excluded or
    // learned.
    [[nodiscard]] std::optional<int> knob(std::string_view input, int cc, const Learned& learned) const;
    // How many knobs `input` has.
    [[nodiscard]] int count(std::string_view input, const Learned& learned) const;

private:
    [[nodiscard]] const engine::Mapping::InputKnobs* find(std::string_view input) const noexcept;
    std::vector<engine::Mapping::InputKnobs> inputs_;
};

enum class KnobRoute : std::uint8_t { learned, panel, free };
struct RoutedKnob {
    KnobRoute route = KnobRoute::free;
    std::size_t control = 0; // panel: the control's index
    friend bool operator==(const RoutedKnob&, const RoutedKnob&) = default;
};
// `knob` the CC's knob number (none: not one), `panel` the focused panel
// (none: no focus, or paused).
[[nodiscard]] RoutedKnob route_knob(bool learned, std::optional<int> knob, const KnobPanel* panel) noexcept;

class PanelFocus {
public:
    // A tap on panel `id`.
    void focus(std::string_view id, double now_ms);
    void clear() noexcept;
    [[nodiscard]] const std::string& id() const noexcept { return id_; }
    [[nodiscard]] bool has_focus() const noexcept { return !id_.empty(); }

    // Once per frame (and before routing) with the panels there are now: the
    // focused one; none: there's no focus, or its panel went (cleared).
    const KnobPanel* follow(const std::vector<KnobPanel>& panels);

    // The K tags.
    void used(double now_ms) noexcept { used_ms_ = now_ms; }
    [[nodiscard]] bool tags_shown(double now_ms) const noexcept;

    // Control `control`'s new 0..1: it reads `now`, the knob moved `delta`.
    [[nodiscard]] float moved(std::size_t control, float now, float delta) const noexcept;
    // After it was set to `set`, it reads back `read_back`.
    void wrote(std::size_t control, float set, float read_back, double now_ms) noexcept;

private:
    struct Move {
        bool written = false;
        float set = 0.0f;
        float read_back = 0.0f;
    };
    void forget() noexcept { moves_.fill({}); }

    std::string id_;
    std::vector<std::string> controls_; // the focused panel's, as last followed
    std::array<Move, panel_max_controls> moves_{};
    double used_ms_ = -1.0e18;
};

// "K1", "K12".
[[nodiscard]] std::string knob_tag_text(int knob);
inline constexpr int knob_tag_h = 14;
// The tag on a control: its top right, 14 px tall (the KNOB tag of the free
// knob sits left of it, knob_tag_w(k) + 2 px in).
[[nodiscard]] int knob_tag_w(int knob) noexcept;
[[nodiscard]] Rect knob_tag_rect(const Rect& control, int knob) noexcept;

} // namespace pun::ui
