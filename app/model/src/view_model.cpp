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

    // CPU: the worst of each second; its mean for the alarm (issue #79).
    auto& cpu = state_.cpu;
    // Dropouts count from the first full second with callbacks on: the first
    // callbacks after the device opens warm up (caches, first touches).
    if (callback_seconds_ == 0) {
        overruns_base_ = cpu.overruns;
    }
    if (cpu_window_start_ms_ < 0.0) {
        cpu_window_start_ms_ = now_ms;
    } else if (now_ms - cpu_window_start_ms_ >= cpu_window_ms) {
        const float mean =
            cpu.window_count > 0 ? static_cast<float>(cpu.window_sum / static_cast<double>(cpu.window_count)) : 0.0f;
        cpu.worst = cpu.window_worst;
        cpu.monitor.second(cpu.window_worst, mean);
        if (cpu.window_count > 0) {
            ++callback_seconds_;
        }
        cpu.window_worst = 0.0f;
        cpu.window_sum = 0.0;
        cpu.window_count = 0;
        cpu_window_start_ms_ = now_ms;
        dirty |= dirty_cpu; // the readout and its history move on
    }
    // Dropouts: overruns plus the driver's xruns.
    {
        const auto level = cpu.monitor.level();
        const auto count = cpu.monitor.alarm_dropouts();
        cpu.monitor.dropouts((cpu.overruns - overruns_base_) + cpu.xruns);
        if (level != cpu.monitor.level() || count != cpu.monitor.alarm_dropouts()) {
            dirty |= dirty_cpu;
        }
    }
    dirty |= pending_dirty_;
    pending_dirty_ = dirty_none;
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
    // CLICK (issue #78).
    {
        ClickView c;
        c.on = engine_.click_on();
        c.level_db = engine_.click_level_db();
        c.route_main = engine_.click_route() == engine::Engine::ClickRoute::main;
        c.on_cue = engine_.click_on_cue();
        c.count_in_bars = engine_.count_in_bars();
        c.count_in_left = engine_.count_in_beats_left();
        ClickView& s = state_.click;
        if (c.on != s.on || c.level_db != s.level_db || c.route_main != s.route_main || c.on_cue != s.on_cue ||
            c.count_in_bars != s.count_in_bars || c.count_in_left != s.count_in_left) {
            s = c;
            dirty |= dirty_click;
        }
    }
    // Per track, polled (the sound takes the shaper's lock, the source the
    // tracks' lock) on selection and four times a second: whether it has a
    // sound (a kept take sets it at once, fold_event), MUTE, the source and
    // its monitor (issue #80: the TRACKS row shows every track).
    if (sound_poll_ms_ < 0.0 || now_ms - sound_poll_ms_ >= sound_poll_ms) {
        sound_poll_ms_ = now_ms;
        for (std::size_t t = 0; t < count; ++t) {
            auto& track = state_.tracks[t];
            const bool has = engine_.playing_sound(t, engine::SoundSlot::a) != nullptr;
            const bool mute = engine_.track_channel(t).mute;
            const auto status = engine_.track_status(t);
            if (has != track.has_sound || mute != track.mute || !(status.source == track.source) ||
                status.monitor != track.monitor) {
                track.has_sound = has;
                track.mute = mute;
                track.source = status.source;
                track.monitor = status.monitor;
                dirty |= dirty_tracks;
            }
        }
        dirty |= poll_take_length();
    }
    // The selected track's zone (issue #82): a serial read every frame (no
    // lock); the zone is copied (the shaper's lock) only when it moved.
    dirty |= poll_shape();
    // Issue #83: the keys of its sounds (two short locks of the shaper).
    dirty |= poll_keys();
    // Issue #84: its MIDI FX chain (the chain's short lock).
    dirty |= poll_midi_fx();
    if (overlay_) {
        overlay_(state_, now_ms);
        dirty |= dirty_tracks | dirty_meters;
    }
    return dirty;
}

