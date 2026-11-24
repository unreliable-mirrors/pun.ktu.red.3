#include <pun/ui/view_model.hpp>

#include <pun/engine/engine.hpp>

#include <algorithm>

namespace pun::ui {

namespace {
constexpr double cpu_window_ms = 1000.0; // 0070: the worst of the last second
constexpr double sound_poll_ms = 250.0;  // the selected track's sound, between take events
} // namespace

ViewModel::ViewModel(engine::Engine& engine, CommandSink send) : engine_(engine), send_(std::move(send)) {}

std::uint32_t ViewModel::update(double now_ms)
{
    std::uint32_t dirty = dirty_none;

    // Meters fall first, so a peak that arrives in this frame shows in full.
    if (last_ms_ >= 0.0) {
        dirty |= decay_meters(state_, std::max(0.0, now_ms - last_ms_) / 1000.0);
    }
    last_ms_ = now_ms;

    engine::Event e{};
    std::size_t drained = 0;
    while (engine_.pop_event(e)) {
        dirty |= fold_event(state_, e);
        if (tap_) {
            tap_(e);
        }
        ++drained;
    }
    last_drained_ = drained;

    // CPU: the worst of each second.
    if (cpu_window_start_ms_ < 0.0) {
        cpu_window_start_ms_ = now_ms;
    } else if (now_ms - cpu_window_start_ms_ >= cpu_window_ms) {
        if (state_.cpu.worst != state_.cpu.window_worst) {
            dirty |= dirty_cpu;
        }
        state_.cpu.worst = state_.cpu.window_worst;
        state_.cpu.window_worst = 0.0f;
        cpu_window_start_ms_ = now_ms;
    }
    const auto dropped = engine_.dropped_events();
    if (dropped != state_.cpu.dropped_events) {
        state_.cpu.dropped_events = dropped;
        dirty |= dirty_cpu;
    }

    // Values without events.
    const std::size_t count = std::min(engine_.track_count(), max_tracks);
    const std::size_t selected = engine_.selected_track();
    if (count != state_.track_count || selected != state_.selected) {
        state_.track_count = count;
        state_.selected = selected;
        dirty |= dirty_selection | dirty_tracks;
        sound_poll_ms_ = -1.0; // poll the new track's sound now
    }
    const bool master_clip = engine_.master_clip();
    if (master_clip != state_.master.clip) {
        state_.master.clip = master_clip;
        dirty |= dirty_master;
    }
    // Whether the selected track has a sound: polled (it takes the shaper's
    // lock) on selection and four times a second; a kept take sets it at
    // once (fold_event).
    if (selected < count && (sound_poll_ms_ < 0.0 || now_ms - sound_poll_ms_ >= sound_poll_ms)) {
        sound_poll_ms_ = now_ms;
        const bool has = engine_.playing_sound(selected, engine::SoundSlot::a) != nullptr;
        auto& track = state_.tracks[selected];
        if (has != track.has_sound) {
            track.has_sound = has;
            dirty |= dirty_tracks;
        }
    }
    return dirty;
}

bool ViewModel::play()
{
    return send_(engine::Command::make_transport(engine::TransportAction::start));
}

bool ViewModel::stop()
{
    return send_(engine::Command::make_transport(engine::TransportAction::stop));
}

bool ViewModel::toggle_play()
{
    return state_.transport.playing || state_.transport.armed ? stop() : play();
}

bool ViewModel::set_tempo(double bpm)
{
    return send_(engine::Command::make_set_tempo(std::clamp(bpm, 20.0, 300.0))); // 0070: 20.00-300.00
}

bool ViewModel::select_track(std::size_t track)
{
    return engine_.select_track(track);
}

bool ViewModel::panic(bool hold)
{
    return send_(engine::Command::make_panic(hold));
}

void ViewModel::clear_master_clip()
{
    engine_.clear_master_clip();
}

} // namespace pun::ui
