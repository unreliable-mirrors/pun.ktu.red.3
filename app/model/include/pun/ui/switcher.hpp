#pragma once

// The bottom row's switcher (ADR 0048; issue #76): CONTEXT, TRACK FX,
// MODULATORS, MASTER on F1-F4 (mappable later).
//
// - A tap (released before hold_ms) latches its tab.
// - A hold peeks: the tab shows while held, and on release the latched
//   tab shows again.
// - A situation change (a sound loads, REC, a view switch; see
//   Situation) latches CONTEXT again by itself. A peek in progress goes on
//   until its release, then CONTEXT shows.
// - OS key repeat (presses of the tab already held) is ignored. Pressing
//   another tab while one is held starts a new press; the first one's
//   release is then ignored.
//
// Plain state, times in milliseconds from any monotonic clock.

#include <pun/ui/frame_layout.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace pun::ui {

enum class Tab : std::uint8_t { context, track_fx, modulators, master };
inline constexpr std::size_t tab_count = 4;

class Switcher {
public:
    static constexpr double hold_ms = 300.0;

    void press(Tab tab, double now_ms) noexcept;
    void release(Tab tab, double now_ms) noexcept;
    void situation_changed() noexcept;

    [[nodiscard]] Tab shown() const noexcept { return held_ ? *held_ : latched_; }
    [[nodiscard]] Tab latched() const noexcept { return latched_; }
    [[nodiscard]] std::optional<Tab> held() const noexcept { return held_; }
    // Held long enough to be a peek (not a tap) by now.
    [[nodiscard]] bool peeking(double now_ms) const noexcept
    {
        return held_.has_value() && now_ms - held_since_ms_ >= hold_ms;
    }

private:
    Tab latched_ = Tab::context;
    std::optional<Tab> held_;
    double held_since_ms_ = 0.0;
};

// What CONTEXT is about (0048): RECENT SOUNDS on an empty track, the CLIP
// BAR once it has a sound, the SONG CHAIN on SCENES. A change of any field
// returns the switcher to CONTEXT.
struct Situation {
    View view = View::instrument;
    std::size_t track = 0;   // the selected track
    bool has_sound = false;  // the selected track has a sound
    bool recording = false;  // ● REC armed or recording on the selected track
    friend constexpr bool operator==(const Situation&, const Situation&) = default;
};

[[nodiscard]] std::string_view context_name(const Situation& situation) noexcept;
[[nodiscard]] std::string_view tab_name(Tab tab, const Situation& situation) noexcept;

} // namespace pun::ui