bool ViewModel::set_track_mute(std::size_t track, bool on)
{
    if (track >= max_tracks || !engine_.set_track_mute(track, on)) {
        return false;
    }
    state_.tracks[track].mute = on;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::set_track_source(std::size_t track, const engine::TrackSource& source)
{
    if (track >= max_tracks || !engine_.set_track_source(track, source)) {
        return false;
    }
    state_.tracks[track].source = source;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::set_track_monitor(std::size_t track, bool on)
{
    if (track >= max_tracks || !engine_.set_track_monitor(track, on)) {
        return false;
    }
    state_.tracks[track].monitor = on;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::stop_track_clip(std::size_t track)
{
    if (track >= max_tracks) {
        return false;
    }
    return send_(engine::Command::make_play_clip(static_cast<std::uint8_t>(track), 0));
}

bool ViewModel::delete_track(std::size_t track)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // The track goes quiet and stops listening; its engine track is free for
    // the next + ADD.
    (void)stop_track_clip(track);
    (void)set_track_mute(track, false);
    (void)set_track_monitor(track, false);
    (void)set_track_source(track, engine::TrackSource::none());
    (void)engine_.clear_track_sound(track); // the sound goes too (issue #92)
    state_.tracks[track].has_sound = false;
    pending_dirty_ |= dirty_tracks;
    return true;
}

void ViewModel::report_input_channels(int channels)
{
    if (channels != state_.input_channels) {
        state_.input_channels = channels;
        pending_dirty_ |= dirty_tracks;
    }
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
    const double clamped = std::clamp(bpm, 20.0, 300.0); // 0070: 20.00-300.00
    if (!send_(engine::Command::make_set_tempo(clamped))) {
        return false;
    }
    // Shown at once (0070), before the engine's transport event confirms it.
    state_.transport.tempo_bpm = clamped;
    pending_dirty_ |= dirty_transport;
    return true;
}

void ViewModel::report_xruns(int total)
{
    auto& cpu = state_.cpu;
    if (total < 0) {
        cpu.xruns_reported = false;
        have_xruns_ = false;
        return;
    }
    cpu.xruns_reported = true;
    if (have_xruns_ && total >= last_xruns_) {
        cpu.xruns += static_cast<std::uint64_t>(total - last_xruns_);
    }
    // The first reading, or a new device whose count restarted: the base.
    have_xruns_ = true;
    last_xruns_ = total;
}

void ViewModel::clear_cpu_alarm()
{
    state_.cpu.monitor.clear();
    pending_dirty_ |= dirty_cpu;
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

void ViewModel::set_click_on(bool on)
{
    engine_.set_click_on(on);
}

void ViewModel::toggle_click()
{
    engine_.set_click_on(!engine_.click_on());
}

bool ViewModel::set_click_level_db(float db)
{
    return engine_.set_click_level_db(db);
}

void ViewModel::set_click_route_main(bool main)
{
    engine_.set_click_route(main ? engine::Engine::ClickRoute::main : engine::Engine::ClickRoute::cue);
}

bool ViewModel::set_count_in_bars(std::uint32_t bars)
{
    return engine_.set_count_in_bars(bars);
}

} // namespace pun::ui

namespace pun::ui {

std::uint32_t ViewModel::poll_take_length()
{
    TakeLengthView v;
    const std::size_t track = state_.selected;
    v.chosen = engine_.take_length(track);
    v.effective = engine_.effective_take_length(track);
    for (std::size_t i = 0; i < engine::take_lengths.size(); ++i) {
        const auto check = engine_.check_take_length(engine::take_lengths[i]);
        v.fits[i] = check.fits;
        v.reasons[i] = check.reason();
    }
    if (v == state_.take_length) {
        return dirty_none;
    }
    state_.take_length = std::move(v);
    return dirty_tracks;
}

bool ViewModel::press_stop(std::size_t track, engine::SoundSlot into)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    return send_(
        engine::Command::make_stop_take(static_cast<std::uint32_t>(track), 0, static_cast<std::uint8_t>(into)));
}

engine::TakeLengthCheck ViewModel::set_take_length(std::size_t track, std::uint32_t bars)
{
    if (track >= max_tracks) {
        return {};
    }
    const auto check = engine_.set_take_length(track, bars);
    if (track == state_.selected) {
        pending_dirty_ |= poll_take_length(); // shown at once
    }
    return check;
}

bool ViewModel::publish_sound(std::size_t track, std::unique_ptr<const engine::ProjectSnapshot> snapshot)
{
    if (track >= max_tracks || track >= engine_.track_count() || snapshot == nullptr) {
        return false;
    }
    const bool sound = snapshot->zone.sample != nullptr || snapshot->zone.source != nullptr;
    engine_.publish(track, std::move(snapshot));
    state_.tracks[track].has_sound = sound;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::publish_zone(std::size_t track, const engine::SamplerZone& zone)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    auto snapshot = std::make_unique<engine::ProjectSnapshot>();
    snapshot->master_gain = engine_.master_gain(); // the master stays (as a load, 0108)
    snapshot->zone = zone;
    engine_.publish(track, std::move(snapshot));
    if (track == shape_.track) {
        // Shown at once; the engine's serial has moved, so the next poll
        // does not copy it back.
        shape_.zone = zone;
        shape_.has_zone = true;
        shape_.serial = engine_.track_zone_serial(track);
        pending_dirty_ |= dirty_shape;
        pending_dirty_ |= given_root();
    }
    state_.tracks[track].has_sound = zone.sample != nullptr || zone.source != nullptr;
    pending_dirty_ |= dirty_tracks;
    return true;
}

std::uint32_t ViewModel::poll_shape()
{
    const std::size_t track = state_.selected;
    const std::uint64_t serial = engine_.track_zone_serial(track);
    if (track == shape_.track && serial == shape_.serial) {
        return dirty_none;
    }
    auto zone = engine_.track_zone(track);
    shape_.track = track;
    shape_.serial = serial;
    shape_.has_zone = zone.has_value();
    shape_.zone = zone ? std::move(*zone) : engine::SamplerZone{};
    // A sound without a source (the engine's own test tone) never gets key
    // events: its root is the zone's, as given (issue #83: the TRACKS cell
    // and SHAPE showed TrackView's default, C3, for the tone's A3).
    return dirty_shape | given_root();
}

std::uint32_t ViewModel::given_root()
{
    const auto& z = shape_.zone;
    if (!shape_.has_zone || z.source != nullptr || z.sample == nullptr || shape_.track >= max_tracks) {
        return dirty_none;
    }
    auto& t = state_.tracks[shape_.track];
    t.root_note = z.root_key;
    t.root_cents = static_cast<float>(-z.fine_tune_cents);
    t.root_origin = engine::RootOrigin::given;
    return dirty_tracks;
}

} // namespace pun::ui

// ---------------------------------------------------------------------------
// Issue #83: SHAPE's ROOT and B

namespace pun::ui {

std::optional<engine::SamplerZone> ViewModel::track_zone(std::size_t track) const
{
    return engine_.track_zone(track);
}

std::uint32_t ViewModel::poll_keys()
{
    std::array<ShapeKey, 2> keys{};
    for (const auto sound : {engine::SoundSlot::a, engine::SoundSlot::b}) {
        const auto k = engine_.key_status(state_.selected, sound);
        auto& out = keys[static_cast<std::size_t>(sound)];
        out.keyed = k.keyed;
        out.analyzing = k.analyzing;
        out.armed = k.set_root_armed;
        out.origin = k.origin;
        out.note = k.root_note;
        out.cents = k.root_cents;
    }
    if (keys == shape_.keys) {
        return dirty_none;
    }
    shape_.keys = keys;
    return dirty_shape;
}

bool ViewModel::nudge_root(std::size_t track, engine::SoundSlot sound, int semitones)
{
    if (track >= max_tracks || !engine_.nudge_root(track, semitones, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

bool ViewModel::set_root_cents(std::size_t track, engine::SoundSlot sound, double cents)
{
    if (track >= max_tracks || !engine_.set_root_cents(track, cents, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

void ViewModel::arm_set_root(engine::SoundSlot sound, bool armed)
{
    engine_.arm_set_root(armed, sound);
    pending_dirty_ |= poll_keys();
}

bool ViewModel::clear_root(std::size_t track, engine::SoundSlot sound)
{
    if (track >= max_tracks || !engine_.clear_root(track, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

// ---------------------------------------------------------------------------
// MIDI FX (issue #84)

namespace {

bool same_chain(const engine::MidiFxChainStatus& a, const engine::MidiFxChainStatus& b) noexcept
{
    if (a.bypass != b.bypass) {
        return false;
    }
    for (std::size_t i = 0; i < engine::midi_fx_slot_count; ++i) {
        const auto& x = a.slots[i];
        const auto& y = b.slots[i];
        if (x.type != y.type || x.on != y.on || x.params.values != y.params.values) {
            return false;
        }
    }
    return true;
}

} // namespace

std::uint32_t ViewModel::poll_midi_fx()
{
    const std::size_t track = state_.selected;
    if (track >= max_tracks) {
        return dirty_none;
    }
    auto chain = engine_.track_midi_fx(track);
    if (track == midi_fx_.track && same_chain(chain, midi_fx_.chain)) {
        return dirty_none;
    }
    midi_fx_.track = track;
    midi_fx_.chain = chain;
    return dirty_midi_fx;
}

void ViewModel::midi_fx_changed(std::size_t track)
{
    if (track == state_.selected) {
        pending_dirty_ |= poll_midi_fx();
    }
}

engine::MidiFxChainStatus ViewModel::track_midi_fx(std::size_t track) const
{
    return track < max_tracks ? engine_.track_midi_fx(track) : engine::MidiFxChainStatus{};
}

void ViewModel::pack_midi_fx(std::size_t track)
{
    // Effects after an empty slot move left into it, in order (a move into
    // an empty slot keeps the running chain's order).
    auto chain = engine_.track_midi_fx(track);
    for (std::size_t i = 1; i < engine::midi_fx_slot_count; ++i) {
        std::size_t at = i;
        while (at > 0 && chain.slots[at].type != engine::MidiFxType::none &&
               chain.slots[at - 1].type == engine::MidiFxType::none) {
            if (!engine_.move_track_midi_fx(track, at, -1)) {
                break;
            }
            std::swap(chain.slots[at], chain.slots[at - 1]);
            --at;
        }
    }
}

std::optional<std::size_t> ViewModel::add_midi_fx(std::size_t track, engine::MidiFxType type)
{
    if (track >= max_tracks || !engine::valid_midi_fx_type(type)) {
        return std::nullopt;
    }
    pack_midi_fx(track);
    const auto chain = engine_.track_midi_fx(track);
    std::size_t slot = 0;
    while (slot < engine::midi_fx_slot_count && chain.slots[slot].type != engine::MidiFxType::none) {
        ++slot;
    }
    if (slot >= engine::midi_fx_slot_count || !engine_.set_track_midi_fx(track, slot, type)) {
        return std::nullopt;
    }
    midi_fx_changed(track);
    return slot;
}

bool ViewModel::replace_midi_fx(std::size_t track, std::size_t slot, engine::MidiFxType type)
{
    if (track >= max_tracks || !engine::valid_midi_fx_type(type) || slot >= engine::midi_fx_slot_count ||
        engine_.track_midi_fx(track).slots[slot].type == engine::MidiFxType::none ||
        !engine_.set_track_midi_fx(track, slot, type)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::remove_midi_fx(std::size_t track, std::size_t slot)
{
    if (track >= max_tracks || !engine_.remove_track_midi_fx(track, slot)) {
        return false;
    }
    pack_midi_fx(track);
    midi_fx_changed(track);
    return true;
}

bool ViewModel::duplicate_midi_fx(std::size_t track, std::size_t slot)
{
    if (track >= max_tracks || !engine_.duplicate_track_midi_fx(track, slot)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::move_midi_fx(std::size_t track, std::size_t slot, int direction)
{
    if (track >= max_tracks || slot >= engine::midi_fx_slot_count) {
        return false;
    }
    // Only among the effects: never into an empty slot at the end.
    const auto chain = engine_.track_midi_fx(track);
    const auto to = static_cast<std::ptrdiff_t>(slot) + direction;
    if (to < 0 || to >= static_cast<std::ptrdiff_t>(engine::midi_fx_slot_count) ||
        chain.slots[static_cast<std::size_t>(to)].type == engine::MidiFxType::none ||
        !engine_.move_track_midi_fx(track, slot, direction)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_on(std::size_t track, std::size_t slot, bool on)
{
    if (track >= max_tracks || !engine_.set_track_midi_fx_on(track, slot, on)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value)
{
    if (track >= max_tracks || !engine_.set_track_midi_fx_param(track, slot, index, value)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_bypass(std::size_t track, bool on)
{
    if (track >= max_tracks || !engine_.set_track_midi_fx_bypass(track, on)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

} // namespace pun::ui
