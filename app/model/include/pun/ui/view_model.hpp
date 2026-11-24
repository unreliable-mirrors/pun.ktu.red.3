#pragma once

// The view model (issue #76): the UI's only link to the engine. On the
// message thread, once per displayed frame, update() drains the engine's
// event queue into ViewState (fold_event), polls the few values that come
// without events (track count, selection, a track's sound), rolls the CPU
// window and lets the meters fall. Screens read state() and send commands
// through the methods below; they never touch the engine.
//
// It is the engine event queue's single consumer. Other readers of the raw
// events (the utility window, `--utility`) get each drained event through
// the event tap, in order, during update().

#include <pun/engine/command.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/take.hpp>
#include <pun/engine/track.hpp>
#include <pun/ui/view_state.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace pun::engine {
class Engine;
}

namespace pun::ui {

class ViewModel {
public:
    // Commands go through `send` (the app passes the engine's command
    // queue; on the message thread, the queue's one producer).
    using CommandSink = std::function<bool(const engine::Command&)>;
    using EventTap = std::function<void(const engine::Event&)>;

    ViewModel(engine::Engine& engine, CommandSink send);

    // Once per frame, message thread. `now_ms`: a monotonic clock. Returns
    // the Dirty bits of what changed since the last update.
    std::uint32_t update(double now_ms);

    [[nodiscard]] const ViewState& state() const noexcept { return state_; }

    void set_event_tap(EventTap tap) { tap_ = std::move(tap); }

    // Commands (the first few; the blocks add theirs).
    bool play();
    bool stop();
    bool toggle_play();
    bool set_tempo(double bpm);
    bool select_track(std::size_t track);
    bool panic(bool hold = false);
    void clear_master_clip();
    // CLICK (issue #78): engine settings, set at once; state().click shows
    // them from the next update().
    void set_click_on(bool on);
    void toggle_click();
    bool set_click_level_db(float db);
    void set_click_route_main(bool main);
    bool set_count_in_bars(std::uint32_t bars);
    // Issue #79: the driver's xrun count (a running total; -1: not reported),
    // polled by the app from the device adapter; and a tap on the CPU readout.
    void report_xruns(int total);
    void clear_cpu_alarm();

    // Issue #80 (the TRACKS row), by engine track. Engine settings, shown in
    // state() at once (and polled four times a second, as anything else may
    // change them too). False for a track out of range.
    bool set_track_mute(std::size_t track, bool on);
    bool set_track_source(std::size_t track, const engine::TrackSource& source);
    bool set_track_monitor(std::size_t track, bool on);
    // Stops the track's clip at once (a deleted track).
    bool stop_track_clip(std::size_t track);
    // Issue #92: deletes the track from the engine's side: its clip stops,
    // it unmutes, its monitor goes off, its source to none and its sound is
    // cleared (Engine::clear_track_sound; the master and other tracks stay),
    // so + ADD taking the engine track again gets an empty track. Shown in
    // state() at once. False for a track out of range.
    bool delete_track(std::size_t track);
    // The device's active input channels (-1: no device), polled by the app.
    void report_input_channels(int channels);
    // Issue #81 (SOUND IN), by engine track. STOP: a stop_take command
    // through the sink (arms; armed, keeps at once). The take length: an
    // engine setting (refused with its reason when it does not fit), shown
    // in state().take_length at once. False / refused for a track out of
    // range.
    bool press_stop(std::size_t track);
    engine::TakeLengthCheck set_take_length(std::size_t track, std::uint32_t bars);
    // A loaded sound (RECENT SOUNDS, a file): `snapshot` becomes the track's
    // instrument (Engine::publish, on this thread: the control thread), and
    // has_sound shows at once. False for a track out of range or no snapshot.
    bool publish_sound(std::size_t track, std::unique_ptr<const engine::ProjectSnapshot> snapshot);
    // Issue #82 (SHAPE): the selected track's zone as last published (a
    // copy, taken when the engine's serial for it moves, checked every
    // update()), and publishing an edited zone (S, E, L, the envelope) on
    // this thread; shown in shape() at once. False for a track out of range.
    struct ShapeZone {
        std::size_t track = ~std::size_t{0};
        bool has_zone = false;
        engine::SamplerZone zone;
        std::uint64_t serial = 0;
    };
    [[nodiscard]] const ShapeZone& shape() const noexcept { return shape_; }
    bool publish_zone(std::size_t track, const engine::SamplerZone& zone);
    // Debug (--demo-tracks): runs after every update() on the state, to show
    // the row's states without a set to play.
    using StateOverlay = std::function<void(ViewState& state, double now_ms)>;
    void set_state_overlay(StateOverlay overlay) { overlay_ = std::move(overlay); }

    // Frame statistics: events drained by the last update().
    [[nodiscard]] std::size_t last_drained() const noexcept { return last_drained_; }

private:
    // The selected track's take lengths (issue #81) into state().take_length.
    std::uint32_t poll_take_length();
    std::uint32_t poll_shape();
    ShapeZone shape_;

    engine::Engine& engine_;
    CommandSink send_;
    EventTap tap_;
    StateOverlay overlay_;
    ViewState state_;
    double last_ms_ = -1.0;
    double cpu_window_start_ms_ = -1.0;
    double sound_poll_ms_ = -1.0;
    std::size_t last_drained_ = 0;
    std::uint32_t pending_dirty_ = 0; // from commands between updates
    std::uint64_t overruns_base_ = 0;
    std::uint64_t callback_seconds_ = 0; // full seconds that had callbacks
    bool have_xruns_ = false;
    int last_xruns_ = 0;
};

} // namespace pun::ui
